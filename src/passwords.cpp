#include "passwords.h"
#include "engine.h"
#include "profile.h"
#include "qtcef.h"

#include <QApplication>
#include <QFile>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPointer>
#include <QSaveFile>
#include <QTimer>
#include <QWidget>

#include "include/cef_browser.h"
#include "include/cef_client.h"

namespace {

constexpr char kOfferToSave[] = "credentials_enable_service";
constexpr int kIdleMs = 2 * 60 * 1000;   // the hidden page closes after this without calls
constexpr int kStartMs = 20 * 1000;      // to load it, at most

// A JavaScript literal for any text.
QString js(const QString &text)
{
    const QByteArray array = QJsonDocument(QJsonArray{text}).toJson(QJsonDocument::Compact);
    return QString::fromUtf8(array.mid(1, array.size() - 2));
}

// The bridge: chrome://password-manager in a browser with no window anyone sees, where
// chrome.passwordsPrivate (the API of that page) does the work. Calls are JavaScript run
// in it through the DevTools protocol, which returns what their promise gives.
class Bridge : public QObject
{
public:
    static Bridge *instance()
    {
        static Bridge *bridge = new Bridge(qApp);
        return bridge;
    }

    // Runs an expression (a promise, or a value) in the page; done gets its value.
    void call(const QString &expression, Passwords::Done done)
    {
        m_queue.append({expression, std::move(done)});
        m_idle.start();
        if (m_ready)
            flush();
        else
            open();
    }

    // The next file dialog of the page (the importer's) gets this file.
    void setFileForDialog(const QString &path) { m_fileForDialog = path; }

    // While an import waits for continueImport(), the page must stay.
    void setBusy(bool busy) { m_busy = busy; }

    void close()
    {
        m_idle.stop();
        if (m_browser)
            m_browser->GetHost()->CloseBrowser(true);
        failAll(QStringLiteral("closed"));
    }

    // ---- From CEF ----

    void created(CefRefPtr<CefBrowser> browser)
    {
        m_browser = browser;
        m_registration = browser->GetHost()->AddDevToolsMessageObserver(m_observer);
    }

    void loaded(CefRefPtr<CefBrowser> browser)
    {
        const QUrl url = urlFromCef(browser->GetMainFrame()->GetURL());
        if (url.scheme() != QLatin1String("chrome") || url.host() != QLatin1String("password-manager"))
            return;
        m_ready = true;
        m_start.stop();
        flush();
    }

    void closed()
    {
        m_registration = nullptr;
        m_browser = nullptr;
        m_ready = false;
        m_busy = false;
        m_fileForDialog.clear();
        if (m_host)
            m_host->deleteLater();
        m_host = nullptr;
        failAll(QStringLiteral("closed"));
    }

    bool fileDialog(CefRefPtr<CefFileDialogCallback> callback)
    {
        // Only the file CID chose: nothing of this page is ever shown.
        if (m_fileForDialog.isEmpty())
            callback->Cancel();
        else
            callback->Continue({toCef(m_fileForDialog)});
        m_fileForDialog.clear();
        return true;
    }

    void result(int id, bool ok, const QByteArray &json)
    {
        const Passwords::Done done = m_calls.take(id);
        if (!done)
            return;
        const QJsonObject answer = QJsonDocument::fromJson(json).object();
        if (!ok) {
            done({}, answer.value(QStringLiteral("message")).toString(QStringLiteral("error")));
        } else if (answer.contains(QStringLiteral("exceptionDetails"))) {
            const QJsonObject details = answer.value(QStringLiteral("exceptionDetails")).toObject();
            const QString text = details.value(QStringLiteral("exception")).toObject()
                                     .value(QStringLiteral("description")).toString();
            done({}, text.isEmpty() ? details.value(QStringLiteral("text")).toString() : text);
        } else {
            done(answer.value(QStringLiteral("result")).toObject().value(QStringLiteral("value")), {});
        }
        if (m_calls.isEmpty() && m_queue.isEmpty())
            m_idle.start();
    }

private:
    class Client;

    struct Pending {
        QString expression;
        Passwords::Done done;
    };

    explicit Bridge(QObject *parent);

