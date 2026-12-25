#include "webview.h"
#include "adblock.h"
#include "renderer.h"
#include "browserwindow.h"
#include "downloads.h"
#include "engine.h"
#include "popupwindow.h"
#include "profile.h"
#include "qtcef.h"
#include "settings.h"
#include "translator.h"
#include "webprofile.h"

#include <QAction>
#include <QApplication>
#include <QClipboard>
#include <QDragEnterEvent>
#include <QMimeData>
#include <QColor>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QImage>
#include <QJsonArray>
#include <QKeySequence>
#include <QRegularExpression>
#include <QResizeEvent>
#include <QSettings>
#include <QTimer>

#include "include/cef_client.h"
#include "include/cef_command_ids.h"

#include <cmath>
#include <memory>

#ifdef Q_OS_WIN
#include <windows.h>
#endif
#ifdef Q_OS_LINUX
#include "x11window.h"
#pragma push_macro("signals") // a GIO struct has a member called "signals"
#undef signals
#include <gio/gio.h>
#pragma pop_macro("signals")
#endif

namespace {

// Background while there's nothing to paint (new tab, page loading).
const QColor kLoadingBackground = QColor::fromRgba(kPageBackground);
constexpr int kSetUpTimeoutMs = 1500;
constexpr int kBusyCheckTimeoutMs = 2000;
const QString kIsolatedWorld = QStringLiteral("cid");

enum MenuCommand {
    InspectCommand = MENU_ID_USER_FIRST,
    OpenLinkCommand,
    CopyLinkCommand,
    OpenImageCommand,
    CopyImageCommand,
};

// uBlock's scriptlets, for a new browser's renderers (see kScriptlets in renderer.h).
CefRefPtr<CefDictionaryValue> scriptletsInfo()
{
    const auto [version, pack] = AdBlock::instance()->scriptlets();
    CefRefPtr<CefDictionaryValue> info = CefDictionaryValue::Create();
    info->SetInt(kScriptletsVersion, version);
    if (pack && !pack->empty())
        info->SetBinary(kScriptlets, CefBinaryValue::Create(pack->data(), pack->size()));
    return info;
}

// A Chromium window inside host, at its size.
CefWindowInfo childWindow(QWidget *host, QSize size)
{
    size *= host->devicePixelRatioF();
    CefWindowInfo info;
    info.SetAsChild(CefWindowHandle(host->winId()), CefRect(0, 0, size.width(), size.height()));
    info.runtime_style = chromeStyleActive() ? CEF_RUNTIME_STYLE_CHROME : CEF_RUNTIME_STYLE_ALLOY;
    return info;
}

#ifdef Q_OS_WIN
HWND windowOf(const CefRefPtr<CefBrowser> &browser)
{
    return browser ? browser->GetHost()->GetWindowHandle() : nullptr;
}

// A Chromium window to the size of the widget it is in.
void fitWindow(HWND hwnd, QWidget *host)
{
    const QSize size = host->size() * host->devicePixelRatioF();
    if (hwnd)
        SetWindowPos(hwnd, nullptr, 0, 0, size.width(), size.height(), SWP_NOZORDER | SWP_NOACTIVATE);
}

// Once a Chrome-style browser has closed, Chromium sends WM_CLOSE to its top-level
// window: CID's, which would close with every tab. Before closing, its window moves to a
// hidden one of its own, which that WM_CLOSE destroys (or a timer, if it never comes).
void park(HWND hwnd)
{
    HWND parking = CreateWindowExW(WS_EX_TOOLWINDOW, L"STATIC", L"", WS_POPUP, 0, 0, 0, 0, nullptr, nullptr,
                                   GetModuleHandleW(nullptr), nullptr);
    if (!parking)
        return;
    ShowWindow(hwnd, SW_HIDE);
    SetParent(hwnd, parking);
    QTimer::singleShot(10000, qApp, [parking] {
        if (IsWindow(parking))
            DestroyWindow(parking);
    });
}

HWND parkingWindow()
{
    static QWidget *parking = [] {
        auto *w = new QWidget;
        w->setAttribute(Qt::WA_NativeWindow);
        w->setAttribute(Qt::WA_DontShowOnScreen);
        return w;
    }();
    return reinterpret_cast<HWND>(parking->winId());
}
#endif

#ifdef Q_OS_LINUX
unsigned long windowOf(const CefRefPtr<CefBrowser> &browser)
{
    return browser ? browser->GetHost()->GetWindowHandle() : 0;
}

// A hidden X11 window that keeps Chromium's while its tab changes native parent.
unsigned long parkingWindow()
{
    static QWidget *parking = [] {
        auto *w = new QWidget;
        w->setAttribute(Qt::WA_NativeWindow);
        w->setAttribute(Qt::WA_DontShowOnScreen);
        return w;
    }();
    return parking->winId();
}
#endif

// "// @match <glob>" lines of a "// ==UserScript==" header, as a JavaScript condition.
QString matchCondition(const QString &source)
{
    static const QRegularExpression matchLine(QStringLiteral("^//\\s*@match\\s+(\\S+)"),
                                              QRegularExpression::MultilineOption);
    QStringList tests;
    for (auto it = matchLine.globalMatch(source); it.hasNext();) {
        // escape() leaves '/' as "\/" already, as a JavaScript regular expression needs.
        QString re = QRegularExpression::escape(it.next().captured(1));
        re.replace(QStringLiteral("\\*"), QStringLiteral(".*"));
        tests << QStringLiteral("/^%1$/.test(location.href)").arg(re);
    }
    return tests.join(QStringLiteral(" || "));
}

QString wrapScript(const WebProfile::Script &script)
{
    QString body = script.source;
    if (script.documentReady)
        body = QStringLiteral("(() => { const run = () => {\n%1\n}; document.readyState === 'loading' ? "
                              "document.addEventListener('DOMContentLoaded', run, { once: true }) : run(); })();")
                   .arg(body);
    const QString condition = matchCondition(script.source);
    return condition.isEmpty() ? body : QStringLiteral("if (%1) {\n%2\n}").arg(condition, body);
}

QString uniqueDownloadName(const QString &dir, const QString &suggested)
{
    QString name = suggested.isEmpty() ? QStringLiteral("descarga") : suggested;
    name.replace(QRegularExpression(QStringLiteral("[\\\\/:*?\"<>|]")), QStringLiteral("_"));
    const QFileInfo info(name);
    const QString base = info.completeBaseName();
    const QString ext = info.suffix().isEmpty() ? QString() : QLatin1Char('.') + info.suffix();
    QString candidate = name;
    for (int n = 1; QFileInfo::exists(dir + QLatin1Char('/') + candidate); ++n)
        candidate = QStringLiteral("%1 (%2)%3").arg(base).arg(n).arg(ext);
    return candidate;
}

class ImageCallback : public CefDownloadImageCallback
{
public:
    explicit ImageCallback(std::function<void(CefRefPtr<CefImage>)> done)
        : m_done(std::move(done))
    {
    }
    void OnDownloadImageFinished(const CefString &, int, CefRefPtr<CefImage> image) override { m_done(image); }

private:
    std::function<void(CefRefPtr<CefImage>)> m_done;
    IMPLEMENT_REFCOUNTING(ImageCallback);
};

QHash<uint32_t, QPointer<Download>> &activeDownloads()
{
    static QHash<uint32_t, QPointer<Download>> map;
    return map;
}

} // namespace

NativeHost::NativeHost(QWidget *parent)
    : QWidget(parent)
{
    setAttribute(Qt::WA_NativeWindow);
    setAttribute(Qt::WA_DontCreateNativeAncestors);
    setAttribute(Qt::WA_PaintOnScreen);
    setAttribute(Qt::WA_NoSystemBackground);
}

