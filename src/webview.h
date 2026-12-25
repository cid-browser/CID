#pragma once

#include <QElapsedTimer>
#include <QHash>
#include <QIcon>
#include <QJsonObject>
#include <QPointer>
#include <QUrl>
#include <QVariant>
#include <QWidget>

#include "webprofile.h"

#include "include/cef_browser.h"
#include "include/cef_registration.h"

#include <functional>

class BrowserWindow;
class PageTranslator;
class WebClient;

// What a site asks for (camera, microphone, screen, location…), answered with answer().
struct PermissionRequest {
    enum Type { Camera, Microphone, CameraAndMicrophone, Screen, Geolocation, Clipboard, PointerLock, Other };
    Type type = Other;
    QUrl origin;
    std::function<void(bool granted)> answer;
};

// Native window that hosts a Chromium window: Qt never paints over it.
class NativeHost : public QWidget
{
public:
    explicit NativeHost(QWidget *parent = nullptr);
    QPaintEngine *paintEngine() const override { return nullptr; }
};

// Developer tools of a tab, docked in the window's side pane.
class DevToolsView : public NativeHost
{
    Q_OBJECT
public:
    explicit DevToolsView(class WebView *page);
    ~DevToolsView() override;
    // Opens them (or, if open, inspects): the element at that point of the page, if any.
    void inspect(const QPoint &at = {});

protected:
    void showEvent(QShowEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;

private:
    QPointer<class WebView> m_page;
    bool m_opened = false;
};

// A tab's page: a Chromium browser (CEF) shown as a native child of this widget.
//
// The browser is created the first time the tab is shown, so a background tab costs
// neither memory nor CPU until then. Scripts, the translator's JavaScript, freezing and
// dark mode go through the page's DevTools protocol; element hiding runs in the
// renderer (renderer.cpp).
class WebView : public QWidget
{
    Q_OBJECT
public:
    enum class Lifecycle { Active, Frozen, Discarded };

    WebView(WebProfile *profile, BrowserWindow *window);
    ~WebView() override;

    WebProfile *profile() const { return m_profile; }
    void setWindow(BrowserWindow *window) { m_window = window; } // when moved to another window
    BrowserWindow *browserWindow() const { return m_window; }

    void load(const QUrl &url);
    // Its window is closing: the page's native window goes to the parking window (hidden),
    // out of the closing window's, until the tab is destroyed.
    void parkForClose();
    QUrl url() const { return m_url; }
    QString title() const { return m_title; }
    QIcon icon() const { return m_icon; }
    void reload();
    void reloadBypassingCache();
    void stop();
    void back();
    void forward();
    bool canGoBack() const { return m_canGoBack; }
    bool canGoForward() const { return m_canGoForward; }
    qreal zoomFactor() const { return m_zoom; }
    void setZoomFactor(qreal factor);
    void findText(const QString &text);
    void exitFullScreen();
    // The keyboard goes back to CID's window (its address bar, say): the page loses the focus.
    void blurPage();

    // Runs JavaScript in the page (isolated: in CID's own world, which the page can't see).
    // done gets the result (a JSON value), or an invalid QVariant on error.
    void runJavaScript(const QString &source, bool isolated, std::function<void(const QVariant &)> done = {});

    // Load state of the main page (not of a site's in-page navigations).
    bool isLoading() const { return m_loading; }
    int progress() const { return m_progress; } // 0-100
    bool loadFailed() const { return m_failed; } // the last load ended in error

    // Background tabs: frozen (no CPU) or discarded (no memory; reloads when shown).
    Lifecycle lifecycle() const { return m_lifecycle; }
    void setLifecycle(Lifecycle state);
    // Must it stay active (playing sound or video, using the camera, devtools open)?
    void checkBusy(std::function<void(bool busy)> done);

    // Time since the tab left the foreground (for suspending it).
    qint64 idleMs() const { return m_idle.elapsed(); }
    void touch() { m_idle.restart(); }

    PageTranslator *translator() const { return m_translator; }

    // The page's URL, or the one it will load when shown (a tab loads the first time it is).
    QUrl targetUrl() const { return m_url.isValid() && !m_url.isEmpty() ? m_url : m_pending; }
    bool isDeferred() const { return !m_browser && m_pending.isValid(); }

    // Developer tools for this tab (created the first time they're opened).
    DevToolsView *devTools(bool create);
    bool devToolsOpen() const { return m_devToolsOpen; }
    void setDevToolsOpen(bool open) { m_devToolsOpen = open; }

    CefRefPtr<CefBrowser> browser() const { return m_browser; }

    // A script for this page only, on top of the profile's (before load()).
    void addScript(const WebProfile::Script &script) { m_ownScripts << script; }
    // Chromium's Alloy style for this page whatever the setting (before it is shown).
    void setAlloyStyle() { m_alloy = true; }
    // The page takes the size its content asks for, within these limits, as Chrome's
    // extension popups do: autoResized() gives it. Before the page loads.
    void setAutoResize(const QSize &min, const QSize &max) { m_autoMin = min; m_autoMax = max; }
    // The id extensions know its window by (chrome.windows); 0 if there's no page yet.
    void windowId(std::function<void(int id)> done);

