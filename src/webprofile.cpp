#include "webprofile.h"
#include "engine.h"
#include "interceptor.h"
#include "language.h"
#include "qtcef.h"
#include "settings.h"

#include <QDir>
#include <QFile>
#include <QImage>
#include <QStandardPaths>

#include "include/cef_cookie.h"

namespace {

QString iconDir()
{
    return dataPath(QStringLiteral("favicons"), QStandardPaths::AppLocalDataLocation);
}

QString iconFile(const QString &key)
{
    return iconDir() + QLatin1Char('/') + key + QStringLiteral(".png");
}

QString iconKey(const QUrl &page)
{
    QString host = page.host().toLower();
    if (host.startsWith(QLatin1String("www.")))
        host.remove(0, 4);
    return host;
}

} // namespace

WebProfile::WebProfile(bool offTheRecord, QObject *parent)
    : QObject(parent)
    , m_offTheRecord(offTheRecord)
{
    CefRequestContextSettings settings;
    if (!offTheRecord) {
        const QString path = Engine::dataPath() + QStringLiteral("/Default");
        QDir().mkpath(path);
        CefString(&settings.cache_path) = toCef(QDir::toNativeSeparators(path));
    }
    CefString(&settings.accept_language_list) = toCef(BrowserLanguage::acceptLanguage());
    m_context = CefRequestContext::CreateContext(settings, new RequestInterceptor);
}

WebProfile::~WebProfile() = default;

void WebProfile::insertScript(const Script &script)
{
    for (Script &s : m_scripts) {
        if (s.name == script.name) {
            s = script;
            emit scriptsChanged();
            return;
        }
    }
    m_scripts.append(script);
    emit scriptsChanged();
}

void WebProfile::removeScript(const QString &name)
{
    if (m_scripts.removeIf([&name](const Script &s) { return s.name == name; }))
        emit scriptsChanged();
}

void WebProfile::setForceDark(bool on)
{
    if (on == m_forceDark)
        return;
    m_forceDark = on;
    emit forceDarkChanged(on);
}

QString WebProfile::downloadPath()
{
    return QStandardPaths::writableLocation(QStandardPaths::DownloadLocation);
}

void WebProfile::deleteAllCookies()
{
    if (CefRefPtr<CefCookieManager> cookies = m_context->GetCookieManager(nullptr))
        cookies->DeleteCookies(CefString(), CefString(), nullptr);
}

QIcon WebProfile::iconForPage(const QUrl &page) const
{
    const QString key = iconKey(page);
    if (key.isEmpty())
        return QIcon();
    if (const auto it = m_icons.constFind(key); it != m_icons.cend())
        return *it;
    if (m_offTheRecord)
        return QIcon();
    const QString file = iconFile(key);
    QIcon icon = QFile::exists(file) ? QIcon(file) : QIcon();
    const_cast<WebProfile *>(this)->m_icons.insert(key, icon);
    return icon;
}

void WebProfile::storeIcon(const QUrl &page, const QImage &image)
{
    const QString key = iconKey(page);
    if (key.isEmpty() || image.isNull())
        return;
    m_icons.insert(key, QIcon(QPixmap::fromImage(image)));
    if (!m_offTheRecord && QDir().mkpath(iconDir()))
        image.scaled(32, 32, Qt::KeepAspectRatio, Qt::SmoothTransformation)
            .save(iconFile(key), "PNG");
}