// Receives everything CEF reports about one tab's browser, on Qt's thread.
class WebClient : public CefClient,
                  public CefLifeSpanHandler,
                  public CefDisplayHandler,
                  public CefLoadHandler,
                  public CefRequestHandler,
                  public CefKeyboardHandler,
                  public CefFocusHandler,
                  public CefContextMenuHandler,
                  public CefDownloadHandler,
                  public CefPermissionHandler,
                  public CefCommandHandler,
                  public CefDevToolsMessageObserver
{
public:
    explicit WebClient(WebView *view)
        : m_view(view)
    {
    }

    // The tab is going away: its browser closes without asking it.
    void detach() { m_view = nullptr; }

    CefRefPtr<CefLifeSpanHandler> GetLifeSpanHandler() override { return this; }
    CefRefPtr<CefDisplayHandler> GetDisplayHandler() override { return this; }
    CefRefPtr<CefLoadHandler> GetLoadHandler() override { return this; }
    CefRefPtr<CefRequestHandler> GetRequestHandler() override { return this; }
    CefRefPtr<CefKeyboardHandler> GetKeyboardHandler() override { return this; }
    CefRefPtr<CefFocusHandler> GetFocusHandler() override { return this; }
    CefRefPtr<CefContextMenuHandler> GetContextMenuHandler() override { return this; }
    CefRefPtr<CefDownloadHandler> GetDownloadHandler() override { return this; }
    CefRefPtr<CefPermissionHandler> GetPermissionHandler() override { return this; }
    CefRefPtr<CefCommandHandler> GetCommandHandler() override { return this; }

    // ---- Life span ----

    bool OnBeforePopup(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame>, int, const CefString &targetUrl,
                       const CefString &, cef_window_open_disposition_t disposition, bool,
                       const CefPopupFeatures &features, CefWindowInfo &windowInfo, CefRefPtr<CefClient> &client,
                       CefBrowserSettings &settings, CefRefPtr<CefDictionaryValue> &extraInfo, bool *) override
    {
        // A window the page gives a size (window.open with width/height: sign-in windows)
        // opens as a small window, as in other browsers. Other popups and "open in new
        // window" open as tabs: a single window is lighter. Either way the popup keeps
        // its link to the page that opened it (sign-in windows need it).
        if (!m_view || !m_view->m_window)
            return true;
        WebView *tab = nullptr;
        QSize size = m_view->size(); // a tab: the size of the one it comes from
        if (disposition == CEF_WOD_NEW_POPUP && (features.widthSet || features.heightSet)) {
            const QSize requested(features.widthSet ? features.width : 0, features.heightSet ? features.height : 0);
            auto *popup = new PopupWindow(m_view->m_window, m_view->m_profile, requested);
            tab = popup->view();
            size = tab->size();
        } else {
            tab = m_view->m_window->newPopupTab(disposition != CEF_WOD_NEW_BACKGROUND_TAB);
        }
        if (!tab)
            return true;
        windowInfo = childWindow(tab->m_host, size);
        settings.background_color = kPageBackground;
        client = tab->m_client;
        extraInfo = scriptletsInfo();
        tab->m_creating = true;
        tab->m_url = urlFromCef(targetUrl);
        return false;
    }

    void OnAfterCreated(CefRefPtr<CefBrowser> browser) override
    {
        Engine::browserCreated();
        if (m_view)
            m_view->browserCreated(browser);
        else
            destroy(browser); // its tab closed before it was ready
    }

    bool DoClose(CefRefPtr<CefBrowser>) override
    {
        // window.close() from the page: the tab decides. Never let CEF send WM_CLOSE to
        // the browser window (it would close every tab).
        if (m_view)
            m_view->requestWindowClose();
        return true;
    }

    void OnBeforeClose(CefRefPtr<CefBrowser> browser) override
    {
        Engine::browserClosed();
        if (m_view)
            m_view->browserClosed(browser);
    }

    static void destroy(CefRefPtr<CefBrowser> browser)
    {
#ifdef Q_OS_WIN
        HWND hwnd = windowOf(browser);
        if (hwnd && browser->GetHost()->GetRuntimeStyle() == CEF_RUNTIME_STYLE_CHROME) {
            park(hwnd);
            browser->GetHost()->CloseBrowser(true);
            return;
        }
        if (hwnd)
            DestroyWindow(hwnd);
#else
        // Closing is asynchronous, and the tab's native window (its parent) is usually
        // destroyed right after this, taking Chromium's window with it while the GPU
        // process still draws into it: it lost its context and restarted, and the new one
        // crashed on the missing window. Hidden in the parking window, it waits there
        // until Chromium destroys it.
        if (const unsigned long window = windowOf(browser)) {
            X11Window::setVisible(window, false);
            X11Window::reparent(window, parkingWindow());
        }
        browser->GetHost()->CloseBrowser(true);
#endif
    }

    // ---- Display ----

    void OnAddressChange(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame> frame, const CefString &url) override
    {
        if (m_view && frame->IsMain())
            m_view->onAddress(urlFromCef(url));
    }

    bool OnAutoResize(CefRefPtr<CefBrowser>, const CefSize &size) override
    {
        if (m_view)
            emit m_view->autoResized(QSize(size.width, size.height));
        return true;
    }

    void OnTitleChange(CefRefPtr<CefBrowser>, const CefString &title) override
    {
        if (m_view)
            m_view->onTitle(fromCef(title));
    }

    // youtube.js asks for a click on the ad's skip button: the player takes only clicks
    // from the user, and this one comes through the DevTools protocol as if it were.
    // Only on YouTube, and the message stays out of the console.
    bool OnConsoleMessage(CefRefPtr<CefBrowser>, cef_log_severity_t, const CefString &message,
                          const CefString &, int) override
    {
        static const QString prefix = QStringLiteral("cid-youtube-skip ");
        const QString text = fromCef(message);
        if (!m_view || !text.startsWith(prefix))
            return false;
        const QString host = m_view->url().host();
        if (host != QLatin1String("youtube.com") && !host.endsWith(QLatin1String(".youtube.com")))
            return false;
        const QStringList at = text.mid(prefix.size()).split(QLatin1Char(' '));
        bool okX = false, okY = false;
        const double x = at.value(0).toDouble(&okX), y = at.value(1).toDouble(&okY);
        if (okX && okY && x >= 0 && y >= 0)
            m_view->clickPage(x, y);
        return true;
    }

    void OnFaviconURLChange(CefRefPtr<CefBrowser>, const std::vector<CefString> &urls) override
    {
        if (m_view)
            m_view->onFavicon(urls.empty() ? QUrl() : urlFromCef(urls.front()));
    }

    void OnFullscreenModeChange(CefRefPtr<CefBrowser>, bool fullscreen) override
    {
        if (m_view)
            emit m_view->fullScreenRequested(fullscreen);
    }

    void OnStatusMessage(CefRefPtr<CefBrowser>, const CefString &value) override
    {
        if (m_view)
            emit m_view->linkHovered(fromCef(value));
    }

    void OnLoadingProgressChange(CefRefPtr<CefBrowser>, double progress) override
    {
        if (m_view)
            m_view->onProgress(progress);
    }

    void OnMediaAccessChange(CefRefPtr<CefBrowser>, bool video, bool audio) override
    {
        if (m_view)
            m_view->m_capturing = video || audio;
    }

    // ---- Load ----

    void OnLoadingStateChange(CefRefPtr<CefBrowser>, bool loading, bool canGoBack, bool canGoForward) override
    {
        Engine::trace(loading ? "loading" : "loaded");
        if (m_view)
            m_view->onLoadingState(loading, canGoBack, canGoForward);
    }

    void OnLoadError(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame> frame, ErrorCode code, const CefString &,
                     const CefString &url) override
    {
        Engine::trace(QStringLiteral("load error %1 %2").arg(int(code)).arg(fromCef(url)));
        if (m_view && frame->IsMain() && code != ERR_ABORTED)
            m_view->onLoadError();
    }

    // ---- Requests ----

    bool OnOpenURLFromTab(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame>, const CefString &url,
                          cef_window_open_disposition_t disposition, bool) override
    {
        // Middle click or Ctrl+click: a tab, in the background (loads when first shown).
        if (!m_view || !m_view->m_window)
            return false;
        if (disposition != CEF_WOD_NEW_BACKGROUND_TAB && disposition != CEF_WOD_NEW_FOREGROUND_TAB
            && disposition != CEF_WOD_NEW_WINDOW)
            return false;
        openTab(urlFromCef(url), disposition != CEF_WOD_NEW_BACKGROUND_TAB);
        return true;
    }

    void OnRenderProcessTerminated(CefRefPtr<CefBrowser>, TerminationStatus, int, const CefString &) override
    {
        if (m_view)
            m_view->onLoadingState(false, m_view->m_canGoBack, m_view->m_canGoForward);
    }

    // ---- Keyboard and focus ----

    bool OnPreKeyEvent(CefRefPtr<CefBrowser>, const CefKeyEvent &event, CefEventHandle, bool *) override
    {
        if (!m_view || event.type != KEYEVENT_RAWKEYDOWN)
            return false;
        return m_view->onKey(event.windows_key_code, int(event.modifiers));
    }

    void OnGotFocus(CefRefPtr<CefBrowser>) override
    {
        if (m_view)
            emit m_view->focused();
    }

    // ---- Context menu ----

    void OnBeforeContextMenu(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame>, CefRefPtr<CefContextMenuParams> params,
                             CefRefPtr<CefMenuModel> model) override
    {
        // Link and image items first, as in Chrome; Chromium's own items follow.
        size_t at = 0;
        if (!params->GetLinkUrl().empty()) {
            model->InsertItemAt(at++, OpenLinkCommand, toCef(WebView::tr("Abrir enlace en una pestaña nueva")));
            model->InsertItemAt(at++, CopyLinkCommand, toCef(WebView::tr("Copiar dirección del enlace")));
        }
        if (params->GetMediaType() == CM_MEDIATYPE_IMAGE && !params->GetSourceUrl().empty()) {
            model->InsertItemAt(at++, OpenImageCommand, toCef(WebView::tr("Abrir imagen en una pestaña nueva")));
            model->InsertItemAt(at++, CopyImageCommand, toCef(WebView::tr("Copiar dirección de la imagen")));
        }
        if (at > 0 && model->GetCount() > at)
            model->InsertSeparatorAt(at);
        if (model->GetCount() > 0)
            model->AddSeparator();
        model->AddItem(InspectCommand, toCef(WebView::tr("Inspeccionar")));
    }

    bool OnContextMenuCommand(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame>, CefRefPtr<CefContextMenuParams> params,
                              int command, EventFlags) override
    {
        WebView *view = m_view;
        if (!view)
            return false;
        switch (command) {
        case InspectCommand: {
            const QPoint at(params->GetXCoord(), params->GetYCoord());
            QTimer::singleShot(0, view, [view, at] { emit view->inspectRequested(at); });
            return true;
        }
        case OpenLinkCommand:
        case OpenImageCommand:
            openTab(urlFromCef(command == OpenLinkCommand ? params->GetLinkUrl() : params->GetSourceUrl()), false);
            return true;
        case CopyLinkCommand:
            QGuiApplication::clipboard()->setText(fromCef(params->GetLinkUrl()));
            return true;
        case CopyImageCommand:
            QGuiApplication::clipboard()->setText(fromCef(params->GetSourceUrl()));
            return true;
        case MENU_ID_VIEW_SOURCE:
            QTimer::singleShot(0, view, [view] { emit view->viewSourceRequested(); });
            return true;
        default:
            return false;
        }
    }

    // ---- Downloads ----

    bool OnBeforeDownload(CefRefPtr<CefBrowser>, CefRefPtr<CefDownloadItem> item, const CefString &suggestedName,
                          CefRefPtr<CefBeforeDownloadCallback> callback) override
    {
        // As in other browsers, the system's "Save as" dialog asks where each download goes,
        // opening in the folder used last time. The item can't be kept: what is needed of it
        // is copied, and the dialog opens once CEF is out of this call.
        QString url = fromCef(item->GetOriginalUrl());
        if (url.isEmpty())
            url = fromCef(item->GetURL());
        const QString suggested = fromCef(suggestedName);
        const int id = item->GetId();
        const qint64 total = item->GetTotalBytes();
        const QUrl itemUrl = urlFromCef(item->GetURL());
        CefRefPtr<WebClient> self(this);
        QTimer::singleShot(0, qApp, [self, callback, url, suggested, id, total, itemUrl] {
            self->saveDownload(callback, url, suggested, id, total, itemUrl);
        });
        return true;
    }

    void saveDownload(CefRefPtr<CefBeforeDownloadCallback> callback, const QString &url, const QString &suggested,
                      int id, qint64 total, const QUrl &itemUrl)
    {
        QSettings settings = appSettings();
        QString lastDir = settings.value(QStringLiteral("downloads/lastFolder")).toString();
        if (lastDir.isEmpty() || !QFileInfo(lastDir).isDir())
            lastDir = WebProfile::downloadPath();
        QDir().mkpath(lastDir);
        QWidget *parent = m_view ? m_view->window() : QApplication::activeWindow();
        const QString chosen = QFileDialog::getSaveFileName(
            parent, WebView::tr("Guardar como"), lastDir + QLatin1Char('/') + uniqueDownloadName(lastDir, suggested));
        // Cancelled: dropping the callback cancels the download, and it is not listed.
        Download *download = nullptr;
        if (!chosen.isEmpty()) {
            const QFileInfo file(chosen);
            settings.setValue(QStringLiteral("downloads/lastFolder"), file.absolutePath());
            download = Downloads::instance()->create(file.absolutePath(), file.fileName(), QUrl(url),
                                                     m_view ? m_view->profile() : nullptr);
            download->m_total = total;
            activeDownloads().insert(id, download);
            callback->Continue(toCef(QDir::toNativeSeparators(chosen)), false);
        }
        if (m_view) {
            // A tab opened just for this download (a link from another program, a
            // target=_blank link) never gets a page: as in Brave, it goes away. Its address
            // must go too, or restoring the session would download the file again.
            const QUrl shown = m_view->m_url;
            const bool emptyTab = !m_view->m_canGoBack
                                  && (shown.isEmpty() || shown == QUrl(QStringLiteral("about:blank"))
                                      || shown == QUrl(url) || shown == itemUrl);
            if (emptyTab)
                m_view->m_pending = QUrl();
            if (BrowserWindow *window = m_view->browserWindow(); window && (download || emptyTab))
                QTimer::singleShot(0, window, [window, view = QPointer<WebView>(m_view), emptyTab,
                                               d = QPointer<Download>(download)] {
                    window->downloadStarted(d, emptyTab ? view.data() : nullptr);
                });
        }
    }

    void OnDownloadUpdated(CefRefPtr<CefBrowser>, CefRefPtr<CefDownloadItem> item,
                           CefRefPtr<CefDownloadItemCallback> callback) override
    {
        QPointer<Download> download = activeDownloads().value(item->GetId());
        if (!download) {
            activeDownloads().remove(item->GetId());
            return;
        }
        download->update(item, callback);
        if (download && download->isFinished())
            activeDownloads().remove(item->GetId());
    }

    // ---- Permissions ----

    bool OnRequestMediaAccessPermission(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame>, const CefString &origin,
                                        uint32_t requested, CefRefPtr<CefMediaAccessCallback> callback) override
    {
        // Camera and microphone: left to Chrome's permission system, which asks through
        // OnShowPermissionPrompt and remembers the answer for the site. Answered here, the
        // stream was given but nothing was stored: navigator.permissions still said
        // "prompt", and sites such as WhatsApp Web asked again and again.
        if (!m_view
            || !(requested & (CEF_MEDIA_PERMISSION_DESKTOP_AUDIO_CAPTURE | CEF_MEDIA_PERMISSION_DESKTOP_VIDEO_CAPTURE)))
            return false;
        PermissionRequest request;
        request.origin = urlFromCef(origin);
        request.type = PermissionRequest::Screen;
        request.answer = [callback, requested](bool granted) {
            granted ? callback->Continue(requested) : callback->Cancel();
        };
        ask(request);
        return true;
    }

    bool OnShowPermissionPrompt(CefRefPtr<CefBrowser>, uint64_t, const CefString &origin, uint32_t permissions,
                                CefRefPtr<CefPermissionPromptCallback> callback) override
    {
        PermissionRequest request;
        request.origin = urlFromCef(origin);
        // A combination of types: camera and microphone come together.
        const bool mic = permissions & CEF_PERMISSION_TYPE_MIC_STREAM;
        const bool camera = permissions & CEF_PERMISSION_TYPE_CAMERA_STREAM;
        const uint32_t media = CEF_PERMISSION_TYPE_MIC_STREAM | CEF_PERMISSION_TYPE_CAMERA_STREAM
                               | CEF_PERMISSION_TYPE_CAMERA_PAN_TILT_ZOOM;
        if ((mic || camera) && !(permissions & ~media))
            request.type = mic && camera ? PermissionRequest::CameraAndMicrophone
                           : camera      ? PermissionRequest::Camera
                                         : PermissionRequest::Microphone;
        else if (permissions == CEF_PERMISSION_TYPE_GEOLOCATION)
            request.type = PermissionRequest::Geolocation;
        else if (permissions == CEF_PERMISSION_TYPE_CLIPBOARD)
            request.type = PermissionRequest::Clipboard;
        else if (permissions == CEF_PERMISSION_TYPE_POINTER_LOCK)
            request.type = PermissionRequest::PointerLock;
        if (!m_view || request.type == PermissionRequest::Other) {
            // Notifications, local fonts, etc.: denied without asking.
            callback->Continue(CEF_PERMISSION_RESULT_DENY);
            return true;
        }
        request.answer = [callback](bool granted) {
            callback->Continue(granted ? CEF_PERMISSION_RESULT_ACCEPT : CEF_PERMISSION_RESULT_DENY);
        };
        ask(request);
        return true;
    }

    // ---- Chrome commands (Chrome style) ----

    bool OnChromeCommand(CefRefPtr<CefBrowser>, int command, cef_window_open_disposition_t) override
    {
        // Chrome's keyboard shortcuts that CID doesn't take itself (WebView::onKey). Those
        // acting on the page go ahead; those for Chrome's own windows, tabs and pages
        // (new window, history…) are dropped: CID has its own.
        // (Chrome's numbering: 33xxx navigation, 36xxx editing, 37xxx find, 38xxx zoom,
        // 47000 and up context menu items.)
        const bool page = (command >= IDC_BACK && command <= IDC_RELOAD_CLEARING_CACHE && command != IDC_HOME
                           && command != IDC_OPEN_CURRENT_URL)
                          || command == IDC_PRINT || command == IDC_SAVE_PAGE
                          || (command >= IDC_CUT && command < IDC_FOCUS_TOOLBAR) // editing, find, zoom
                          || command >= IDC_CONTENT_CONTEXT_CUSTOM_FIRST;
        if (!page)
            Engine::trace(QStringLiteral("chrome command %1 dropped").arg(command));
        return !page;
    }

    // ---- Process messages ----

    // Element hiding: a page's question (cosmetic.js, through renderer.cpp), answered
    // with the rules that apply.
    bool OnProcessMessageReceived(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame> frame, CefProcessId,
                                  CefRefPtr<CefProcessMessage> message) override
    {
        if (message->GetName() == kLinkDrag) {
            if (m_view)
                emit m_view->linkDragged(fromCef(message->GetArgumentList()->GetString(0)));
            return true;
        }
        if (message->GetName() != kHideQuestion)
            return false;
        const QJsonObject q = QJsonDocument::fromJson(fromCef(message->GetArgumentList()->GetString(0)).toUtf8()).object();
        const QByteArray host = q.value(QStringLiteral("host")).toString().toLower().toUtf8();
        AdBlock *adblock = AdBlock::instance();
        QByteArray css;
        bool stop = !adblock->isEnabled(); // no more questions from this page
        if (stop) {
        } else if (q.value(QStringLiteral("page")).toBool()) {
            css = adblock->cosmeticForPage(host, &stop);
        } else {
            QList<QByteArray> tokens;
            for (const QJsonValue &t : q.value(QStringLiteral("tokens")).toArray())
                tokens << t.toString().toUtf8();
            css = adblock->cosmeticForTokens(host, tokens);
        }
        if (css.isEmpty() && !stop)
            return true;
        CefRefPtr<CefProcessMessage> answer = CefProcessMessage::Create(kHideAnswer);
        answer->GetArgumentList()->SetString(0, toCef(QString::fromUtf8(css)));
        answer->GetArgumentList()->SetBool(1, stop);
        answer->GetArgumentList()->SetString(2, toCef(QString::fromUtf8(host)));
        answer->GetArgumentList()->SetInt(3, message->GetArgumentList()->GetInt(1));
        frame->SendProcessMessage(PID_RENDERER, answer);
        return true;
    }

    // ---- DevTools protocol ----

    void OnDevToolsMethodResult(CefRefPtr<CefBrowser>, int id, bool success, const void *result,
                                size_t size) override
    {
        if (m_view)
            m_view->devtoolsResult(id, success, QByteArray(static_cast<const char *>(result), qsizetype(size)));
    }

private:
    // Outside CEF's callback: a dialog runs its own event loop. Denied if the tab has
    // closed meanwhile.
    void ask(const PermissionRequest &request)
    {
        QTimer::singleShot(0, qApp, [view = m_view, request] {
            if (view)
                emit view->permissionRequested(request);
            else
                request.answer(false);
        });
    }

    // A link opened as a tab of the window, outside CEF's callback.
    void openTab(const QUrl &url, bool focus)
    {
        if (BrowserWindow *window = m_view ? m_view->m_window : nullptr)
            QTimer::singleShot(0, window, [window, url, focus] { window->newTab(focus, url); });
    }

    QPointer<WebView> m_view;
    IMPLEMENT_REFCOUNTING(WebClient);
};

