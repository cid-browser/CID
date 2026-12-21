#include "startpage.h"
#include "library.h"
#include "browserwindow.h"
#include "defaultbrowser.h"
#include "downloads.h"
#include "extensions.h"
#include "searchengine.h"
#include "language.h"
#include "passwords.h"
#include "uilanguage.h"
#include "profile.h"
#include "settings.h"
#include "translator.h"

#include <QApplication>
#include <QDate>
#include <QDesktopServices>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QStandardPaths>
#include <QTimer>
#include <QIcon>
#include <QJsonArray>
#include <QLocale>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPointer>
#include <QRandomGenerator>
#include <QUrlQuery>

#include <algorithm>
#include <functional>
#include <utility>

namespace {

const QByteArray kScheme = QByteArrayLiteral("cid");
constexpr int kPage = 150; // visits per batch (the rest on scroll)

// Pages served by library.html.
constexpr char kHistoryPage[] = "historial";
constexpr char kBookmarksPage[] = "marcadores";
constexpr char kDownloadsPage[] = "descargas";
constexpr char kImportPage[] = "importar";
constexpr char kExtensionsPage[] = "extensiones";
constexpr char kSettingsPage[] = "configuracion";
constexpr char kPasswordsPage[] = "contrasenas";

QUrl pageUrl(const char *page)
{
    return QUrl(QString::fromLatin1(kScheme) + QLatin1Char(':') + QLatin1String(page));
}

// Key for this session: only internal pages know it.
const QString &secret()
{
    static const QString key = [] {
        QByteArray bytes(16, Qt::Uninitialized);
        QRandomGenerator::system()->fillRange(reinterpret_cast<quint32 *>(bytes.data()), 4);
        return QString::fromLatin1(bytes.toHex());
    }();
    return key;
}

void replyJson(SchemeJob *job, const QJsonValue &value)
{
    const QJsonDocument doc = value.isArray() ? QJsonDocument(value.toArray()) : QJsonDocument(value.toObject());
    job->reply("application/json", doc.toJson(QJsonDocument::Compact));
}

void replyOk(SchemeJob *job)
{
    replyJson(job, QJsonObject{});
}

void replyCancelled(SchemeJob *job)
{
    replyJson(job, QJsonObject{{QStringLiteral("cancelled"), true}});
}

// Asks the user (a dialog, with its own event loop) outside the request. An empty answer
// means cancelled; otherwise done() gets the answer, if the request is still alive.
void askThen(QObject *context, SchemeJob *job, std::function<QString()> ask,
             std::function<void(SchemeJob *, const QString &)> done)
{
    QPointer<SchemeJob> guard(job);
    QTimer::singleShot(0, context, [guard, ask = std::move(ask), done = std::move(done)] {
        const QString answer = ask();
        if (!guard)
            return;
        if (answer.isEmpty())
            replyCancelled(guard);
        else
            done(guard, answer);
    });
}

} // namespace

// cid:api/… parameters: pages send them with URLSearchParams, which encodes
// spaces as '+' (QUrlQuery doesn't decode them; a real '+' arrives as %2B).
class StartPage::Args
{
public:
    explicit Args(const QUrl &url)
        : m_query(url.query(QUrl::FullyEncoded).replace(QLatin1Char('+'), QLatin1String("%20")))
    {
    }
    QString operator()(const char *name) const { return m_query.queryItemValue(QLatin1String(name), QUrl::FullyDecoded); }

private:
    QUrlQuery m_query;
};

namespace {

} // namespace

StartPage::StartPage(WebProfile *profile)
    : QObject(profile)
    , m_profile(profile)
{
}

void StartPage::install(WebProfile *profile)
{
    // The scheme itself is registered in every process (cidscheme.h).
    QPointer<StartPage> handler = new StartPage(profile);
    profile->context()->RegisterSchemeHandlerFactory(kScheme.toStdString(), CefString(),
                                                     SchemeJob::factory([handler](SchemeJob *job) {
        if (handler)
            handler->requestStarted(job);
        else
            job->fail(SchemeJob::UrlNotFound);
    }));
}