    // A key pressed in the page or its developer tools (Windows virtual-key code and
    // CEF modifiers): runs the window's action with that shortcut, if any.
    bool onKey(int windowsKeyCode, int modifiers);

signals:
    void titleChanged(const QString &title);
    void iconChanged(const QIcon &icon);
    void urlChanged(const QUrl &url);
    // isLoading() or progress() changed.
    void loadStateChanged();
    void loadStarted();
    void loadFinished(bool ok);
    void linkHovered(const QString &url);
    void windowCloseRequested(); // window.close() from the page
    void autoResized(const QSize &size); // see setAutoResize()
    void fullScreenRequested(bool on);
    void permissionRequested(const PermissionRequest &request);
    // Right click → Inspect, at that point of the page.
    void inspectRequested(const QPoint &at);
    void viewSourceRequested();
    // The page took the keyboard focus (a click in it).
    void focused();
    // Linux: a link dragged out of the page (JSON from renderer.cpp's kLinkDragJs).
    void linkDragged(const QString &json);

protected:
    void showEvent(QShowEvent *event) override;
    void hideEvent(QHideEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;
    void focusInEvent(QFocusEvent *event) override;
    bool event(QEvent *event) override;
    // Linux: files, links or text dropped on the page from another app (see pageDrag).
    void dragEnterEvent(QDragEnterEvent *event) override;
    void dragMoveEvent(QDragMoveEvent *event) override;
    void dragLeaveEvent(QDragLeaveEvent *event) override;
    void dropEvent(QDropEvent *event) override;

private:
    friend class WebClient;

    void pageDrag(const QString &type, QDropEvent *event);

    void createBrowser();
    void closeBrowser();
    void resetBrowserState(); // the browser is gone: what was tied to it goes too
    void syncVisibility(); // Chromium's window shown or hidden with the tab
    void fitBrowser();
    void parkBrowser();   // before the native parent changes: out of harm's way
    void unparkBrowser(); // after: into the new parent
    void browserCreated(CefRefPtr<CefBrowser> browser);
    void browserClosed(CefRefPtr<CefBrowser> browser);
    void requestWindowClose(); // the page closes itself: windowCloseRequested, once
    void setUp(); // scripts, dark mode… then the pending load
    void finishSetUp();
    void syncScripts();
    void applyDark();
    void setBackground(bool loading);
    // A left click at that point of the page (CSS pixels), as the user's.
    void clickPage(double x, double y);
    // DevTools protocol method; done gets the result.
    void devtools(const QString &method, const QJsonObject &params = {},
                  std::function<void(bool ok, const QJsonObject &result)> done = {});
    void devtoolsResult(int id, bool ok, const QByteArray &json);

    void evaluate(const QString &source, int contextId, std::function<void(const QVariant &)> done);

    // Events from CEF (WebClient).
    void onLoadingState(bool loading, bool canGoBack, bool canGoForward);
    void onLoadError();
    void onProgress(double progress);
    void onAddress(const QUrl &url);
    void onTitle(const QString &title);
    void onFavicon(const QUrl &icon);

    BrowserWindow *m_window;
    WebProfile *m_profile;
    PageTranslator *m_translator;
    CefRefPtr<WebClient> m_client;
    CefRefPtr<CefBrowser> m_browser;
    CefRefPtr<CefRegistration> m_devtoolsRegistration;
    QWidget *m_host; // native window the browser is a child of
    bool m_creating = false;
    bool m_alloy = false;
    QSize m_autoMin, m_autoMax; // auto-resize, when set
    bool m_closeRequested = false;
    bool m_ready = false; // set up: loads may go through
    bool m_warming = false; // on the blank page it starts with: its events aren't shown
    bool m_pruneHistory = false; // the blank page is still in the history
    QUrl m_pending;
    QList<std::function<void()>> m_whenReady;
    std::function<void()> m_setUpDone; // while setting up: makes it ready

    QUrl m_url;
    QString m_title;
    QIcon m_icon;
    bool m_canGoBack = false;
    bool m_canGoForward = false;
    qreal m_zoom = 1.0;
    QString m_lastFind;

    QElapsedTimer m_idle;
    bool m_loading = false;
    int m_progress = 0;
    bool m_failed = false;
    Lifecycle m_lifecycle = Lifecycle::Active;
    bool m_capturing = false; // camera, microphone or screen in use

    int m_nextDevtoolsId = 1;
    QHash<int, std::function<void(bool, const QJsonObject &)>> m_devtoolsCalls;
    QList<WebProfile::Script> m_ownScripts;
    QHash<QString, QString> m_scriptIds; // script name → DevTools identifier
    int m_isolatedContext = 0;
    QList<std::function<void(int)>> m_waitingContext;
    bool m_creatingContext = false;

    QJsonObject m_dragData; // what is being dragged over the page from another app
    QPointer<DevToolsView> m_devTools;
    bool m_devToolsOpen = false;
};