// ---- WebView ----

WebView::WebView(WebProfile *profile, BrowserWindow *window)
    : m_window(window)
    , m_profile(profile)
{
    setAutoFillBackground(true);
    QPalette pal = palette();
    pal.setColor(QPalette::Window, kLoadingBackground);
    setPalette(pal);
    setFocusPolicy(Qt::StrongFocus);
#ifdef Q_OS_LINUX
    // Drops from other apps reach CID's window, not Chromium's (see pageDrag).
    setAcceptDrops(true);
#endif
    m_host = new NativeHost(this);
    m_client = new WebClient(this);
    m_translator = new PageTranslator(this);
    m_idle.start();
    connect(profile, &WebProfile::scriptsChanged, this, [this] {
        if (m_ready)
            syncScripts();
    });
    connect(profile, &WebProfile::forceDarkChanged, this, [this] {
        if (m_ready)
            applyDark();
    });
    // New lists, or the blocker turned on or off: the page's renderer gets them now (the
    // page's next documents run them).
    connect(AdBlock::instance(), &AdBlock::scriptletsChanged, this, [this] {
        if (!m_browser)
            return;
        const auto [version, pack] = AdBlock::instance()->scriptlets();
        CefRefPtr<CefProcessMessage> message = CefProcessMessage::Create(kScriptlets);
        message->GetArgumentList()->SetInt(0, version);
        if (pack && !pack->empty())
            message->GetArgumentList()->SetBinary(1, CefBinaryValue::Create(pack->data(), pack->size()));
        else
            message->GetArgumentList()->SetNull(1);
        m_browser->GetMainFrame()->SendProcessMessage(PID_RENDERER, message);
    });
}