QUrl StartPage::url(bool incognito)
{
    return QUrl(incognito ? QStringLiteral("cid:inicio?incognito") : QStringLiteral("cid:inicio"));
}

bool StartPage::isStartPage(const QUrl &url)
{
    return url.scheme() == QLatin1String(kScheme) && url.path() == QLatin1String("inicio");
}

QUrl StartPage::historyUrl()
{
    return pageUrl(kHistoryPage);
}

QUrl StartPage::bookmarksUrl()
{
    return pageUrl(kBookmarksPage);
}

QUrl StartPage::downloadsUrl()
{
    return pageUrl(kDownloadsPage);
}

QUrl StartPage::extensionsUrl()
{
    return pageUrl(kExtensionsPage);
}

QUrl StartPage::settingsUrl()
{
    return pageUrl(kSettingsPage);
}

QUrl StartPage::passwordsUrl()
{
    return pageUrl(kPasswordsPage);
}

bool StartPage::isLibraryPage(const QUrl &url)
{
    if (url.scheme() != QLatin1String(kScheme))
        return false;
    const QString path = url.path();
    for (const char *page : {kHistoryPage, kBookmarksPage, kPasswordsPage, kDownloadsPage, kImportPage, kExtensionsPage,
                             kSettingsPage}) {
        if (path == QLatin1String(page))
            return true;
    }
    return false;
}

void StartPage::requestStarted(SchemeJob *job)
{
    const QString path = job->requestUrl().path();
    if (path.startsWith(QLatin1String("api/")) || path == QLatin1String("favicon") || path == QLatin1String("fileicon")) {
        // Internal pages only: they send the key and never come from a website.
        const QString initiator = job->initiator().scheme();
        const bool fromWeb = !initiator.isEmpty() && initiator != QLatin1String(kScheme);
        if (fromWeb || QUrlQuery(job->requestUrl()).queryItemValue(QStringLiteral("k")) != secret()) {
            job->fail(SchemeJob::RequestDenied);
            return;
        }
        if (path == QLatin1String("favicon"))
            favicon(job);
        else if (path == QLatin1String("fileicon"))
            fileIcon(job);
        else
            api(job, path.mid(4));
        return;
    }
    if (path == QLatin1String("inicio")) {
        // The search engine chosen in Settings.
        const SearchEngine::Engine &engine = SearchEngine::current();
        QByteArray html = UiLanguage::translateHtml(QStringLiteral("start"), readFile(QStringLiteral(":/src/start.html")));
        html.replace("{{ENGINE_NAME}}", engine.name.toHtmlEscaped().toUtf8());
        html.replace("{{ENGINE_URL}}", engine.url.toUtf8());
        job->reply("text/html", html);
    } else if (isLibraryPage(job->requestUrl())) {
        QByteArray html = UiLanguage::translateHtml(QStringLiteral("library"), readFile(QStringLiteral(":/src/library.html")));
        html.replace("{{KEY}}", secret().toLatin1());
        html.replace("{{VERSION}}", QApplication::applicationVersion().toHtmlEscaped().toUtf8());
        job->reply("text/html", html);
    } else if (path == QLatin1String("logo.png")) {
        job->reply("image/png", readFile(QStringLiteral(":/assets/icons/cid-256.png")));
    } else {
        job->fail(SchemeJob::UrlNotFound);
    }
}