    void open()
    {
        if (m_browser || m_host)
            return; // on its way
        if (!Passwords::available()) {
            failAll(QStringLiteral("unavailable"));
            return;
        }
        m_host = new QWidget(); // never shown: the page draws nowhere
        m_host->setAttribute(Qt::WA_DontShowOnScreen);
        m_host->resize(800, 600);
        CefWindowInfo info;
        info.SetAsChild(CefWindowHandle(m_host->winId()), CefRect(0, 0, 800, 600));
        info.runtime_style = CEF_RUNTIME_STYLE_CHROME;
        CefBrowserSettings settings;
        settings.background_color = kPageBackground;
        CefBrowserHost::CreateBrowser(info, m_client, CefString("chrome://password-manager/passwords"), settings,
                                      nullptr, persistentProfile()->context());
        m_start.start();
    }

    void flush()
    {
        while (!m_queue.isEmpty() && m_browser) {
            Pending next = m_queue.takeFirst();
            const int id = m_nextId++;
            m_calls.insert(id, std::move(next.done));
            const QJsonObject params{{QStringLiteral("expression"), next.expression},
                                     {QStringLiteral("awaitPromise"), true},
                                     {QStringLiteral("returnByValue"), true},
                                     {QStringLiteral("userGesture"), true}};
            if (!m_browser->GetHost()->ExecuteDevToolsMethod(id, "Runtime.evaluate", toCefDict(params)))
                if (const Passwords::Done done = m_calls.take(id))
                    done({}, QStringLiteral("devtools"));
        }
    }

    void failAll(const QString &error)
    {
        const QList<Pending> queue = std::exchange(m_queue, {});
        const QHash<int, Passwords::Done> calls = std::exchange(m_calls, {});
        for (const Pending &p : queue)
            p.done({}, error);
        for (const Passwords::Done &done : calls)
            done({}, error);
    }

