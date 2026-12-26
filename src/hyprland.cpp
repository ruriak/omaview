#include "hyprland.h"

#include <QCoreApplication>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalSocket>
#include <QProcess>
#include <QStandardPaths>
#include <QString>
#include <QTimer>
#include <utility>

namespace hyprland {

bool reshape(QSize size) {
    const QByteArray instance = qgetenv("HYPRLAND_INSTANCE_SIGNATURE");
    const QByteArray runtime = qgetenv("XDG_RUNTIME_DIR");
    if (QGuiApplication::platformName() != QLatin1String("wayland") || instance.isEmpty() || runtime.isEmpty()
        || size.isEmpty())
        return false;
    QLocalSocket socket;
    socket.connectToServer(QString::fromLocal8Bit(runtime + "/hypr/" + instance + "/.socket.sock"));
    if (!socket.waitForConnected(200))
        return false;
    const QString window = QStringLiteral("pid:%1").arg(QCoreApplication::applicationPid());
    const QString batch =
        QStringLiteral("[[BATCH]]dispatch hl.dsp.window.resize({ window = \"%1\", x = %2, y = %3 });"
                       "dispatch hl.dsp.window.center({ window = \"%1\" })")
            .arg(window)
            .arg(size.width())
            .arg(size.height());
    socket.write(batch.toUtf8());
    if (!socket.waitForBytesWritten(200) || !socket.waitForReadyRead(200))
        return false;
    return socket.readAll().startsWith("ok");
}

}  // namespace hyprland

namespace {

// Whether a window class is one of the names a program goes by, or a variant
// of one, as photocraft-0.24 is to photocraft.
bool classMatches(const QStringList &classes, const QString &windowClass) {
    const QString found = windowClass.trimmed().toLower();
    if (found.isEmpty())
        return false;
    for (const QString &candidate : classes) {
        if (found == candidate || found.startsWith(candidate + QLatin1Char('-')))
            return true;
    }
    return false;
}

// Watches Hyprland's event socket for the window of the program omaview just
// started and focuses it once it opens; an instance already open is brought
// forward at once. It lets go after a few seconds, or when the window is up.
class FocusWatch : public QObject {
    Q_OBJECT
public:
    FocusWatch(const QStringList &classes, qint64 pid, const QString &hyprctl, const QString &events,
               QObject *parent = nullptr)
        : QObject(parent), m_pid(pid), m_hyprctl(hyprctl), m_eventsPath(events) {
        for (const QString &name : classes) {
            const QString trimmed = name.trimmed().toLower();
            if (!trimmed.isEmpty() && !m_classes.contains(trimmed))
                m_classes << trimmed;
        }
        m_timeout.setSingleShot(true);
        m_timeout.setInterval(8000);
        connect(&m_timeout, &QTimer::timeout, this, &QObject::deleteLater);
        connect(&m_events, &QLocalSocket::readyRead, this, &FocusWatch::readEvents);
        connect(&m_query, &QProcess::finished, this, &FocusWatch::readClients);
        connect(&m_dispatch, &QProcess::finished, this, &FocusWatch::dispatchFinished);
    }

    void start() {
        m_timeout.start();
        m_events.connectToServer(m_eventsPath, QIODevice::ReadOnly);
        m_query.start(m_hyprctl, {"-j", "clients"});
    }

private:
    void readEvents() {
        while (m_events.canReadLine()) {
            const QByteArray line = m_events.readLine().trimmed();
            if (!line.startsWith("openwindow>>"))
                continue;
            // address, workspace, class, title; the title can hold commas.
            const QList<QByteArray> fields = line.mid(12).split(',');
            if (fields.size() < 3)
                continue;
            const QString address = QString::fromLatin1(fields.at(0));
            const QString windowClass = QString::fromUtf8(fields.at(2));
            if (address.isEmpty() || !classMatches(m_classes, windowClass))
                continue;
            // This is the window asked for; no more watching after it.
            m_finished = true;
            m_events.disconnectFromServer();
            focusAddress(address);
        }
    }