void StartPage::api(SchemeJob *job, const QString &call)
{
    const Args arg(job->requestUrl());
    Library *library = Library::instance();

    if (call == QLatin1String("history")) {
        // Search title and address; in batches, newest to oldest.
        const QString q = arg("q").trimmed();
        const int offset = std::max(0, arg("offset").toInt());
        QJsonArray items;
        int matched = 0;
        bool more = false;
        for (const Library::Entry &e : library->history()) {
            if (!q.isEmpty() && !e.title.contains(q, Qt::CaseInsensitive)
                && !e.url.toString().contains(q, Qt::CaseInsensitive))
                continue;
            if (matched++ < offset)
                continue;
            if (items.size() == kPage) {
                more = true;
                break;
            }
            items.append(Library::toJson(e));
        }
        replyJson(job, QJsonObject{{QStringLiteral("items"), items}, {QStringLiteral("more"), more}});
    } else if (call == QLatin1String("history/remove")) {
        library->removeVisit(QUrl(arg("u")), arg("d").toLongLong());
        replyOk(job);
    } else if (call == QLatin1String("history/clear")) {
        library->clearHistory();
        replyOk(job);
    } else if (call == QLatin1String("search")) {
        QJsonArray items;
        for (const SearchEngine::Engine &e : SearchEngine::all())
            items.append(QJsonObject{{QStringLiteral("id"), e.id}, {QStringLiteral("name"), e.name},
                                     {QStringLiteral("site"), e.site}});
        replyJson(job, QJsonObject{{QStringLiteral("items"), items},
                                   {QStringLiteral("current"), SearchEngine::current().id}});
    } else if (call == QLatin1String("search/set")) {
        SearchEngine::setCurrent(arg("id"));
        replyJson(job, QJsonObject{{QStringLiteral("current"), SearchEngine::current().id}});
    } else if (call == QLatin1String("language")) {
        QJsonArray items;
        for (const BrowserLanguage::Language &l : BrowserLanguage::all())
            items.append(QJsonObject{{QStringLiteral("code"), l.code}, {QStringLiteral("name"), l.name}});
        replyJson(job, QJsonObject{{QStringLiteral("items"), items},
                                   {QStringLiteral("chosen"), BrowserLanguage::chosen()},
                                   {QStringLiteral("active"), BrowserLanguage::active()},
                                   {QStringLiteral("system"), QLocale::system().nativeLanguageName()}});
    } else if (call == QLatin1String("language/set")) {
        BrowserLanguage::setChosen(arg("code"));
        replyJson(job, QJsonObject{{QStringLiteral("chosen"), BrowserLanguage::chosen()}});
    } else if (call == QLatin1String("restart")) {
        replyOk(job);
        QTimer::singleShot(150, qApp, &BrowserWindow::restart);
    } else if (call == QLatin1String("appearance")) {
        replyJson(job, QJsonObject{{QStringLiteral("forceDark"), forceDarkEnabled()}});
    } else if (call == QLatin1String("appearance/set")) {
        const bool on = arg("dark") == QLatin1String("1");
        replyJson(job, QJsonObject{{QStringLiteral("forceDark"), on}});
        QTimer::singleShot(0, qApp, [on] { setForceDark(on); }); // reloads pages: outside this request
    } else if (call == QLatin1String("hardware")) {
        replyJson(job, QJsonObject{{QStringLiteral("enabled"), hardwareAccelerationSetting()},
                                   {QStringLiteral("active"), hardwareAccelerationActive()}});
    } else if (call == QLatin1String("chromestyle")) {
        replyJson(job, QJsonObject{{QStringLiteral("enabled"), chromeStyleSetting()},
                                   {QStringLiteral("active"), chromeStyleActive()}});
    } else if (call == QLatin1String("chromestyle/set")) {
        setChromeStyle(arg("on") == QLatin1String("1"));
        replyJson(job, QJsonObject{{QStringLiteral("enabled"), chromeStyleSetting()}});
    } else if (call == QLatin1String("hardware/set")) {
        setHardwareAcceleration(arg("on") == QLatin1String("1"));
        replyJson(job, QJsonObject{{QStringLiteral("enabled"), hardwareAccelerationSetting()}});
    } else if (call == QLatin1String("default")) {
        const DefaultBrowser::Support support = DefaultBrowser::support();
        replyJson(job, QJsonObject{
            {QStringLiteral("support"), support == DefaultBrowser::Support::Direct ? QStringLiteral("direct")
                                        : support == DefaultBrowser::Support::SystemSettings ? QStringLiteral("system")
                                                                                             : QStringLiteral("none")},
            {QStringLiteral("isDefault"), DefaultBrowser::isDefault()}});
    } else if (call == QLatin1String("default/set")) {
        const bool ok = DefaultBrowser::makeDefault();
        replyJson(job, QJsonObject{{QStringLiteral("ok"), ok},
                                   {QStringLiteral("isDefault"), DefaultBrowser::isDefault()}});
    } else if (call == QLatin1String("cookies/clear")) {
        // Normal window only: incognito ones already clear them on close.
        if (WebProfile *profile = existingPersistentProfile())
            profile->deleteAllCookies();
        replyOk(job);
    } else if (call == QLatin1String("passwords") || call.startsWith(QLatin1String("passwords/"))) {
        passwords(job, call, arg);
    } else if (call == QLatin1String("bookmarks")) {
        QJsonArray items;
        for (const Library::Entry &e : library->bookmarks())
            items.append(Library::toJson(e));
        replyJson(job, items);
    } else if (call == QLatin1String("bookmarks/remove")) {
        library->removeBookmark(QUrl(arg("u")));
        replyOk(job);
    } else if (call == QLatin1String("bookmarks/rename")) {
        library->renameBookmark(QUrl(arg("u")), arg("t"));
        replyOk(job);
    } else if (call == QLatin1String("bookmarks/move")) {
        library->moveBookmark(arg("from").toInt(), arg("to").toInt());
        replyOk(job);
    } else if (call == QLatin1String("bookmarks/import")) {
        importBookmarks(job);
    } else if (call == QLatin1String("bookmarks/export")) {
        exportBookmarks(job);
    } else if (call == QLatin1String("downloads") || call.startsWith(QLatin1String("downloads/"))) {
        downloads(job, call, arg);
    } else if (call == QLatin1String("ext") || call.startsWith(QLatin1String("ext/"))) {
        extensions(job, call, arg);
    } else {
        job->fail(SchemeJob::UrlNotFound);
    }
}