WebView::~WebView()
{
    delete m_devTools; // lives in the window's pane, not as a child of the tab
    m_client->detach();
    m_devtoolsRegistration = nullptr;
    if (m_browser)
        WebClient::destroy(m_browser);
}

void WebView::createBrowser()
{
    if (m_browser || m_creating || !Engine::isRunning())
        return;
    // uBlock's scriptlets go with the browser (scriptletsInfo): at start-up it waits for
    // the lists, as requests do. Else its renderers would have none for its first pages.
    const bool listsLoaded = AdBlock::instance()->whenRulesLoaded([view = QPointer<WebView>(this)] {
        QMetaObject::invokeMethod(qApp, [view] {
            if (view)
                view->createBrowser();
        }, Qt::QueuedConnection);
    });
    if (!listsLoaded)
        return;
    CefBrowserSettings settings;
    settings.background_color = kPageBackground;
    Engine::trace("CreateBrowser");
    m_creating = true;
    // On a blank page first: it starts the page's renderer, which must exist for CID's
    // scripts to be in place before the real page's first document (see setUp).
    m_warming = true;
    CefWindowInfo info = childWindow(m_host, size());
    if (m_alloy)
        info.runtime_style = CEF_RUNTIME_STYLE_ALLOY;
    CefBrowserHost::CreateBrowser(info, m_client, CefString("about:blank"), settings, scriptletsInfo(),
                                  m_profile->context());
}