    CefRefPtr<CefClient> m_client;
    CefRefPtr<CefDevToolsMessageObserver> m_observer; // the same object
    CefRefPtr<CefBrowser> m_browser;
    CefRefPtr<CefRegistration> m_registration;
    QPointer<QWidget> m_host;
    bool m_ready = false;
    bool m_busy = false;
    QString m_fileForDialog;
    QList<Pending> m_queue;
    QHash<int, Passwords::Done> m_calls;
    int m_nextId = 1;
    QTimer m_idle;
    QTimer m_start;
};

class Bridge::Client : public CefClient,
                       public CefLifeSpanHandler,
                       public CefLoadHandler,
                       public CefDialogHandler,
                       public CefDevToolsMessageObserver
{
public:
    explicit Client(Bridge *bridge)
        : m_bridge(bridge)
    {
    }

    CefRefPtr<CefLifeSpanHandler> GetLifeSpanHandler() override { return this; }
    CefRefPtr<CefLoadHandler> GetLoadHandler() override { return this; }
    CefRefPtr<CefDialogHandler> GetDialogHandler() override { return this; }

    void OnAfterCreated(CefRefPtr<CefBrowser> browser) override
    {
        Engine::browserCreated();
        m_bridge->created(browser);
    }

    bool OnBeforePopup(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame>, int, const CefString &, const CefString &,
                       cef_window_open_disposition_t, bool, const CefPopupFeatures &, CefWindowInfo &,
                       CefRefPtr<CefClient> &, CefBrowserSettings &, CefRefPtr<CefDictionaryValue> &,
                       bool *) override
    {
        return true; // nothing opens from it
    }

    void OnBeforeClose(CefRefPtr<CefBrowser>) override
    {
        m_bridge->closed();
        Engine::browserClosed();
    }

    void OnLoadingStateChange(CefRefPtr<CefBrowser> browser, bool loading, bool, bool) override
    {
        if (!loading)
            m_bridge->loaded(browser);
    }

    bool OnFileDialog(CefRefPtr<CefBrowser>, FileDialogMode, const CefString &, const CefString &,
                      const std::vector<CefString> &, const std::vector<CefString> &,
                      const std::vector<CefString> &, CefRefPtr<CefFileDialogCallback> callback) override
    {
        return m_bridge->fileDialog(callback);
    }

    void OnDevToolsMethodResult(CefRefPtr<CefBrowser>, int id, bool success, const void *result,
                                size_t size) override
    {
        m_bridge->result(id, success, QByteArray(static_cast<const char *>(result), qsizetype(size)));
    }

private:
    Bridge *m_bridge;
    IMPLEMENT_REFCOUNTING(Client);
};

Bridge::Bridge(QObject *parent)
    : QObject(parent)
{
    CefRefPtr<Client> client = new Client(this);
    m_client = client;
    m_observer = client;
    m_idle.setSingleShot(true);
    m_idle.setInterval(kIdleMs);
    connect(&m_idle, &QTimer::timeout, this, [this] {
        if (m_busy || !m_calls.isEmpty() || !m_queue.isEmpty())
            m_idle.start();
        else if (m_browser)
            m_browser->GetHost()->CloseBrowser(true);
    });
    m_start.setSingleShot(true);
    m_start.setInterval(kStartMs);
    connect(&m_start, &QTimer::timeout, this, [this] {
        if (!m_ready)
            failAll(QStringLiteral("not loaded"));
    });
}

// The page's API, under a short name, in every call; and an entry's site (its first domain:
// several when Chromium groups affiliated ones), as the manager shows it.
const QString kApi = QStringLiteral(
    "const P = chrome.passwordsPrivate; "
    "const site = e => (e.affiliatedDomains && e.affiliatedDomains[0]) || {name: '', url: ''}; "
    "const saved = async () => (await P.getSavedPasswordList()).filter(e => !e.isPasskey && !e.hidden); "
    // A change shows in the list a moment after its promise: until then, wait (at most 2 s).
    "const settle = async ok => { for (let i = 0; i < 40 && !ok(await saved()); ++i) "
    "  await new Promise(r => setTimeout(r, 50)); }; ");

// Import results, with names for its enums.
const QString kImportResults = QStringLiteral(
    "const name = (e, v) => Object.keys(e).find(k => e[k] === v) || String(v); "
    "const results = r => ({status: name(P.ImportResultsStatus, r.status), imported: r.numberImported || 0, "
    "  entries: (r.displayedEntries || []).map(e => ({id: e.id, url: e.url || '', username: e.username || '', "
    "  status: name(P.ImportEntryStatus, e.status)}))}); ");

void callAsync(const QString &body, Passwords::Done done)
{
    Bridge::instance()->call(QStringLiteral("(async () => { ") + kApi + body + QStringLiteral(" })()"),
                             std::move(done));
}

QString csvField(const QString &value)
{
    if (!value.contains(QLatin1Char(',')) && !value.contains(QLatin1Char('"')) && !value.contains(QLatin1Char('\n'))
        && !value.contains(QLatin1Char('\r')))
        return value;
    QString quoted = value;
    quoted.replace(QLatin1Char('"'), QLatin1String("\"\""));
    return QLatin1Char('"') + quoted + QLatin1Char('"');
}

} // namespace

namespace Passwords {

bool available()
{
    return chromeStyleActive();
}

bool offerToSave()
{
    CefRefPtr<CefValue> value = persistentProfile()->context()->GetPreference(kOfferToSave);
    return !value || value->GetType() != VTYPE_BOOL || value->GetBool();
}

void setOfferToSave(bool on)
{
    CefRefPtr<CefValue> value = CefValue::Create();
    value->SetBool(on);
    CefString error;
    persistentProfile()->context()->SetPreference(kOfferToSave, value, error);
}

void list(Done done)
{
    // Passkeys have no password to show: only passwords.
    callAsync(QStringLiteral(
        "const list = await saved(); "
        "return list.map(e => ({id: e.id, site: site(e).name, url: site(e).url, username: e.username || ''}))"
        "  .sort((a, b) => a.site.localeCompare(b.site) || a.username.localeCompare(b.username));"),
        std::move(done));
}

void reveal(int id, Done done)
{
    callAsync(QStringLiteral("const [c] = await P.requestCredentialsDetails([%1]); "
                             "return {password: c.password || '', note: c.note || ''};").arg(id),
              std::move(done));
}

void add(const QString &url, const QString &username, const QString &password, const QString &note, Done done)
{
    callAsync(QStringLiteral("const before = (await saved()).length; "
                             "await P.addPassword({url: %1, username: %2, password: %3, note: %4, "
                             "useAccountStore: false}); await settle(l => l.length > before); return true;")
                  .arg(js(url), js(username), js(password), js(note)),
              std::move(done));
}

void change(int id, const QString &username, const QString &password, const QString &note, Done done)
{
    // Chromium replaces the entry (a new id) when it changes; a note alone may keep it.
    callAsync(QStringLiteral("const before = JSON.stringify(await saved()); "
                             "const [c] = await P.requestCredentialsDetails([%1]); "
                             "const noteOnly = c.username === %2 && c.password === %3; "
                             "c.username = %2; c.password = %3; c.note = %4; "
                             "await P.changeCredential(c); "
                             "if (!noteOnly) await settle(l => JSON.stringify(l) !== before); return true;")
                  .arg(QString::number(id), js(username), js(password), js(note)),
              std::move(done));
}

void remove(int id, Done done)
{
    callAsync(QStringLiteral("const e = (await saved()).find(e => e.id === %1); "
                             "if (!e) return false; P.removeCredential(e.id, e.storedIn); "
                             "await settle(l => !l.some(x => x.id === e.id)); return true;").arg(id),
              std::move(done));
}

bool isPasswordsCsv(const QString &path)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return false;
    // Brave and Chrome: name,url,username,password,note. Firefox, Bitwarden… name theirs
    // differently; Chromium's importer knows them, it only needs a password column.
    const QString header = QString::fromUtf8(f.readLine(4096)).toLower();
    return header.contains(QLatin1String("password")) && header.contains(QLatin1Char(','));
}

