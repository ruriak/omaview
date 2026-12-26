#include "imageapps.h"

#include "hyprland.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QSet>
#include <QStandardPaths>
#include <QVariantMap>
#include <algorithm>
#include <utility>

namespace {

QStringList sessionFolders() {
    QStringList folders = QStandardPaths::standardLocations(QStandardPaths::ApplicationsLocation);
    folders.removeDuplicates();
    return folders;
}

// The general value escaping a desktop file uses, so a name written as one
// line stays one line and a literal backslash stays a backslash.
QString unescaped(const QString &value) {
    QString out;
    out.reserve(value.size());
    for (qsizetype i = 0; i < value.size(); ++i) {
        if (value[i] == '\\' && i + 1 < value.size()) {
            const QChar escaped = value[++i];
            if (escaped == 's')
                out += ' ';
            else if (escaped == 'n')
                out += '\n';
            else if (escaped == 't')
                out += '\t';
            else if (escaped == 'r')
                out += '\r';
            else
                out += escaped;
        } else {
            out += value[i];
        }
    }
    return out;
}

struct Entry {
    QString name;
    QMap<QString, QString> translations;
    QString icon;
    QString exec;
    QString mimeType;
    QString categories;
    QString startupWmClass;
    QString type = QStringLiteral("Application");
    bool noDisplay = false;
    bool hidden = false;
    bool terminal = false;
};

bool readEntry(const QString &path, Entry *entry) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text))
        return false;
    bool inEntry = false;
    while (!file.atEnd()) {
        const QString line = QString::fromUtf8(file.readLine()).trimmed();
        if (line.isEmpty() || line.startsWith('#'))
            continue;
        if (line.startsWith('[')) {
            inEntry = line == "[Desktop Entry]";
            continue;
        }
        if (!inEntry)
            continue;
        const qsizetype equal = line.indexOf('=');
        if (equal <= 0)
            continue;
        const QString key = line.left(equal).trimmed();
        const QString value = line.mid(equal + 1).trimmed();
        if (key == "Name")
            entry->name = unescaped(value);
        else if (key.startsWith("Name[") && key.endsWith(']'))
            entry->translations.insert(key.mid(5, key.size() - 6), unescaped(value));
        else if (key == "Icon")
            entry->icon = unescaped(value);
        else if (key == "Exec")
            entry->exec = value;
        else if (key == "MimeType")
            entry->mimeType = value;
        else if (key == "Categories")
            entry->categories = value;
        else if (key == "StartupWMClass")
            entry->startupWmClass = unescaped(value);
        else if (key == "Type")
            entry->type = value;
        else if (key == "NoDisplay")
            entry->noDisplay = value.compare("true", Qt::CaseInsensitive) == 0;
        else if (key == "Hidden")
            entry->hidden = value.compare("true", Qt::CaseInsensitive) == 0;
        else if (key == "Terminal")
            entry->terminal = value.compare("true", Qt::CaseInsensitive) == 0;
    }
    return true;
}

QString translatedName(const Entry &entry, const QString &language) {
    QString code = language;
    code.replace('-', '_');
    QStringList wanted{language, code};
    const qsizetype underscore = code.indexOf('_');
    if (underscore > 0)
        wanted << code.left(underscore);
    for (const QString &candidate : wanted) {
        for (auto it = entry.translations.begin(); it != entry.translations.end(); ++it) {
            if (it.key().compare(candidate, Qt::CaseInsensitive) == 0)
                return it.value();
        }
    }
    return entry.name;
}

bool hasCategory(const QString &categories, const QString &wanted) {
    for (const QString &category : categories.split(';', Qt::SkipEmptyParts)) {
        if (category.trimmed().compare(wanted, Qt::CaseInsensitive) == 0)
            return true;
    }
    return false;
}

// A picture format the viewer itself opens, so an app that lists it can be
// handed the picture on screen. An app that lists none is judged by being a
// picture program already, as PhotoCraft's launcher entry is.
bool handlesPictures(const QString &mimeType) {
    if (mimeType.isEmpty())
        return true;
    static const QStringList pictures{
        "image/jpeg", "image/jpg", "image/png", "image/apng", "image/gif", "image/webp", "image/bmp",
        "image/tiff", "image/svg+xml", "image/x-icon", "image/vnd.microsoft.icon", "image/avif",
        "image/heic", "image/heif", "image/jxl", "image/x-tga", "image/x-portable-pixmap",
        "image/x-portable-graymap", "image/x-portable-bitmap", "image/x-xbitmap", "image/x-xpixmap"};
    for (const QString &mime : mimeType.split(';', Qt::SkipEmptyParts)) {
        const QString type = mime.trimmed().toLower();
        if (type == "image/*" || pictures.contains(type))
            return true;
    }
    return false;
}