void WebView::closeBrowser()
{
    if (!m_browser)
        return;
    CefRefPtr<CefBrowser> browser = m_browser;
    // Its OnBeforeClose must not reach this tab any more.
    m_client->detach();
    m_client = new WebClient(this);
    resetBrowserState();
    WebClient::destroy(browser);
}

void WebView::resetBrowserState()
{
    m_browser = nullptr;
    m_devtoolsRegistration = nullptr;
    m_ready = false;
    m_warming = false;
    m_pruneHistory = false;
    m_isolatedContext = 0;
    m_scriptIds.clear();
    // Calls the browser will never answer fail now, so nothing waits on them for good
    // (the translator's isolated world, for one).
    for (const auto &done : std::exchange(m_devtoolsCalls, {}))
        done(false, {});
}

void WebView::browserCreated(CefRefPtr<CefBrowser> browser)
{
    m_browser = browser;
    m_creating = false;
    Engine::trace("browser created");
    m_devtoolsRegistration = browser->GetHost()->AddDevToolsMessageObserver(m_client);
    if (m_autoMax.isValid())
        browser->GetHost()->SetAutoResizeEnabled(true, CefSize(m_autoMin.width(), m_autoMin.height()),
                                                 CefSize(m_autoMax.width(), m_autoMax.height()));
    fitBrowser();
    if (m_zoom != 1.0)
        setZoomFactor(m_zoom);
    if (hasFocus())
        browser->GetHost()->SetFocus(true);
    else if (QWidget *focus = QApplication::focusWidget(); focus && focus->window() == window())
        blurPage(); // a new tab: the address bar has the focus, not the page being created
    syncVisibility(); // a popup may land in a background tab
    setUp();
}

void WebView::browserClosed(CefRefPtr<CefBrowser> browser)
{
    if (!m_browser || !m_browser->IsSame(browser))
        return;
    resetBrowserState();
    // Closed without CID asking (it detaches first, see closeBrowser): by the page, with
    // window.close(). In Chrome style that comes here only, without DoClose: the tab or
    // the popup window goes too, instead of staying blank.
    requestWindowClose();
}

void WebView::requestWindowClose()
{
    if (std::exchange(m_closeRequested, true))
        return;
    QTimer::singleShot(0, this, [this] { emit windowCloseRequested(); });
}

void WebView::setUp()
{
    m_ready = false;
    devtools(QStringLiteral("Page.enable"));
    syncScripts();
    applyDark();
    setBackground(true);
    // Then the page may load. On the blank page it starts with, once that has loaded (see
    // onLoadingState): commands sent before a renderer exists only reach it when its
    // first document has started, too late for that one, hence the blank page.
    auto ready = std::make_shared<bool>(false);
    CefRefPtr<CefBrowser> browser = m_browser;
    m_setUpDone = [this, ready, browser] {
        if (std::exchange(*ready, true) || !m_browser || !m_browser->IsSame(browser))
            return;
        m_setUpDone = nullptr;
        m_ready = true;
        if (std::exchange(m_warming, false))
            m_pruneHistory = true; // the blank page must not stay in the history
        Engine::trace("ready, LoadURL");
        // m_pending stays until the page's address arrives (onAddress): the tab still
        // has an address to save in the session if CID closes before.
        if (m_pending.isValid() && !m_pending.isEmpty())
            m_browser->GetMainFrame()->LoadURL(toCef(m_pending));
        for (const auto &fn : std::exchange(m_whenReady, {}))
            fn();
    };
    QTimer::singleShot(kSetUpTimeoutMs, this, m_setUpDone);
    if (!m_warming)
        finishSetUp();
}

void WebView::finishSetUp()
{
    // Results come back in order: when this one does, the renderer has all of the above.
    // From a task of its own: not inside a CEF callback.
    devtools(QStringLiteral("Runtime.evaluate"), {{QStringLiteral("expression"), QStringLiteral("0")}},
             [this, done = m_setUpDone](bool, const QJsonObject &) {
                 if (done)
                     QTimer::singleShot(0, this, done);
             });
}

void WebView::syncScripts()
{
    for (const QString &id : std::as_const(m_scriptIds))
        devtools(QStringLiteral("Page.removeScriptToEvaluateOnNewDocument"), {{QStringLiteral("identifier"), id}});
    m_scriptIds.clear();
    for (const WebProfile::Script &script : m_profile->scripts() + m_ownScripts) {
        QJsonObject params{{QStringLiteral("source"), wrapScript(script)}};
        if (script.isolated)
            params.insert(QStringLiteral("worldName"), kIsolatedWorld);
        const QString name = script.name;
        devtools(QStringLiteral("Page.addScriptToEvaluateOnNewDocument"), params,
                 [this, name](bool ok, const QJsonObject &result) {
                     if (ok)
                         m_scriptIds.insert(name, result.value(QStringLiteral("identifier")).toString());
                 });
    }
}

void WebView::windowId(std::function<void(int)> done)
{
    if (!m_browser) {
        done(0);
        return;
    }
    devtools(QStringLiteral("Browser.getWindowForTarget"), {}, [done](bool ok, const QJsonObject &result) {
        done(ok ? result.value(QStringLiteral("windowId")).toInt() : 0);
    });
}

void WebView::applyDark()
{
    // Chromium's automatic dark mode for sites that have none, live (no reload).
    devtools(QStringLiteral("Emulation.setAutoDarkModeOverride"),
             m_profile->forceDark() ? QJsonObject{{QStringLiteral("enabled"), true}} : QJsonObject{});
}

void WebView::setBackground(bool loading)
{
    // Dark while loading; white when done: sites that set no background rely on it
    // (otherwise their black text would be on black).
    const QColor c = loading ? kLoadingBackground : QColor(Qt::white);
    devtools(QStringLiteral("Emulation.setDefaultBackgroundColorOverride"),
             {{QStringLiteral("color"), QJsonObject{{QStringLiteral("r"), c.red()},
                                                    {QStringLiteral("g"), c.green()},
                                                    {QStringLiteral("b"), c.blue()},
                                                    {QStringLiteral("a"), 1}}}});
}

void WebView::clickPage(double x, double y)
{
    for (const char *type : {"mouseMoved", "mousePressed", "mouseReleased"})
        devtools(QStringLiteral("Input.dispatchMouseEvent"),
                 {{QStringLiteral("type"), QLatin1String(type)}, {QStringLiteral("x"), x}, {QStringLiteral("y"), y},
                  {QStringLiteral("button"), QStringLiteral("left")}, {QStringLiteral("clickCount"), 1}});
}

namespace {
#ifdef Q_OS_LINUX
// Inside the Flatpak, files dragged from the desktop come through the document portal's
// file transfer: the key in this format gives paths the sandbox can read.
QStringList portalFiles(const QMimeData *mime)
{
    static const QString kFormat = QStringLiteral("application/vnd.portal.filetransfer");
    if (!mime->hasFormat(kFormat))
        return {};
    const QByteArray key = mime->data(kFormat).split('\0').constFirst().trimmed();
    if (key.isEmpty())
        return {};
    GDBusConnection *bus = g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, nullptr);
    if (!bus)
        return {};
    GVariantBuilder options;
    g_variant_builder_init(&options, G_VARIANT_TYPE_VARDICT);
    GVariant *reply = g_dbus_connection_call_sync(
        bus, "org.freedesktop.portal.Documents", "/org/freedesktop/portal/documents",
        "org.freedesktop.portal.FileTransfer", "RetrieveFiles",
        g_variant_new("(sa{sv})", key.constData(), &options), G_VARIANT_TYPE("(as)"),
        G_DBUS_CALL_FLAGS_NONE, 3000, nullptr, nullptr);
    g_object_unref(bus);
    QStringList files;
    if (reply) {
        GVariantIter *iter = nullptr;
        const char *path = nullptr;
        g_variant_get(reply, "(as)", &iter);
        while (g_variant_iter_next(iter, "&s", &path))
            files << QString::fromUtf8(path);
        g_variant_iter_free(iter);
        g_variant_unref(reply);
    }
    return files;
}
#endif