void StartPage::importBookmarks(SchemeJob *job)
{
    askThen(this, job, [] {
        return QFileDialog::getOpenFileName(
            QApplication::activeWindow(), tr("Importar marcadores"),
            QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation),
            tr("Marcadores HTML (*.html *.htm);;Todos los ficheros (*)"));
    }, [](SchemeJob *job, const QString &path) {
        const auto [found, added] = Library::instance()->importBookmarks(path);
        replyJson(job, QJsonObject{{QStringLiteral("file"), QFileInfo(path).fileName()},
                                   {QStringLiteral("found"), found},
                                   {QStringLiteral("added"), added}});
    });
}

void StartPage::exportBookmarks(SchemeJob *job)
{
    QPointer<WebProfile> profile = m_profile;
    askThen(this, job, [] {
        // Same name Brave uses: bookmarks_5_12_26.html
        const QDate today = QDate::currentDate();
        const QString name = QStringLiteral("marcadores_%1_%2_%3.html")
                                 .arg(QString::number(today.day()), QString::number(today.month()),
                                      QString::number(today.year() % 100));
        return QFileDialog::getSaveFileName(
            QApplication::activeWindow(), tr("Exportar marcadores"),
            QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation) + QLatin1Char('/') + name,
            tr("Marcadores HTML (*.html)"));
    }, [profile](SchemeJob *job, const QString &path) {
        // Icons the bookmark doesn't have stored, from CID's icon cache (no network).
        QHash<QUrl, QString> icons;
        for (const Library::Entry &e : Library::instance()->bookmarks()) {
            if (!e.icon.isEmpty() || !profile)
                continue;
            const QString data = Library::iconToData(profile->iconForPage(e.url));
            if (!data.isEmpty())
                icons.insert(e.url, data);
        }
        const bool ok = Library::instance()->exportBookmarks(path, icons);
        const int count = Library::instance()->bookmarks().size();
        replyJson(job, QJsonObject{{QStringLiteral("file"), QFileInfo(path).fileName()},
                                   {QStringLiteral("ok"), ok},
                                   {QStringLiteral("count"), count}});
    });
}

