#pragma once

#include <QIcon>
#include <QJsonObject>
#include <QMainWindow>
#include <QPointer>
#include <QSet>
#include <QUrl>

#include "webview.h"

#include <functional>

class QAction;
class QLabel;
class QLineEdit;
class QStackedWidget;
class QTimer;
class QToolBar;
class QToolButton;
class WebProfile;
class QDropEvent;
class QSplitter;
class TabBar;
class TitleBar;
class WindowButton;
class LoadBar;
class Bubble;
class BookmarksBar;
class Download;
class DownloadsButton;

class BrowserWindow : public QMainWindow
{
    Q_OBJECT
public:
    // The profile (and with it Chromium) isn't created until the first tab opens,
    // so the window shows up without waiting for the engine to start.
    explicit BrowserWindow(bool privateWindow = false);
    ~BrowserWindow() override;

    WebView *newTab(bool focus = true, const QUrl &url = QUrl());
    // A tab for a popup the page opens (window.open, target=_blank): Chromium loads it.
    WebView *newPopupTab(bool focus);
    WebView *currentView() const;
    WebProfile *profile();
    // Runs fn once the window has been painted for the first time (or after 300 ms at most).
    void runAfterFirstPaint(std::function<void()> fn);

    // Open browser windows (normal and incognito).
    static QList<BrowserWindow *> all();
    // Opens a window with a new tab.
    static void openWindow(bool privateWindow);
    // Turns what was typed in the bar into a URL or a search.
    static QUrl urlFromInput(const QString &input);
    // Shows a message in the active browser window.
    static void notify(const QString &message);
    // A download has started from one of its tabs: the downloads panel opens. emptyTab: the
    // tab was opened just for it and shows nothing; it leaves the tab bar (or, if alone, shows
    // the start page).
    void downloadStarted(Download *download, WebView *emptyTab);
    // Downloads url again, from a tab of a window of `profile` (null: a normal window).
    static void startDownload(WebProfile *profile, const QUrl &url);
    // Opens url in a new tab of the active normal window (or of a new one).
    static void openInNewTab(const QUrl &url);
    // Closes CID and reopens it with the tabs of the normal windows.
    static void restart();
    // After restart(): the arguments main() must relaunch CID with on exit.
    static const QStringList *restartArgs();
    // A normal window as CID was last closed, reopened at the next start: its tabs, the
    // one in front and where it was.
    struct SessionWindow {
        QList<QUrl> tabs;
        int current = 0;
        QByteArray geometry; // saveGeometry()
    };
    // The window that was in front first.
    static QList<SessionWindow> savedSession();
    // Opens the tabs of `saved` here (the one in front made current if `focus`).
    void restoreTabs(const SessionWindow &saved, bool focus);
    // The other windows of the session, each in a window of its own.
    static void restoreWindows(const QList<SessionWindow> &windows);

protected:
    void closeEvent(QCloseEvent *event) override;
    void showEvent(QShowEvent *event) override;
#ifdef Q_OS_WIN
    bool nativeEvent(const QByteArray &eventType, void *message, qintptr *result) override;
#endif
    void paintEvent(QPaintEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;
    void changeEvent(QEvent *event) override;
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    void handlePermission(const PermissionRequest &request);
    void buildTitleBar();
    void buildToolBar();
    void buildActions();
    // Windows: gives the borderless window the styles of a normal one (with no visible frame),
    // so the system animates minimizing, maximizing, restoring, opening and closing.
    void applyNativeFrame();
    QToolButton *toolButton(const QIcon &icon, const QString &tip);
    void runAfterFirstPaintNow(); // runs the pending runAfterFirstPaint() work, once
    // Writes the open normal windows and their tabs, plus `last` (the window being closed).
    static void saveSession(const BrowserWindow *last = nullptr);
    QJsonObject sessionEntry() const; // this window in the saved session
    static BrowserWindow *targetWindow(bool normalOnly); // where to show something
    bool inSession() const { return !m_private && isVisible(); } // its tabs are saved
    // Saves the session shortly after a change (in case CID doesn't close normally).
    void scheduleSessionSave();

    int tabCount() const;
    WebView *viewAt(int index) const;
    int indexOf(WebView *view) const;
    // Tabs that move from one window to another without reloading.
    void attachView(WebView *view, int index, bool focus);
    WebView *detachView(int index);
    void removeTab(WebView *view, int index); // from the bar and the stack
    WebView *createView(bool focus); // a new tab, at the end
    void recordHistory(WebView *view);
    void tearOffTab(int index, const QPoint &globalPos);
    // Developer tools, docked to the right of the page.
    void toggleDevTools();
    void showDevTools(WebView *view, bool open);
    void updateDevPane();
    void viewSource(WebView *view);
    void detachToNewWindow(int index, const QPoint &globalPos);
    bool tabMoveDropEvent(QDropEvent *drop);
    void showInsertMarker(int insertAt); // line in the gap where a dragged item will land
    void closeTab(int index);
    void moveTab(int from, int to);
    void onCurrentChanged(int index);
    void updateNavigation();
    void updateTitle();
    void setFullScreenMode(bool on);
    void suspendIdleTabs();
    void find();
    void findNext();
    void zoomBy(qreal delta);
    void showStatus(const QString &message, int timeoutMs = 0);
    void placeStatus();
    void onLoadState(WebView *view);
    void placeLoadBar();
    void spinTabs();
    void updateShield();
    void updateVpn();
    void updateStar();
    void toggleBookmark();
    void openInternal(const QUrl &url); // history, bookmarks, extensions…
    void updateTranslate();
    void showTranslate();
    void offerTranslate(WebView *view);
    // Link or text dragged onto the tab bar, as in Brave: between tabs it opens
    // a new one there; over a tab, it loads it in that tab.
    bool tabDropEvent(QEvent *event);
    bool windowDropEvent(QEvent *event);
    void pageLinkDrag(class WebView *view, const QString &json);
    void buildBookmarksBar();
    void fillBookmarksBar();
    void loadBookmarkIcons();
    void importVpnConfig();
    bool closeBubble(QWidget *anchor);
    void showBubble(Bubble *bubble); // the window's open menu or bubble (one at a time)
    void showTabMenu(QWidget *anchor);
    void showDownloadsMenu(bool toggle);
    QList<Download *> visibleDownloads() const;
    void fillExtensionBar();
    void showExtension(const QString &id, QWidget *anchor);
    void showMainMenu(QWidget *anchor);
    Qt::Edges edgesAt(const QPoint &globalPos) const;
    void setEdgeCursor(Qt::Edges edges);

    WebProfile *m_profile = nullptr;
    bool m_private;
    QString m_lastFind;
    QPointer<WebView> m_lastCurrent;
    Qt::Edges m_cursorEdges;

    TitleBar *m_titleBar;
    TabBar *m_tabBar;
    QStackedWidget *m_stack;
    QToolBar *m_toolbar;
    QLineEdit *m_urlBar;
    QAction *m_siteInfo;
    QAction *m_translate;        // translator, right to the left of the blocker
    QAction *m_shield;
    QSet<QString> m_offeredHosts;      // the translate bubble is offered once per site
    QToolButton *m_vpnButton;
    DownloadsButton *m_downloadsButton;
    QAction *m_star;             // bookmark for the current page
    QWidget *m_extensionBar = nullptr; // Chrome extensions' buttons (normal windows)
    BookmarksBar *m_bookmarksBar;    // below the address bar, as in Brave
    QPointer<Bubble> m_bubble;   // open menu or bubble (one at a time)
    QWidget *m_dropMarker = nullptr; // where something dragged onto the tabs will land
    QSplitter *m_split = nullptr; // page | developer tools
    QWidget *m_devPane = nullptr;
    bool m_dragging = false; // dragging one of its tabs (don't close even if left without tabs)
    WindowButton *m_maximize = nullptr;
    QAction *m_back;
    QAction *m_forward;
    QAction *m_reload;
    QAction *m_exitFullScreen;
    QIcon m_reloadIcon;
    QIcon m_stopIcon;
    QLabel *m_status;
    QTimer *m_statusTimer;
    LoadBar *m_loadBar;
    QTimer *m_spinTimer;  // spins the indicator of loading tabs
    QList<QIcon> m_spinFrames;
    int m_spinFrame = 0;
    std::function<void()> m_afterFirstPaint;
};
