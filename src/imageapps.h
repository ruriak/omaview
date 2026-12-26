#pragma once

#include <QObject>
#include <QString>
#include <QStringList>
#include <QUrl>
#include <QVariantList>

// The picture programs installed for this session, as the window's Open with
// menu lists them: the .desktop entries that can open a picture, the
// preferred one first and the rest by name.
namespace imageapps {

struct App {
    QString name;
    QString icon;
    QString desktop;  // the .desktop file the entry came from
    QString exec;     // its Exec field, kept as written
    bool preferred = false;
    // What Hyprland may call the app's window: its StartupWMClass, the
    // desktop entry's id, and the program's own name.
    QStringList windowClasses;
};

// Every program in these folders that opens pictures and is installed now.
// The language picks a Name[xx] the desktop file carries when it has one.
QList<App> scan(const QStringList &folders, const QString &language);

// The command line a desktop file's Exec asks for, with the file filled in:
// %f, %F, %u, %U, %i, %c, %k and %% expanded, the other field codes dropped.
QStringList command(const App &app, const QUrl &file);

}  // namespace imageapps

// The programs the window can hand the picture to. Kept apart from Backend,
// which owns the file: this one only looks at what is installed and starts it.
class ImageApps : public QObject {
    Q_OBJECT
    Q_PROPERTY(QVariantList apps READ apps NOTIFY appsChanged)

public:
    explicit ImageApps(QObject *parent = nullptr);
    // Tests read a folder of their own rather than the session's.
    ImageApps(const QStringList &folders, QObject *parent = nullptr);

    QVariantList apps() const { return m_apps; }

    // Reads the folders again, so a program installed a moment ago is listed.
    Q_INVOKABLE void refresh();
    // Starts the program at index with the file; false when it can't.
    Q_INVOKABLE bool open(int index, const QUrl &file);
    // The listed program whose name, desktop file or command mentions key,
    // ignoring case; the preferred one first when more than one does, and -1
    // when none does.
    Q_INVOKABLE int find(const QString &key) const;

    // The Omarchy language, for the Name[xx] the desktop files carry.
    void setLanguage(const QString &language);

signals:
    void appsChanged();

private:
    QStringList m_folders;
    QString m_language;
    QList<imageapps::App> m_found;
    QVariantList m_apps;
};