void StartPage::favicon(SchemeJob *job)
{
    // Site icon from CID's icon cache (no network).
    const QUrl page(QUrlQuery(job->requestUrl()).queryItemValue(QStringLiteral("u"), QUrl::FullyDecoded));
    const QIcon icon = Library::isRecordable(page) ? m_profile->iconForPage(page) : QIcon();
    if (icon.isNull()) {
        job->fail(SchemeJob::UrlNotFound);
        return;
    }
    job->reply("image/png", Library::pngData(icon, 32));
}

void StartPage::fileIcon(SchemeJob *job)
{
    // A download's icon: its file type's (see Download::icon).
    const Download *d = Downloads::instance()->find(
        QUrlQuery(job->requestUrl()).queryItemValue(QStringLiteral("id")).toInt());
    const QByteArray png = d && Downloads::instance()->visibleTo(m_profile).contains(d)
                               ? Library::pngData(d->icon(), 32) : QByteArray();
    if (png.isEmpty())
        job->fail(SchemeJob::UrlNotFound);
    else
        job->reply("image/png", png);
}

void StartPage::downloads(SchemeJob *job, const QString &call, const Args &arg)
{
    // This profile's downloads: an incognito window's page sees only its own.
    Downloads *all = Downloads::instance();
    const QList<Download *> visible = all->visibleTo(m_profile);
    if (call == QLatin1String("downloads")) {
        QJsonArray items;
        for (auto it = visible.crbegin(); it != visible.crend(); ++it) { // newest first
            const Download *d = *it;
            static const char *const states[] = {"progress", "completed", "cancelled", "interrupted"};
            items.append(QJsonObject{{QStringLiteral("id"), d->id()},
                                     {QStringLiteral("name"), d->fileName()},
                                     {QStringLiteral("path"), QDir::toNativeSeparators(d->path())},
                                     {QStringLiteral("url"), d->url().toString()},
                                     {QStringLiteral("state"), QLatin1String(states[d->state()])},
                                     {QStringLiteral("paused"), d->isPaused()},
                                     {QStringLiteral("exists"), d->fileExists()},
                                     {QStringLiteral("received"), double(d->receivedBytes())},
                                     {QStringLiteral("total"), double(d->totalBytes())},
                                     {QStringLiteral("speed"), double(d->bytesPerSecond())},
                                     {QStringLiteral("started"), double(d->started().toSecsSinceEpoch())},
                                     {QStringLiteral("sizeText"), formatBytes(d->totalBytes() > 0 ? d->totalBytes() : d->receivedBytes())},
                                     {QStringLiteral("receivedText"), formatBytes(d->receivedBytes())},
                                     {QStringLiteral("speedText"), formatBytes(d->bytesPerSecond())}});
        }
        replyJson(job, items);
        return;
    }
    if (call == QLatin1String("downloads/clear")) {
        all->removeFinished(visible);
        replyOk(job);
        return;
    }
    if (call == QLatin1String("downloads/folder")) {
        QDesktopServices::openUrl(QUrl::fromLocalFile(WebProfile::downloadPath()));
        replyOk(job);
        return;
    }
    Download *d = all->find(arg("id").toInt());
    if (!d || !visible.contains(d)) {
        job->fail(SchemeJob::UrlNotFound);
        return;
    }
    if (call == QLatin1String("downloads/pause")) {
        d->pause();
    } else if (call == QLatin1String("downloads/resume")) {
        d->resume();
    } else if (call == QLatin1String("downloads/cancel")) {
        d->cancel();
    } else if (call == QLatin1String("downloads/remove")) {
        all->remove(d);
    } else if (call == QLatin1String("downloads/open")) {
        if (d->fileExists())
            QDesktopServices::openUrl(QUrl::fromLocalFile(d->path()));
    } else if (call == QLatin1String("downloads/show")) {
        if (d->fileExists())
            showInFolder(d->path());
        else
            QDesktopServices::openUrl(QUrl::fromLocalFile(d->directory()));
    } else if (call == QLatin1String("downloads/retry")) {
        const QUrl url = d->url();
        all->remove(d);
        BrowserWindow::startDownload(m_profile, url);
    } else {
        job->fail(SchemeJob::UrlNotFound);
        return;
    }
    replyOk(job);
}

