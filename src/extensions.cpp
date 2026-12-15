#include "extensions.h"
#include "devtoolspipe.h"
#include "engine.h"
#include "language.h"
#include "settings.h"

#include <QDir>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QVersionNumber>

#include <algorithm>

namespace {

// Chromium's extension locations (extensions::mojom::ManifestLocation) that are not the
// user's: built in (the PDF viewer…).
constexpr int kComponent = 5;
constexpr int kExternalComponent = 10;
constexpr int kUnpacked = 4;

QString profileDir()
{
    return Engine::dataPath() + QStringLiteral("/Default");
}

QJsonObject readJson(const QString &path)
{
    return QJsonDocument::fromJson(readFile(path)).object();
}

// "__MSG_name__" texts, from the extension's _locales in the browser's language.
QString localized(const QString &text, const QString &dir, const QString &defaultLocale)
{
    if (!text.startsWith(QLatin1String("__MSG_")) || !text.endsWith(QLatin1String("__")))
        return text;
    const QString key = text.mid(6, text.size() - 8).toLower();
    const QString lang = BrowserLanguage::active();
    const QStringList locales{QString(lang).replace(QLatin1Char('-'), QLatin1Char('_')), lang.section(QLatin1Char('-'), 0, 0),
                              defaultLocale, QStringLiteral("en")};
    for (const QString &locale : locales) {
        if (locale.isEmpty())
            continue;
        const QJsonObject messages = readJson(dir + QStringLiteral("/_locales/") + locale + QStringLiteral("/messages.json"));
        for (auto it = messages.begin(); it != messages.end(); ++it)
            if (it.key().toLower() == key)
                return it.value().toObject().value(QStringLiteral("message")).toString();
    }
    return text;
}

// The icon closest to toolbar size: the smallest of 32 px or more, else the largest.
QString iconPath(const QJsonValue &icons)
{
    if (icons.isString())
        return icons.toString();
    const QJsonObject sizes = icons.toObject();
    QString best;
    int bestSize = 0;
    for (auto it = sizes.begin(); it != sizes.end(); ++it) {
        const int size = it.key().toInt();
        const bool better = bestSize < 32 ? size > bestSize : size >= 32 && size < bestSize;
        if (better) {
            best = it.value().toString();
            bestSize = size;
        }
    }
    return best;
}

QUrl pageUrl(const QString &id, const QString &path)
{
    if (path.isEmpty())
        return {};
    return QUrl(QStringLiteral("chrome-extension://%1/%2").arg(id, path.startsWith(QLatin1Char('/')) ? path.mid(1) : path));
}

// The newest version folder of an installed extension (Extensions/<id>/<version>_0).
QString newestVersionDir(const QString &idDir)
{
    QString best;
    QVersionNumber bestVersion;
    for (const QString &name : QDir(idDir).entryList(QDir::Dirs | QDir::NoDotAndDotDot)) {
        const QVersionNumber v = QVersionNumber::fromString(name.section(QLatin1Char('_'), 0, 0));
        if (best.isEmpty() || v > bestVersion) {
            best = name;
            bestVersion = v;
        }
    }
    return best.isEmpty() ? QString() : idDir + QLatin1Char('/') + best;
}

} // namespace

Extensions *Extensions::instance()
{
    static auto *extensions = new Extensions;
    return extensions;
}

Extensions::Extensions()
{
    m_reload.setSingleShot(true);
    m_reload.setInterval(500);
    connect(&m_reload, &QTimer::timeout, this, &Extensions::reload);
    connect(&m_watcher, &QFileSystemWatcher::directoryChanged, &m_reload, qOverload<>(&QTimer::start));
    connect(&m_watcher, &QFileSystemWatcher::fileChanged, &m_reload, qOverload<>(&QTimer::start));
    reload();
}

void Extensions::watch()
{
    // Chromium replaces its preference files (write and rename): watched again each time.
    const QString dir = profileDir();
    QDir().mkpath(dir + QStringLiteral("/Extensions"));
    if (!m_watcher.files().isEmpty())
        m_watcher.removePaths(m_watcher.files());
    if (!m_watcher.directories().isEmpty())
        m_watcher.removePaths(m_watcher.directories());
    QStringList paths{dir + QStringLiteral("/Extensions")};
    for (const QString &file : {QStringLiteral("/Secure Preferences"), QStringLiteral("/Preferences")})
        if (QFileInfo::exists(dir + file))
            paths << dir + file;
    m_watcher.addPaths(paths);
}