// What another app drags, as the DevTools protocol's Input.DragData.
QJsonObject dragData(const QMimeData *mime, Qt::DropActions actions)
{
    QJsonArray files, items;
    QStringList uris;
#ifdef Q_OS_LINUX
    for (const QString &path : portalFiles(mime))
        files.append(path);
#endif
    const bool fromPortal = !files.isEmpty(); // the URLs are then the host's paths, not ours
    for (const QUrl &url : mime->urls()) {
        if (!url.isLocalFile()) {
            uris << url.toString(QUrl::FullyEncoded);
        } else if (!fromPortal) {
            const QFileInfo info(url.toLocalFile());
            if (info.isFile() && info.isReadable() && !files.contains(info.absoluteFilePath()))
                files.append(info.absoluteFilePath());
        }
    }
    auto item = [&items](const QString &type, const QString &data) {
        items.append(QJsonObject{{QStringLiteral("mimeType"), type}, {QStringLiteral("data"), data}});
    };
    if (files.isEmpty()) { // files alone, as Chrome gives them to pages
        if (!uris.isEmpty())
            item(QStringLiteral("text/uri-list"), uris.join(QStringLiteral("\r\n")));
        if (mime->hasHtml())
            item(QStringLiteral("text/html"), mime->html());
        if (mime->hasText())
            item(QStringLiteral("text/plain"), mime->text());
        else if (!uris.isEmpty())
            item(QStringLiteral("text/plain"), uris.constFirst());
    }
    if (files.isEmpty() && items.isEmpty())
        return {};
    int mask = 0; // DragOperationsMask: copy 1, link 2, move 16
    if (actions & Qt::CopyAction)
        mask |= 1;
    if (actions & Qt::LinkAction)
        mask |= 2;
    if (actions & Qt::MoveAction)
        mask |= 16;
    QJsonObject data{{QStringLiteral("items"), items}, {QStringLiteral("dragOperationsMask"), mask ? mask : 1}};
    if (!files.isEmpty())
        data.insert(QStringLiteral("files"), files);
    return data;
}
} // namespace

// Linux: other apps drop onto CID's top-level window (the one with XdndAware), so Chromium's
// window inside it never sees the drag. CID hands it to the page through the DevTools
// protocol, as a real drag: the page gets dragenter/dragover/drop with the files.
void WebView::dragEnterEvent(QDragEnterEvent *event)
{
    m_dragData = m_browser ? dragData(event->mimeData(), event->possibleActions()) : QJsonObject();
    pageDrag(QStringLiteral("dragEnter"), event);
}

void WebView::dragMoveEvent(QDragMoveEvent *event)
{
    pageDrag(QStringLiteral("dragOver"), event);
}

void WebView::dragLeaveEvent(QDragLeaveEvent *)
{
    if (m_dragData.isEmpty())
        return;
    devtools(QStringLiteral("Input.dispatchDragEvent"),
             {{QStringLiteral("type"), QStringLiteral("dragCancel")}, {QStringLiteral("x"), 0},
              {QStringLiteral("y"), 0}, {QStringLiteral("data"), m_dragData}});
    m_dragData = {};
}

void WebView::dropEvent(QDropEvent *event)
{
    pageDrag(QStringLiteral("drop"), event);
    m_dragData = {};
}

void WebView::pageDrag(const QString &type, QDropEvent *event)
{
    if (m_dragData.isEmpty() || !m_browser) {
        event->ignore();
        return;
    }
    // Copy, as Chrome offers it to the system; the page decides what the drop does.
    event->setDropAction(event->possibleActions() & Qt::CopyAction ? Qt::CopyAction : event->proposedAction());
    event->accept();
    const QPointF at = event->position() / (m_zoom > 0 ? m_zoom : 1.0); // CSS pixels
    devtools(QStringLiteral("Input.dispatchDragEvent"),
             {{QStringLiteral("type"), type}, {QStringLiteral("x"), at.x()}, {QStringLiteral("y"), at.y()},
              {QStringLiteral("data"), m_dragData}});
}

void WebView::devtools(const QString &method, const QJsonObject &params,
                       std::function<void(bool, const QJsonObject &)> done)
{
    if (!m_browser) {
        if (done)
            done(false, {});
        return;
    }
    const int id = m_nextDevtoolsId++;
    if (done)
        m_devtoolsCalls.insert(id, std::move(done));
    if (!m_browser->GetHost()->ExecuteDevToolsMethod(id, toCef(method), toCefDict(params))) {
        if (auto fn = m_devtoolsCalls.take(id))
            fn(false, {});
    }
}

void WebView::devtoolsResult(int id, bool ok, const QByteArray &json)
{
    if (auto fn = m_devtoolsCalls.take(id))
        fn(ok, QJsonDocument::fromJson(json).object());
}


void WebView::runJavaScript(const QString &source, bool isolated, std::function<void(const QVariant &)> done)
{
    auto run = [this, source, isolated, done] {
        if (!isolated) {
            evaluate(source, 0, done);
            return;
        }
        auto withContext = [this, source, done](int context) {
            if (context <= 0) {
                if (done)
                    done(QVariant());
                return;
            }
            evaluate(source, context, done);
        };
        if (m_isolatedContext > 0) {
            withContext(m_isolatedContext);
            return;
        }
        m_waitingContext.append(withContext);
        if (m_creatingContext)
            return;
        m_creatingContext = true;
        auto finish = [this](int context) {
            m_creatingContext = false;
            m_isolatedContext = context;
            for (const auto &fn : std::exchange(m_waitingContext, {}))
                fn(context);
        };
        devtools(QStringLiteral("Page.getFrameTree"), {}, [this, finish](bool ok, const QJsonObject &tree) {
            const QString frame = tree.value(QStringLiteral("frameTree")).toObject()
                                      .value(QStringLiteral("frame")).toObject()
                                      .value(QStringLiteral("id")).toString();
            if (!ok || frame.isEmpty()) {
                finish(0);
                return;
            }
            devtools(QStringLiteral("Page.createIsolatedWorld"),
                     {{QStringLiteral("frameId"), frame}, {QStringLiteral("worldName"), kIsolatedWorld}},
                     [finish](bool ok, const QJsonObject &result) {
                         finish(ok ? result.value(QStringLiteral("executionContextId")).toInt() : 0);
                     });
        });
    };
    if (!m_browser && !m_creating && !isDeferred()) {
        if (done)
            done(QVariant());
        return;
    }
    if (m_ready)
        run();
    else
        m_whenReady.append(run);
}

void WebView::evaluate(const QString &source, int contextId, std::function<void(const QVariant &)> done)
{
    QJsonObject params{{QStringLiteral("expression"), source}, {QStringLiteral("returnByValue"), true}};
    if (contextId > 0)
        params.insert(QStringLiteral("contextId"), contextId);
    devtools(QStringLiteral("Runtime.evaluate"), params,
             [this, source, contextId, done](bool ok, const QJsonObject &result) {
                 if (!ok && contextId > 0 && contextId == m_isolatedContext) {
                     // The page's world is gone (navigation): a new one, once.
                     m_isolatedContext = 0;
                     runJavaScript(source, true, done);
                     return;
                 }
                 if (!done)
                     return;
                 if (!ok || result.contains(QStringLiteral("exceptionDetails")))
                     done(QVariant());
                 else
                     done(result.value(QStringLiteral("result")).toObject().value(QStringLiteral("value")).toVariant());
             });
}

void WebView::load(const QUrl &url)
{
    if (m_browser && m_ready) {
        m_browser->GetMainFrame()->LoadURL(toCef(url));
        return;
    }
    m_pending = url;
    if (m_lifecycle == Lifecycle::Discarded)
        m_lifecycle = Lifecycle::Active;
    if (isVisible())
        createBrowser();
}

void WebView::reload()
{
    if (m_browser)
        m_browser->Reload();
}

void WebView::reloadBypassingCache()
{
    if (m_browser)
        m_browser->ReloadIgnoreCache();
}

void WebView::stop()
{
    if (m_browser)
        m_browser->StopLoad();
}

void WebView::back()
{
    if (m_browser)
        m_browser->GoBack();
}

void WebView::forward()
{
    if (m_browser)
        m_browser->GoForward();
}