void StartPage::passwords(SchemeJob *job, const QString &call, const Args &arg)
{
    // Chromium's password manager does the work (see passwords.h); its answers come later.
    if (call == QLatin1String("passwords")) {
        const bool available = Passwords::available();
        replyJson(job, QJsonObject{{QStringLiteral("available"), available},
                                   {QStringLiteral("offerToSave"), available && Passwords::offerToSave()}});
        return;
    }
    if (!Passwords::available()) {
        replyJson(job, QJsonObject{{QStringLiteral("error"), QStringLiteral("unavailable")}});
        return;
    }
    QPointer<SchemeJob> guard(job);
    auto reply = [guard](const QJsonValue &result, const QString &error) {
        if (!guard)
            return;
        if (!error.isEmpty())
            replyJson(guard, QJsonObject{{QStringLiteral("error"), error}});
        else if (result.isArray())
            replyJson(guard, QJsonObject{{QStringLiteral("items"), result}});
        else
            replyJson(guard, result.isObject() ? result.toObject() : QJsonObject{{QStringLiteral("ok"), result}});
    };
    if (call == QLatin1String("passwords/set")) {
        Passwords::setOfferToSave(arg("on") == QLatin1String("1"));
        replyJson(job, QJsonObject{{QStringLiteral("offerToSave"), Passwords::offerToSave()}});
    } else if (call == QLatin1String("passwords/list")) {
        Passwords::list(reply);
    } else if (call == QLatin1String("passwords/reveal")) {
        Passwords::reveal(arg("id").toInt(), reply);
    } else if (call == QLatin1String("passwords/add")) {
        QString typed = arg("url").trimmed();
        if (!typed.contains(QLatin1String("://")))
            typed.prepend(QLatin1String("https://")); // as the address bar would
        const QUrl url(typed, QUrl::StrictMode);
        if (!url.isValid() || url.host().isEmpty()
            || (url.scheme() != QLatin1String("https") && url.scheme() != QLatin1String("http"))) {
            replyJson(job, QJsonObject{{QStringLiteral("error"), QStringLiteral("url")}});
            return;
        }
        Passwords::add(url.toString(), arg("username"), arg("password"), arg("note"), reply);
    } else if (call == QLatin1String("passwords/change")) {
        Passwords::change(arg("id").toInt(), arg("username"), arg("password"), arg("note"), reply);
    } else if (call == QLatin1String("passwords/remove")) {
        Passwords::remove(arg("id").toInt(), reply);
    } else if (call == QLatin1String("passwords/import")) {
        askThen(this, job, [] {
            return QFileDialog::getOpenFileName(
                QApplication::activeWindow(), tr("Importar contraseñas"),
                QStandardPaths::writableLocation(QStandardPaths::DownloadLocation),
                tr("Contraseñas CSV (*.csv);;Todos los ficheros (*)"));
        }, [](SchemeJob *job, const QString &path) {
            const QString file = QFileInfo(path).fileName();
            if (!Passwords::isPasswordsCsv(path)) {
                replyJson(job, QJsonObject{{QStringLiteral("file"), file}, {QStringLiteral("error"), QStringLiteral("format")}});
                return;
            }
            QPointer<SchemeJob> guard(job);
            Passwords::importFile(path, [guard, file](const QJsonValue &result, const QString &error) {
                if (!guard)
                    return;
                QJsonObject answer = error.isEmpty() ? result.toObject() : QJsonObject{{QStringLiteral("error"), error}};
                answer.insert(QStringLiteral("file"), file);
                replyJson(guard, answer);
            });
        });
    } else if (call == QLatin1String("passwords/import/continue")) {
        QList<int> replace;
        for (const QString &id : arg("replace").split(QLatin1Char(','), Qt::SkipEmptyParts))
            replace << id.toInt();
        Passwords::continueImport(replace, reply);
    } else if (call == QLatin1String("passwords/export")) {
        askThen(this, job, [] {
            // Brave's name: Brave Passwords.csv
            return QFileDialog::getSaveFileName(
                QApplication::activeWindow(), tr("Exportar contraseñas"),
                QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation) + QLatin1Char('/')
                    + tr("Contraseñas de CID.csv"),
                tr("Contraseñas CSV (*.csv)"));
        }, [](SchemeJob *job, const QString &path) {
            QPointer<SchemeJob> guard(job);
            const QString file = QFileInfo(path).fileName();
            Passwords::exportTo(path, [guard, file](const QJsonValue &result, const QString &error) {
                if (!guard)
                    return;
                QJsonObject answer = error.isEmpty() ? result.toObject() : QJsonObject{{QStringLiteral("error"), error}};
                answer.insert(QStringLiteral("file"), file);
                replyJson(guard, answer);
            });
        });
    } else {
        job->fail(SchemeJob::UrlNotFound);
    }
}