void importFile(const QString &path, Done done)
{
    Bridge *bridge = Bridge::instance();
    bridge->setFileForDialog(path); // the importer asks for the file: it gets this one
    callAsync(kImportResults + QStringLiteral(
        "const r = results(await P.importPasswords(P.PasswordStoreSet.DEVICE)); "
        "if (r.status !== 'CONFLICTS') await P.resetImporter(false); "
        "return r;"),
        [bridge, done = std::move(done)](const QJsonValue &result, const QString &error) {
            bridge->setFileForDialog({});
            bridge->setBusy(error.isEmpty()
                            && result.toObject().value(QStringLiteral("status")).toString() == QLatin1String("CONFLICTS"));
            done(result, error);
        });
}

void continueImport(const QList<int> &replace, Done done)
{
    QJsonArray ids;
    for (int id : replace)
        ids.append(id);
    Bridge *bridge = Bridge::instance();
    callAsync(kImportResults + QStringLiteral(
        "const r = results(await P.continueImport(%1)); await P.resetImporter(false); return r;")
                                   .arg(QString::fromUtf8(QJsonDocument(ids).toJson(QJsonDocument::Compact))),
              [bridge, done = std::move(done)](const QJsonValue &result, const QString &error) {
                  bridge->setBusy(false);
                  done(result, error);
              });
}

void exportTo(const QString &path, Done done)
{
    callAsync(QStringLiteral(
        "const list = await saved(); "
        "if (!list.length) return []; "
        "const details = await P.requestCredentialsDetails(list.map(e => e.id)); "
        "return details.map(c => ({name: site(c).name, url: site(c).url, username: c.username || '', "
        "  password: c.password || '', note: c.note || ''}));"),
        [path, done = std::move(done)](const QJsonValue &result, const QString &error) {
            if (!error.isEmpty()) {
                done({}, error);
                return;
            }
            // Brave and Chrome's format, header included.
            QString csv = QStringLiteral("name,url,username,password,note\n");
            const QJsonArray rows = result.toArray();
            for (const QJsonValue &row : rows) {
                const QJsonObject r = row.toObject();
                QStringList fields;
                for (const char *key : {"name", "url", "username", "password", "note"})
                    fields << csvField(r.value(QLatin1String(key)).toString());
                csv += fields.join(QLatin1Char(',')) + QLatin1Char('\n');
            }
            QSaveFile file(path);
            // Only its owner can read it: it holds every password in clear.
            if (!file.open(QIODevice::WriteOnly)) {
                done({}, QStringLiteral("write"));
                return;
            }
            file.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
            file.write(csv.toUtf8());
            if (!file.commit()) {
                done({}, QStringLiteral("write"));
                return;
            }
            done(QJsonObject{{QStringLiteral("count"), int(rows.size())}}, {});
        });
}

void shutdown()
{
    Bridge::instance()->close();
}

} // namespace Passwords