// The words of an Exec line: quotes group a word, and a backslash makes the
// character after it part of the word.
QStringList words(const QString &line) {
    QStringList found;
    QString word;
    bool started = false;
    bool quoted = false;
    for (qsizetype i = 0; i < line.size(); ++i) {
        const QChar c = line[i];
        if (c == '\\' && i + 1 < line.size()) {
            word += line[++i];
            started = true;
        } else if (c == '"') {
            quoted = !quoted;
            started = true;
        } else if (c.isSpace() && !quoted) {
            if (started) {
                found << word;
                word.clear();
                started = false;
            }
        } else {
            word += c;
            started = true;
        }
    }
    if (started)
        found << word;
    return found;
}

bool takesAFile(const QString &exec) {
    return exec.contains("%f") || exec.contains("%F") || exec.contains("%u") || exec.contains("%U");
}

bool isInstalled(const QString &program) {
    if (program.isEmpty())
        return false;
    if (program.contains('/'))
        return QFileInfo(program).isExecutable();
    return !QStandardPaths::findExecutable(program).isEmpty();
}

bool isPreferred(const QString &desktopId, const QString &program, const QString &name) {
    const QString id = desktopId.toLower();
    const QString executable = QFileInfo(program).fileName().toLower();
    const QString label = name.toLower();
    return id.contains("photocraft") || executable.contains("photocraft") || label.startsWith("photocraft");
}

}  // namespace

namespace imageapps {

QList<App> scan(const QStringList &folders, const QString &language) {
    // One program can have several entries: Krita's own opens drawings,
    // while its per-format launchers list the pictures it also opens. The
    // entries are gathered by program and name, then judged together.
    struct Candidate {
        Entry entry;
        QString id;
        QString path;
        QString program;
        QStringList group;
        bool visible = true;
    };
    QList<Candidate> candidates;
    for (const QString &folder : folders) {
        const QFileInfoList files = QDir(folder).entryInfoList({"*.desktop"}, QDir::Files, QDir::Name);
        for (const QFileInfo &file : files) {
            if (file.fileName().startsWith('.'))
                continue;
            const QString id = file.completeBaseName();
            // The viewer is not one of the programs to open a picture in.
            if (id.compare("omaview", Qt::CaseInsensitive) == 0)
                continue;
            Entry entry;
            if (!readEntry(file.filePath(), &entry))
                continue;
            if (entry.type.compare("Application", Qt::CaseInsensitive) != 0)
                continue;
            if (entry.terminal)
                continue;
            if (entry.name.isEmpty() || entry.exec.isEmpty())
                continue;
            const QStringList line = words(entry.exec);
            if (line.isEmpty() || !isInstalled(line.first()))
                continue;
            // A hidden entry is not offered itself, as KDE's per-format
            // launchers are, but what it lists still says what the program
            // opens.
            Candidate candidate;
            candidate.entry = entry;
            candidate.id = id;
            candidate.path = file.filePath();
            candidate.program = QFileInfo(line.first()).fileName();
            candidate.group = {candidate.program.toLower(), entry.name.toLower()};
            candidate.visible = !entry.noDisplay && !entry.hidden && takesAFile(entry.exec);
            candidates << candidate;
        }
    }

    // The entry that names the program: one that says it is a picture
    // program, not an office one, and preferably one that lists the picture
    // types it opens.
    auto pictureProgram = [](const Candidate &candidate) {
        const QString &categories = candidate.entry.categories;
        return hasCategory(categories, "Graphics")
               && (hasCategory(categories, "RasterGraphics") || hasCategory(categories, "Photography")
                   || hasCategory(categories, "Viewer"));
    };
    auto office = [](const Candidate &candidate) {
        return hasCategory(candidate.entry.categories, "Office");
    };
    auto chosenFor = [&](const QList<Candidate> &group) -> const Candidate * {
        QList<const Candidate *> visible;
        for (const Candidate &candidate : group)
            if (candidate.visible)
                visible << &candidate;
        if (visible.isEmpty())
            return nullptr;
        for (const Candidate *candidate : visible)
            if (!office(*candidate) && pictureProgram(*candidate))
                return candidate;
        for (const Candidate *candidate : visible)
            if (!office(*candidate))
                return candidate;
        for (const Candidate *candidate : visible)
            if (handlesPictures(candidate->entry.mimeType))
                return candidate;
        return visible.constFirst();
    };

    QList<App> found;
    QSet<QString> done;
    for (const Candidate &candidate : std::as_const(candidates)) {
        const QString key = candidate.group.join('\n');
        if (done.contains(key))
            continue;
        done.insert(key);
        QList<Candidate> group;
        for (const Candidate &other : std::as_const(candidates))
            if (other.group == candidate.group)
                group << other;
        const bool pictures = std::any_of(group.begin(), group.end(), [](const Candidate &member) {
            return handlesPictures(member.entry.mimeType);
        });
        // A program is a picture one when any of its entries says it is; a
        // document viewer or an office suite only says Graphics and Viewer,
        // and all of its entries say Office.
        const bool hasPictureEntry = std::any_of(group.begin(), group.end(), pictureProgram);
        const bool onlyOffice = std::all_of(group.begin(), group.end(), office);
        const Candidate *chosen = chosenFor(group);
        if (!pictures || !hasPictureEntry || onlyOffice || !chosen)
            continue;

        App app;
        app.name = translatedName(chosen->entry, language);
        app.icon = chosen->entry.icon;
        app.desktop = chosen->path;
        app.exec = chosen->entry.exec;
        app.preferred = isPreferred(chosen->id, chosen->program, app.name);
        // The names the program's window may go by in the compositor: its
        // StartupWMClass, the entry's id and its last part, the program and
        // the program without a trailing version, as photocraft from
        // photocraft-0.24.
        auto addClass = [&app](const QString &name) {
            const QString trimmed = name.trimmed();
            if (trimmed.isEmpty())
                return;
            for (const QString &known : std::as_const(app.windowClasses))
                if (known.compare(trimmed, Qt::CaseInsensitive) == 0)
                    return;
            app.windowClasses << trimmed;
        };
        addClass(chosen->entry.startupWmClass);
        addClass(chosen->id);
        addClass(chosen->id.section('.', -1));
        addClass(chosen->program);
        const QString stem = chosen->program.section('-', 0, 0);
        if (stem.size() >= 3)
            addClass(stem);
        found << app;
    }
    std::sort(found.begin(), found.end(), [](const App &a, const App &b) {
        if (a.preferred != b.preferred)
            return a.preferred;
        const int byName = a.name.compare(b.name, Qt::CaseInsensitive);
        return byName != 0 ? byName < 0 : a.desktop < b.desktop;
    });
    return found;
}

QStringList command(const App &app, const QUrl &file) {
    QStringList result;
    for (const QString &word : words(app.exec)) {
        if (word == "%i") {
            if (!app.icon.isEmpty())
                result << "--icon" << app.icon;
            continue;
        }
        QString expanded;
        for (qsizetype i = 0; i < word.size(); ++i) {
            if (word[i] != '%' || i + 1 >= word.size()) {
                expanded += word[i];
                continue;
            }
            switch (word[++i].unicode()) {
            case 'f':
            case 'F':
                expanded += file.toLocalFile();
                break;
            case 'u':
            case 'U':
                expanded += file.toString();
                break;
            case 'c':
                expanded += app.name;
                break;
            case 'k':
                expanded += app.desktop;
                break;
            case '%':
                expanded += '%';
                break;
            default:
                // A field code this app doesn't fill in is dropped.
                break;
            }
        }
        if (expanded.isEmpty() && !word.isEmpty())
            continue;  // a word that was only field codes the app doesn't fill in
        result << expanded;
    }
    return result;
}

}  // namespace imageapps