    void readClients() {
        if (m_query.exitStatus() != QProcess::NormalExit || m_query.exitCode() != 0)
            return;
        const QJsonArray clients = QJsonDocument::fromJson(m_query.readAllStandardOutput()).array();
        // An instance that was already open, as a single-instance program
        // that took the file into its existing window, comes forward now;
        // the socket still watches for a new window.
        QString byPid;
        QString byClass;
        int newest = -1;
        for (const QJsonValue &value : clients) {
            const QJsonObject client = value.toObject();
            const QString address = client.value("address").toString();
            if (address.isEmpty())
                continue;
            if (m_pid > 0 && client.value("pid").toInteger() == m_pid) {
                byPid = address;
                continue;
            }
            const bool sameClass = classMatches(m_classes, client.value("class").toString())
                                   || classMatches(m_classes, client.value("initialClass").toString());
            if (!sameClass)
                continue;
            const int history = client.value("focusHistoryID").toInt(-1);
            if (history > newest) {
                newest = history;
                byClass = address;
            }
        }
        const QString target = !byPid.isEmpty() ? byPid : byClass;
        if (!target.isEmpty())
            focusAddress(target);
    }

    void focusAddress(const QString &address) {
        if (m_dispatch.state() != QProcess::NotRunning) {
            m_pending = address;
            return;
        }
        m_focusing = address;
        m_legacy = false;
        m_dispatch.start(m_hyprctl,
                         {"dispatch", QStringLiteral("hl.dsp.focus({ window = \"address:%1\" })").arg(address)});
    }

    void dispatchFinished(int code, QProcess::ExitStatus status) {
        if (!m_legacy && (code != 0 || status != QProcess::NormalExit)) {
            // Hyprland before the Lua dispatchers names focusing a window
            // differently.
            m_legacy = true;
            m_dispatch.start(m_hyprctl, {"dispatch", "focuswindow", "address:" + m_focusing});
            return;
        }
        if (!m_pending.isEmpty()) {
            const QString next = std::exchange(m_pending, QString());
            m_legacy = false;
            m_focusing = next;
            m_dispatch.start(m_hyprctl,
                             {"dispatch", QStringLiteral("hl.dsp.focus({ window = \"address:%1\" })").arg(next)});
            return;
        }
        if (m_finished)
            deleteLater();
    }

    QStringList m_classes;
    qint64 m_pid = 0;
    QString m_hyprctl;
    QString m_eventsPath;
    QString m_focusing;
    QString m_pending;
    bool m_legacy = false;
    bool m_finished = false;
    QLocalSocket m_events;
    QProcess m_query;
    QProcess m_dispatch;
    QTimer m_timeout;
};

}  // namespace

namespace hyprland {

void focusWhenOpened(const QStringList &classes, qint64 pid, const QString &hyprctl, const QString &events) {
    QString tool = hyprctl;
    QString socket = events;
    if (tool.isEmpty() || socket.isEmpty()) {
        const QByteArray instance = qgetenv("HYPRLAND_INSTANCE_SIGNATURE");
        const QByteArray runtime = qgetenv("XDG_RUNTIME_DIR");
        if (QGuiApplication::platformName() != QLatin1String("wayland") || instance.isEmpty() || runtime.isEmpty())
            return;
        if (tool.isEmpty())
            tool = QStandardPaths::findExecutable("hyprctl");
        if (socket.isEmpty())
            socket = QString::fromLocal8Bit(runtime + "/hypr/" + instance + "/.socket2.sock");
    }
    QCoreApplication *app = QCoreApplication::instance();
    if (tool.isEmpty() || socket.isEmpty() || !app || classes.isEmpty())
        return;
    auto *watch = new FocusWatch(classes, pid, tool, socket, app);
    watch->start();
}

}  // namespace hyprland

#include "hyprland.moc"