void WebView::setZoomFactor(qreal factor)
{
    m_zoom = factor;
    if (m_browser) // Chromium's zoom level: factor = 1.2 ^ level
        m_browser->GetHost()->SetZoomLevel(std::log(factor) / std::log(1.2));
}

void WebView::findText(const QString &text)
{
    if (!m_browser)
        return;
    if (text.isEmpty())
        m_browser->GetHost()->StopFinding(true);
    else
        m_browser->GetHost()->Find(toCef(text), true, false, text == m_lastFind);
    m_lastFind = text;
}

void WebView::exitFullScreen()
{
    if (m_browser)
        m_browser->GetHost()->ExitFullscreen(true);
}

void WebView::setLifecycle(Lifecycle state)
{
    if (state == m_lifecycle)
        return;
    const Lifecycle previous = m_lifecycle;
    m_lifecycle = state;
    Engine::trace(QStringLiteral("lifecycle %1 %2").arg(int(state)).arg(m_url.toString()));
    switch (state) {
    case Lifecycle::Discarded:
        // The memory goes back to the system; the page reloads when shown.
        if (m_browser) {
            m_pending = m_url;
            closeBrowser();
        }
        break;
    case Lifecycle::Frozen:
        // Its renderer gives back what it can spare first (garbage, caches), as it would
        // if the system ran short of memory: a frozen page needs none of it.
        devtools(QStringLiteral("Memory.simulatePressureNotification"), {{QStringLiteral("level"), QStringLiteral("critical")}});
        devtools(QStringLiteral("Page.setWebLifecycleState"), {{QStringLiteral("state"), QStringLiteral("frozen")}});
        break;
    case Lifecycle::Active:
        if (previous == Lifecycle::Discarded) {
            if (isVisible())
                createBrowser();
        } else {
            devtools(QStringLiteral("Page.setWebLifecycleState"), {{QStringLiteral("state"), QStringLiteral("active")}});
        }
        break;
    }
}

void WebView::checkBusy(std::function<void(bool)> done)
{
    if (m_devToolsOpen || m_capturing) {
        done(true);
        return;
    }
    // A frozen page runs no script (it could not answer) and plays nothing.
    if (!m_browser || !m_ready || m_lifecycle != Lifecycle::Active) {
        done(false);
        return;
    }
    auto answered = std::make_shared<bool>(false);
    auto finish = [answered, done](bool busy) {
        if (!std::exchange(*answered, true))
            done(busy);
    };
    // Playing (see the cid-media-watch script), or with a player from another site inside
    // (its frame can't be asked): left alone.
    runJavaScript(QStringLiteral(
                      "(() => { try {"
                      "  if (window.__cidPlaying && window.__cidPlaying()) return true;"
                      "  const players = /(^|\\.)(youtube(-nocookie)?\\.com|vimeo\\.com|soundcloud\\.com|spotify\\.com"
                      "|dailymotion\\.com|twitch\\.tv|deezer\\.com|music\\.apple\\.com)$/;"
                      "  return [...document.querySelectorAll('iframe[src]')].some(f =>"
                      "    players.test(new URL(f.src, location.href).hostname) && f.offsetWidth > 0);"
                      "} catch (e) { return false; } })()"),
                  false, [finish](const QVariant &v) { finish(v.toBool()); });
    QTimer::singleShot(kBusyCheckTimeoutMs, this, [finish] { finish(true); }); // no answer: leave it alone
}

DevToolsView *WebView::devTools(bool create)
{
    if (!m_devTools && create)
        m_devTools = new DevToolsView(this);
    return m_devTools;
}

// ---- Events from CEF ----

void WebView::onLoadingState(bool loading, bool canGoBack, bool canGoForward)
{
    if (m_warming) {
        if (!loading && m_setUpDone) // the blank page is in: its renderer is there
            finishSetUp();
        return;
    }
    if (m_pruneHistory) // the blank page is still there to go back to: not for the user
        canGoBack = false;
    m_canGoBack = canGoBack;
    m_canGoForward = canGoForward;
    if (loading == m_loading) {
        emit loadStateChanged(); // back/forward may have changed
        return;
    }
    m_loading = loading;
    m_progress = loading ? 0 : 100;
    if (loading) {
        m_failed = false;
        m_isolatedContext = 0;
        setBackground(true);
        emit loadStarted();
    } else {
        setBackground(false);
        emit loadFinished(!m_failed);
    }
    emit loadStateChanged();
}

void WebView::onLoadError()
{
    if (!m_warming)
        m_failed = true;
}

void WebView::onProgress(double progress)
{
    if (m_warming)
        return;
    const int p = int(progress * 100);
    if (m_loading && p > m_progress) {
        m_progress = p;
        emit loadStateChanged();
    }
}

void WebView::onAddress(const QUrl &url)
{
    if (m_warming || (m_pruneHistory && url == QUrl(QStringLiteral("about:blank"))))
        return;
    m_pending = QUrl(); // loaded (see m_setUpDone)
    if (std::exchange(m_pruneHistory, false)) {
        // The real page is in: the blank one before it goes.
        devtools(QStringLiteral("Page.resetNavigationHistory"), {}, [this](bool, const QJsonObject &) {
            if (!m_browser)
                return;
            m_canGoBack = m_browser->CanGoBack();
            m_canGoForward = m_browser->CanGoForward();
            emit loadStateChanged();
        });
    }
    if (url == m_url)
        return;
    const bool otherSite = url.host() != m_url.host();
    m_url = url;
    if (otherSite) { // the cached icon of the new site until its own arrives
        const QIcon cached = m_profile->iconForPage(url);
        if (!cached.isNull() || url.scheme() == QLatin1String("cid")) {
            m_icon = cached;
            emit iconChanged(m_icon);
        }
    }
    emit urlChanged(url);
}

void WebView::onTitle(const QString &title)
{
    if (m_warming || (m_pruneHistory && title == QLatin1String("about:blank")))
        return;
    if (title == m_title)
        return;
    m_title = title;
    emit titleChanged(title);
}

void WebView::onFavicon(const QUrl &iconUrl)
{
    if (!m_browser || iconUrl.isEmpty() || m_warming)
        return;
    const int size = int(16 * devicePixelRatioF());
    QPointer<WebView> self(this);
    const QUrl page = m_url;
    const float scale = float(devicePixelRatioF());
    m_browser->GetHost()->DownloadImage(toCef(iconUrl), true, uint32_t(size), false,
                                        new ImageCallback([self, page, scale](CefRefPtr<CefImage> image) {
        if (!self || !image || image->IsEmpty())
            return;
        int w = 0, h = 0;
        CefRefPtr<CefBinaryValue> png = image->GetAsPNG(scale, true, w, h);
        if (!png)
            return;
        QByteArray data(int(png->GetSize()), Qt::Uninitialized);
        png->GetData(data.data(), data.size(), 0);
        QImage img;
        if (!img.loadFromData(data, "PNG"))
            return;
        img.setDevicePixelRatio(scale);
        self->m_icon = QIcon(QPixmap::fromImage(img));
        if (page.scheme() == QLatin1String("http") || page.scheme() == QLatin1String("https"))
            self->m_profile->storeIcon(page, img);
        emit self->iconChanged(self->m_icon);
    }));
}