ImageApps::ImageApps(QObject *parent) : ImageApps(QStringList(), parent) {}

ImageApps::ImageApps(const QStringList &folders, QObject *parent)
    : QObject(parent), m_folders(folders.isEmpty() ? sessionFolders() : folders) {
    refresh();
}

void ImageApps::setLanguage(const QString &language) {
    if (m_language == language)
        return;
    m_language = language;
    refresh();
}

void ImageApps::refresh() {
    m_found = imageapps::scan(m_folders, m_language);
    QVariantList apps;
    apps.reserve(m_found.size());
    int index = 0;
    for (const imageapps::App &app : std::as_const(m_found)) {
        apps << QVariantMap{{"index", index}, {"name", app.name}, {"icon", app.icon}};
        ++index;
    }
    if (apps == m_apps)
        return;
    m_apps = apps;
    emit appsChanged();
}

bool ImageApps::open(int index, const QUrl &file) {
    if (index < 0 || index >= m_found.size() || !file.isLocalFile())
        return false;
    const imageapps::App &app = m_found.at(index);
    const QStringList line = imageapps::command(app, file);
    if (line.size() < 2)
        return false;
    QProcess process;
    process.setProgram(line.first());
    process.setArguments(line.mid(1));
    process.setWorkingDirectory(QDir::homePath());
    qint64 pid = 0;
    if (!process.startDetached(&pid))
        return false;
    // On Hyprland the new window would otherwise open behind, or without the
    // keyboard: the compositor is asked to focus it as soon as it is there.
    hyprland::focusWhenOpened(app.windowClasses, pid);
    return true;
}

int ImageApps::find(const QString &key) const {
    const QString needle = key.trimmed().toLower();
    if (needle.isEmpty())
        return -1;
    auto matches = [&needle](const imageapps::App &app) {
        return app.name.toLower().contains(needle) || app.desktop.toLower().contains(needle)
               || app.exec.toLower().contains(needle);
    };
    int fallback = -1;
    for (int i = 0; i < m_found.size(); ++i) {
        const imageapps::App &app = m_found.at(i);
        if (!matches(app))
            continue;
        if (app.preferred)
            return i;
        if (fallback < 0)
            fallback = i;
    }
    return fallback;
}