void StartPage::extensions(SchemeJob *job, const QString &call, const Args &arg)
{
    // The translator, built in, and Chrome extensions: Chromium installs and manages
    // those (Chrome Web Store, chrome://extensions); this page lists them and links there.
    TranslateService *translate = TranslateService::instance();
    if (call == QLatin1String("ext")) {
        QJsonArray items;
        for (const Extensions::Item &item : Extensions::instance()->items())
            items.append(QJsonObject{{QStringLiteral("id"), item.id},
                                     {QStringLiteral("name"), item.name},
                                     {QStringLiteral("version"), item.version},
                                     {QStringLiteral("description"), item.description},
                                     {QStringLiteral("enabled"), item.enabled},
                                     {QStringLiteral("unpacked"), item.unpacked},
                                     {QStringLiteral("options"), item.options.isValid()},
                                     {QStringLiteral("icon"), Library::iconToData(Extensions::icon(item))}});
        replyJson(job, QJsonObject{{QStringLiteral("translate"), QJsonObject{
                                       {QStringLiteral("enabled"), translate->isEnabled()},
                                       {QStringLiteral("target"), TranslateService::languageName(translate->targetLanguage())}}},
                                   {QStringLiteral("chromeStyle"), chromeStyleActive()},
                                   {QStringLiteral("items"), items}});
    } else if (call == QLatin1String("ext/translate")) {
        translate->setEnabled(arg("on") == QLatin1String("1"));
        replyOk(job);
    } else if (call == QLatin1String("ext/open")) {
        // chrome:// and chrome-extension:// pages: a page can't link to them, CID opens them.
        const QString what = arg("what");
        const Extensions::Item item = Extensions::instance()->item(arg("id"));
        const QUrl url = what == QLatin1String("store")     ? Extensions::storeUrl()
                         : what == QLatin1String("options") ? item.options
                                                            : Extensions::manageUrl(item.id);
        replyOk(job);
        if (url.isValid())
            QTimer::singleShot(0, qApp, [url] { BrowserWindow::openInNewTab(url); });
    } else {
        job->fail(SchemeJob::UrlNotFound);
    }
}