bool WebView::onKey(int vk, int modifiers)
{
    // CID's shortcuts work with the keyboard focus in the page (Chromium gets the keys
    // first): Windows virtual-key codes to Qt keys.
    QList<int> keys;
    if (vk >= 0x41 && vk <= 0x5A)
        keys << Qt::Key_A + (vk - 0x41);
    else if (vk >= 0x30 && vk <= 0x39)
        keys << Qt::Key_0 + (vk - 0x30);
    else if (vk >= 0x60 && vk <= 0x69)
        keys << Qt::Key_0 + (vk - 0x60);
    else if (vk >= 0x70 && vk <= 0x87)
        keys << Qt::Key_F1 + (vk - 0x70);
    else if (vk == 0xBB || vk == 0x6B)
        keys << Qt::Key_Plus << Qt::Key_Equal;
    else if (vk == 0xBD || vk == 0x6D)
        keys << Qt::Key_Minus;
    else {
        switch (vk) {
        case 0x09: keys << Qt::Key_Tab; break;
        case 0x1B: keys << Qt::Key_Escape; break;
        case 0x21: keys << Qt::Key_PageUp; break;
        case 0x22: keys << Qt::Key_PageDown; break;
        case 0x24: keys << Qt::Key_Home; break;
        case 0x25: keys << Qt::Key_Left; break;
        case 0x27: keys << Qt::Key_Right; break;
        default: return false;
        }
    }
    int mods = 0;
    if (modifiers & EVENTFLAG_CONTROL_DOWN)
        mods |= Qt::CTRL;
    if (modifiers & EVENTFLAG_SHIFT_DOWN)
        mods |= Qt::SHIFT;
    if (modifiers & EVENTFLAG_ALT_DOWN)
        mods |= Qt::ALT;
    if (!m_window)
        return false;
    for (int key : keys) {
        const QKeySequence sequence(mods | key);
        for (QAction *action : m_window->findChildren<QAction *>()) {
            if (action->isEnabled() && action->shortcuts().contains(sequence)) {
                QTimer::singleShot(0, action, &QAction::trigger);
                return true;
            }
        }
    }
    return false;
}

// ---- Widget ----

void WebView::showEvent(QShowEvent *event)
{
    QWidget::showEvent(event);
    if (m_lifecycle == Lifecycle::Frozen)
        setLifecycle(Lifecycle::Active);
    syncVisibility();
    if (!m_browser && m_pending.isValid()) {
        m_lifecycle = Lifecycle::Active;
        createBrowser();
    }
}

void WebView::hideEvent(QHideEvent *event)
{
    QWidget::hideEvent(event);
    syncVisibility();
}

void WebView::syncVisibility()
{
    // Chromium can't see that the tab hides when Qt hides its native parent: its own
    // window must hide too. Then the page stops drawing, and knows it is hidden
    // (visibilityState), until shown. Freezing a page also tells Chromium it is hidden,
    // and waking it doesn't undo that: showing the window again does.
#ifdef Q_OS_WIN
    HWND hwnd = windowOf(m_browser);
    if (!hwnd)
        return;
    // CEF's window and, inside it, Chromium's: the one whose visibility Chromium follows.
    // Outer one shown first, hidden last: Chromium checks that its window is really
    // visible (its parents too) when told it has been shown.
    const bool visible = isVisible();
    if (visible)
        ShowWindow(hwnd, SW_SHOWNA);
    for (HWND child = GetWindow(hwnd, GW_CHILD); child; child = GetWindow(child, GW_HWNDNEXT))
        ShowWindow(child, visible ? SW_SHOWNA : SW_HIDE);
    if (!visible)
        ShowWindow(hwnd, SW_HIDE);
#elif defined(Q_OS_LINUX)
    X11Window::setVisible(windowOf(m_browser), isVisible());
#endif
}

void WebView::resizeEvent(QResizeEvent *event)
{
    QWidget::resizeEvent(event);
    m_host->setGeometry(rect());
    fitBrowser();
}

void WebView::fitBrowser()
{
    if (!m_browser)
        return;
#ifdef Q_OS_WIN
    fitWindow(windowOf(m_browser), this);
#elif defined(Q_OS_LINUX)
    X11Window::fit(windowOf(m_browser), size() * devicePixelRatioF());
#endif
    m_browser->GetHost()->WasResized();
}

void WebView::blurPage()
{
    if (!m_browser)
        return;
    m_browser->GetHost()->SetFocus(false);
#ifdef Q_OS_LINUX
    // Chromium's X window keeps the X server's keyboard focus: what is typed would still go
    // to the page (to the start page's search box, for one) while the address bar shows the
    // cursor.
    if (X11Window::available() && window()->isActiveWindow()) // never from another program
        X11Window::focus(window()->winId());
#endif
}

void WebView::focusInEvent(QFocusEvent *event)
{
    QWidget::focusInEvent(event);
    if (m_browser)
        m_browser->GetHost()->SetFocus(true);
}

bool WebView::event(QEvent *event)
{
    // Moving the tab to another window may recreate its native window, which would take
    // Chromium's window with it: it waits in a parking window meanwhile.
    if (event->type() == QEvent::ParentAboutToChange)
        parkBrowser();
    const bool result = QWidget::event(event);
    if (event->type() == QEvent::ParentChange)
        unparkBrowser();
    return result;
}

void WebView::parkForClose()
{
#ifdef Q_OS_LINUX
    if (const unsigned long window = windowOf(m_browser))
        X11Window::setVisible(window, false);
#endif
    parkBrowser();
}

void WebView::parkBrowser()
{
#ifdef Q_OS_WIN
    if (HWND hwnd = windowOf(m_browser))
        SetParent(hwnd, parkingWindow());
#elif defined(Q_OS_LINUX)
    X11Window::reparent(windowOf(m_browser), parkingWindow());
#endif
}

void WebView::unparkBrowser()
{
#ifdef Q_OS_WIN
    if (HWND hwnd = windowOf(m_browser))
        SetParent(hwnd, reinterpret_cast<HWND>(m_host->winId()));
#elif defined(Q_OS_LINUX)
    X11Window::reparent(windowOf(m_browser), m_host->winId());
#endif
    fitBrowser();
}

// ---- DevTools ----

namespace {

class DevToolsClient : public CefClient, public CefLifeSpanHandler, public CefKeyboardHandler
{
public:
    explicit DevToolsClient(WebView *page)
        : m_page(page)
    {
    }
    CefRefPtr<CefLifeSpanHandler> GetLifeSpanHandler() override { return this; }
    CefRefPtr<CefKeyboardHandler> GetKeyboardHandler() override { return this; }
    void OnAfterCreated(CefRefPtr<CefBrowser>) override { Engine::browserCreated(); }
    bool DoClose(CefRefPtr<CefBrowser>) override { return true; } // never WM_CLOSE to the window
    void OnBeforeClose(CefRefPtr<CefBrowser>) override { Engine::browserClosed(); }
    bool OnPreKeyEvent(CefRefPtr<CefBrowser>, const CefKeyEvent &event, CefEventHandle, bool *) override;

private:
    QPointer<WebView> m_page;
    IMPLEMENT_REFCOUNTING(DevToolsClient);
};

} // namespace

DevToolsView::DevToolsView(WebView *page)
    : m_page(page)
{
    setFocusPolicy(Qt::StrongFocus);
}

DevToolsView::~DevToolsView()
{
    // Its window, and Chromium's inside, go with it; a Chrome-style one is closed away
    // from CID's window first (see park).
#ifdef Q_OS_WIN
    if (!m_opened || !chromeStyleActive())
        return;
    if (HWND hwnd = GetWindow(reinterpret_cast<HWND>(winId()), GW_CHILD))
        park(hwnd);
    if (m_page && m_page->browser())
        m_page->browser()->GetHost()->CloseDevTools();
#endif
}

void DevToolsView::inspect(const QPoint &at)
{
    if (!m_page || !m_page->browser())
        return;
    CefBrowserSettings settings;
    settings.background_color = 0xFF202124; // DevTools' own: no white flash when opening
    const qreal dpr = m_page->devicePixelRatioF();
    m_page->browser()->GetHost()->ShowDevTools(childWindow(this, size()), new DevToolsClient(m_page), settings,
                                               CefPoint(int(at.x() * dpr), int(at.y() * dpr)));
    m_opened = true;
}

void DevToolsView::showEvent(QShowEvent *event)
{
    QWidget::showEvent(event);
    if (!m_opened)
        inspect();
}

void DevToolsView::resizeEvent(QResizeEvent *event)
{
    QWidget::resizeEvent(event);
#ifdef Q_OS_WIN
    fitWindow(GetWindow(reinterpret_cast<HWND>(winId()), GW_CHILD), this);
#elif defined(Q_OS_LINUX)
    X11Window::fit(X11Window::firstChild(winId()), size() * devicePixelRatioF());
#endif
}

bool DevToolsClient::OnPreKeyEvent(CefRefPtr<CefBrowser>, const CefKeyEvent &event, CefEventHandle, bool *)
{
    // F12 and the other shortcuts also with the focus in the developer tools.
    return m_page && event.type == KEYEVENT_RAWKEYDOWN && m_page->onKey(event.windows_key_code, int(event.modifiers));
}