void Extensions::reload()
{
    watch();
    const QString dir = profileDir();
    const QString installed = dir + QStringLiteral("/Extensions");
    // Their state: in Secure Preferences (or Preferences, depending on the build).
    QJsonObject settings;
    for (const QString &file : {QStringLiteral("/Preferences"), QStringLiteral("/Secure Preferences")}) {
        const QJsonObject s = readJson(dir + file).value(QStringLiteral("extensions")).toObject()
                                  .value(QStringLiteral("settings")).toObject();
        for (auto it = s.begin(); it != s.end(); ++it)
            settings.insert(it.key(), it.value());
    }
    // Everything installed (a new one is there before its state is written) and what
    // was loaded from a folder.
    QStringList ids = QDir(installed).entryList(QDir::Dirs | QDir::NoDotAndDotDot);
    ids.removeAll(QStringLiteral("Temp"));
    for (auto it = settings.begin(); it != settings.end(); ++it)
        if (!ids.contains(it.key()))
            ids << it.key();

    QList<Item> items;
    for (const QString &id : std::as_const(ids)) {
        const QJsonObject state = settings.value(id).toObject();
        const int location = state.value(QStringLiteral("location")).toInt(1);
        if (location == kComponent || location == kExternalComponent)
            continue;
        QString path = state.value(QStringLiteral("path")).toString();
        if (path.isEmpty())
            path = newestVersionDir(installed + QLatin1Char('/') + id);
        else if (QDir::isRelativePath(path))
            path = installed + QLatin1Char('/') + path;
        path = QDir::fromNativeSeparators(path);
        if (path.isEmpty() || !QFileInfo::exists(path + QStringLiteral("/manifest.json")))
            continue; // being installed or removed
        const QJsonObject manifest = readJson(path + QStringLiteral("/manifest.json"));
        if (manifest.contains(QStringLiteral("theme")) || manifest.contains(QStringLiteral("app")))
            continue;
        const QString locale = manifest.value(QStringLiteral("default_locale")).toString();
        Item item;
        item.id = id;
        item.name = localized(manifest.value(QStringLiteral("name")).toString(), path, locale);
        item.description = localized(manifest.value(QStringLiteral("description")).toString(), path, locale);
        item.version = manifest.value(QStringLiteral("version")).toString();
        item.unpacked = location == kUnpacked;
        item.enabled = state.value(QStringLiteral("disable_reasons")).toArray().isEmpty()
                       && state.value(QStringLiteral("disable_reasons")).toInt() == 0;
        // The toolbar button: "action" (Manifest V3), or "browser_action" / "page_action" (V2).
        QJsonObject action;
        for (const char *key : {"action", "browser_action", "page_action"})
            if (manifest.contains(QLatin1String(key))) {
                action = manifest.value(QLatin1String(key)).toObject();
                break;
            }
        item.popup = pageUrl(id, action.value(QStringLiteral("default_popup")).toString());
        const QString options = manifest.value(QStringLiteral("options_ui")).toObject().value(QStringLiteral("page")).toString();
        item.options = pageUrl(id, options.isEmpty() ? manifest.value(QStringLiteral("options_page")).toString() : options);
        QString icon = iconPath(action.value(QStringLiteral("default_icon")));
        if (icon.isEmpty())
            icon = iconPath(manifest.value(QStringLiteral("icons")));
        if (!icon.isEmpty())
            item.iconFile = path + QLatin1Char('/') + (icon.startsWith(QLatin1Char('/')) ? icon.mid(1) : icon);
        items << item;
    }
    std::sort(items.begin(), items.end(), [](const Item &a, const Item &b) {
        return a.name.compare(b.name, Qt::CaseInsensitive) < 0;
    });
    const auto same = [](const Item &a, const Item &b) {
        return a.id == b.id && a.name == b.name && a.version == b.version && a.enabled == b.enabled
               && a.popup == b.popup && a.iconFile == b.iconFile;
    };
    if (std::equal(items.begin(), items.end(), m_items.begin(), m_items.end(), same))
        return;
    m_items = items;
    emit changed();
}

Extensions::Item Extensions::item(const QString &id) const
{
    for (const Item &item : m_items)
        if (item.id == id)
            return item;
    return {};
}

QString Extensions::compatScript(int windowId)
{
    static const QString source = QString::fromUtf8(readFile(QStringLiteral(":/src/extcompat.js")));
    return QString(source).replace(QLatin1String("CID_WINDOW"), QString::number(windowId));
}

void Extensions::fixServiceWorkers()
{
    // An extension's service worker gets the script as it starts, then is detached (while
    // attached it would never stop when idle). Its code has run by then: calls made
    // later, from its event listeners (nearly all of them), go through the script.
    // Not Target.setAutoAttach, which would get it before its code runs: with
    // auto-attach on at the browser level, every page's window.open hangs, in Chrome
    // style ("Sign in with Google" stayed a blank tab, and its opener's renderer paused).
    // Discovering targets only watches.
    DevToolsPipe *pipe = DevToolsPipe::instance();
    if (!pipe->isRunning())
        return;
    connect(pipe, &DevToolsPipe::event, this, [pipe](const QString &method, const QJsonObject &params, const QString &) {
        if (method != QLatin1String("Target.targetCreated"))
            return;
        const QJsonObject target = params.value(QStringLiteral("targetInfo")).toObject();
        if (target.value(QStringLiteral("type")).toString() != QLatin1String("service_worker")
            || !target.value(QStringLiteral("url")).toString().startsWith(QLatin1String("chrome-extension://")))
            return;
        pipe->send(QStringLiteral("Target.attachToTarget"),
                   {{QStringLiteral("targetId"), target.value(QStringLiteral("targetId"))}, {QStringLiteral("flatten"), true}},
                   {}, [pipe](bool ok, const QJsonObject &result) {
                       const QString session = result.value(QStringLiteral("sessionId")).toString();
                       if (!ok || session.isEmpty())
                           return;
                       pipe->send(QStringLiteral("Runtime.evaluate"), {{QStringLiteral("expression"), compatScript()}},
                                  session, [pipe, session](bool, const QJsonObject &) {
                                      pipe->send(QStringLiteral("Target.detachFromTarget"),
                                                 {{QStringLiteral("sessionId"), session}});
                                  });
                   });
    });
    pipe->send(QStringLiteral("Target.setDiscoverTargets"),
               {{QStringLiteral("discover"), true},
                {QStringLiteral("filter"), QJsonArray{QJsonObject{{QStringLiteral("type"), QStringLiteral("service_worker")}}}}});
}

QIcon Extensions::icon(const Item &item)
{
    return item.iconFile.isEmpty() ? QIcon() : QIcon(item.iconFile);
}

QUrl Extensions::manageUrl(const QString &id)
{
    return QUrl(id.isEmpty() ? QStringLiteral("chrome://extensions/") : QStringLiteral("chrome://extensions/?id=") + id);
}

QUrl Extensions::storeUrl()
{
    return QUrl(QStringLiteral("https://chromewebstore.google.com/category/extensions"));
}
