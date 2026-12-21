#include "browserwindow.h"
#include "adblock.h"
#include "library.h"
#include "lineicons.h"
#include "loadbar.h"
#include "profile.h"
#include "searchengine.h"
#include "settings.h"
#include "startpage.h"
#include "style.h"
#include "titlebar.h"
#include "vpn.h"
#include "vpnpopup.h"
#include "bookmarksbar.h"
#include "bubble.h"
#include "downloads.h"
#include "downloadsbubble.h"
#include "engine.h"
#include "qtcef.h"
#include "extensionpopup.h"
#include "extensions.h"
#include "translatepopup.h"
#include "translator.h"

#include <QAction>
#include <QApplication>
#include <QClipboard>
#include <QDesktopServices>
#include <QDir>
#include <QFileInfo>
#include <QFileDialog>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QVBoxLayout>
#include <QSplitter>
#include <QCursor>
#include <QDrag>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMimeData>
#include <QDropEvent>
#include <QCloseEvent>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPainterPath>
#include <QPainter>
#include <QResizeEvent>
#include <QStackedWidget>
#include <QStandardPaths>
#include <QStyle>
#include <QTimer>
#include <QToolBar>
#include <QToolButton>
#include <QWindow>

#include <algorithm>
#include <initializer_list>
#include <optional>
#include <utility>

#ifdef Q_OS_WIN
#include <windows.h>
#endif
#ifdef Q_OS_LINUX
#include "x11window.h"
#endif

namespace {

// Background tabs: frozen first (0% CPU: their scripts, ads and trackers stop), then
// discarded (RAM freed). They wake up on their own when revisited (frozen ones at once,
// discarded ones reload). Hidden tabs stop drawing at once (WebView::syncVisibility);
// freezing soon also stops their scripts.
constexpr qint64 kFreezeAfterMs = 2 * 1000;
constexpr qint64 kDiscardAfterMs = 30 * 60 * 1000;
constexpr int kSuspendCheckMs = 1000;
constexpr int kSpinFrames = 12;     // frames per turn of the loading spinner
constexpr int kSpinFrameMs = 60;
constexpr int kResizeBorder = 6; // px of window border usable for resizing

// Session (see saveSession). The last normal window has closed: the saved session is final.
bool g_sessionClosed = false;
// Normal windows closed moments ago (as saved in the session). When CID quits, every window
// closes in a row (Windows asks each one; restart() closes them all): the last one saves
// them along with itself.
QJsonArray g_closedWindows;

// A mouse button is held down, wherever (Chromium's page windows get the clicks, not Qt).
bool mouseButtonDown()
{
#ifdef Q_OS_WIN
    for (int key : {VK_LBUTTON, VK_RBUTTON, VK_MBUTTON})
        if (GetAsyncKeyState(key) & 0x8000)
            return true;
    return false;
#elif defined(Q_OS_LINUX)
    return X11Window::mouseButtonDown();
#else
    return true;
#endif
}

// Blocker icon: CID's icon in color (on) or gray (off).
const QIcon &shieldIcon(bool enabled)
{
    static QIcon on, off;
    if (on.isNull()) {
        on = QApplication::windowIcon();
        for (int size : {16, 32}) {
            QImage img = on.pixmap(QSize(size, size)).toImage().convertToFormat(QImage::Format_ARGB32);
            for (int y = 0; y < img.height(); ++y) {
                auto *line = reinterpret_cast<QRgb *>(img.scanLine(y));
                for (int x = 0; x < img.width(); ++x) {
                    const int g = 90 + qGray(line[x]) * 45 / 100;
                    line[x] = qRgba(g, g, g, qAlpha(line[x]));
                }
            }
            off.addPixmap(QPixmap::fromImage(img));
        }
    }
    return enabled ? on : off;
}

// Bookmark star: gray outline (not saved) or filled with the icon color.
const QIcon &starIcon(bool filled)
{
    static QIcon on, off;
    if (on.isNull()) {
        for (int size : {16, 32}) {
            for (bool f : {true, false}) {
                QPixmap pm(size, size);
                pm.fill(Qt::transparent);
                QPainter p(&pm);
                p.setRenderHint(QPainter::Antialiasing);
                QPainterPath star;
                const QPointF c(size / 2.0, size / 2.0 + size * 0.04);
                const qreal outer = size * 0.46, inner = outer * 0.45;
                for (int i = 0; i < 10; ++i) {
                    const qreal r = i % 2 ? inner : outer;
                    const qreal a = qDegreesToRadians(-90.0 + i * 36.0);
                    const QPointF pt(c.x() + r * std::cos(a), c.y() + r * std::sin(a));
                    i ? star.lineTo(pt) : star.moveTo(pt);
                }
                star.closeSubpath();
                if (f) {
                    p.setPen(Qt::NoPen);
                    p.setBrush(Bubble::accent);
                } else {
                    p.setPen(QPen(QColor(160, 160, 160), size / 14.0, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
                }
                p.drawPath(star);
                p.end();
                (f ? on : off).addPixmap(pm);
            }
        }
    }
    return filled ? on : off;
}

QString tabText(const QString &title)
{
    return title.isEmpty() ? BrowserWindow::tr("Nueva pestaña") : title;
}

// Pages not worth showing in the address bar or reopening at the next start.
bool isBlankPage(const QUrl &url)
{
    return url.isEmpty() || url == QUrl(QStringLiteral("about:blank")) || StartPage::isStartPage(url);
}

} // namespace

QList<BrowserWindow *> BrowserWindow::all()
{
    QList<BrowserWindow *> list;
    const QWidgetList windows = QApplication::topLevelWidgets();
    for (QWidget *w : windows)
        if (auto *window = qobject_cast<BrowserWindow *>(w))
            list << window;
    return list;
}

void BrowserWindow::openWindow(bool privateWindow)
{
    auto *w = new BrowserWindow(privateWindow);
    w->newTab();
    w->show();
}

BrowserWindow::BrowserWindow(bool privateWindow)
    : m_private(privateWindow)
{
    if (!privateWindow)
        g_sessionClosed = false; // a normal window again (opened from an incognito one)
    setAttribute(Qt::WA_DeleteOnClose);
    setWindowFlag(Qt::FramelessWindowHint); // the tabs act as the title bar
    setMouseTracking(true);
    resize(1280, 820);

    m_stack = new QStackedWidget(this);
    m_devPane = new QWidget(this);
    auto *devLayout = new QVBoxLayout(m_devPane);
    devLayout->setContentsMargins(0, 0, 0, 0);
    m_devPane->hide();
    m_split = new QSplitter(Qt::Horizontal, this);
    m_split->setChildrenCollapsible(false);
    m_split->setHandleWidth(3);
    m_split->addWidget(m_stack);
    m_split->addWidget(m_devPane);
    m_split->setStretchFactor(0, 3);
    m_split->setStretchFactor(1, 2);
    setCentralWidget(m_split);

    buildTitleBar();
    buildToolBar();
    buildBookmarksBar();
    buildActions();

    // Messages: floating label over the page (like Chrome). A status bar
    // that appears and disappears would resize the page on every hovered link.
    m_status = new QLabel(this);
    // Over the page, which is Chromium's native window: it needs one of its own.
    m_status->setAttribute(Qt::WA_NativeWindow);
    m_status->setAttribute(Qt::WA_DontCreateNativeAncestors);
    m_status->setAutoFillBackground(true);
    m_status->setFrameShape(QFrame::StyledPanel);
    m_status->setContentsMargins(4, 1, 4, 1);
    m_status->hide();
    m_statusTimer = new QTimer(this);
    m_statusTimer->setSingleShot(true);
    connect(m_statusTimer, &QTimer::timeout, m_status, &QWidget::hide);

    // Loading indicators: thin bar over the page and spinning tab.
    m_loadBar = new LoadBar(this);
    m_loadBar->setAttribute(Qt::WA_NativeWindow);
    m_loadBar->setAttribute(Qt::WA_DontCreateNativeAncestors);
    m_spinTimer = new QTimer(this);
    m_spinTimer->setInterval(kSpinFrameMs);
    connect(m_spinTimer, &QTimer::timeout, this, &BrowserWindow::spinTabs);

    // Suspension of inactive tabs.
    auto *suspendTimer = new QTimer(this);
    connect(suspendTimer, &QTimer::timeout, this, &BrowserWindow::suspendIdleTabs);
    suspendTimer->start(kSuspendCheckMs);

    // Resize from the edges (without a system frame it must be done by hand).
    qApp->installEventFilter(this);

    updateNavigation();
    updateTitle();

    // Maximized, unless it was left windowed last time (like Brave and Chrome). Done
    // last: the state change updates the maximize button, which must already exist.
    if (appSettings().value(QStringLiteral("window/maximized"), true).toBool())
        setWindowState(Qt::WindowMaximized);
}

BrowserWindow::~BrowserWindow()
{
    setEdgeCursor({});
    // Pages (including those of closed tabs pending deletion)
    // must be destroyed before their profile.
    qDeleteAll(findChildren<WebView *>());
    if (m_private)
        delete m_profile;
}

QToolButton *BrowserWindow::toolButton(const QIcon &icon, const QString &tip)
{
    auto *button = new QToolButton;
    button->setIcon(icon);
    button->setToolTip(tip);
    button->setAccessibleName(tip); // screen readers
    button->setAutoRaise(true);
    button->setFocusPolicy(Qt::NoFocus);
    return button;
}

void BrowserWindow::buildTitleBar()
{
    m_titleBar = new TitleBar(this);
    m_titleBar->setMouseTracking(true);
    auto *layout = new QHBoxLayout(m_titleBar);
    layout->setContentsMargins(8, 0, 0, 0);
    layout->setSpacing(2);

    m_tabBar = new TabBar(m_titleBar);
    m_tabBar->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    layout->addWidget(m_tabBar, 0, Qt::AlignBottom);
    connect(m_tabBar, &QTabBar::currentChanged, this, &BrowserWindow::onCurrentChanged);
    connect(m_tabBar, &QTabBar::tabCloseRequested, this, &BrowserWindow::closeTab);
    connect(m_tabBar, &QTabBar::tabMoved, this, &BrowserWindow::moveTab);
    m_tabBar->onTearOff = [this](int index, QPoint globalPos) {
        // Outside the mouse event: the tab is removed from this bar.
        QTimer::singleShot(0, this, [this, index, globalPos] { tearOffTab(index, globalPos); });
    };

    // Dropping links or text on the tab strip (see tabDropEvent).
    m_titleBar->setAcceptDrops(true);
    m_dropMarker = new QWidget(m_titleBar);
    m_dropMarker->setAttribute(Qt::WA_StyledBackground);
    m_dropMarker->setAttribute(Qt::WA_TransparentForMouseEvents);
    m_dropMarker->hide();

    QToolButton *add = toolButton(LineIcons::icon(LineIcons::Kind::Add),
                                  tr("Nueva pestaña (Ctrl+T)"));
    add->setFixedSize(32, 32);
    connect(add, &QToolButton::clicked, this, [this] { newTab(); });
    layout->addWidget(add);
    layout->addStretch(1); // empty area: dragging moves the window

    QToolButton *tabList = toolButton(LineIcons::icon(LineIcons::Kind::ChevronDown),
                                      tr("Lista de pestañas"));
    tabList->setFixedSize(36, 32);
    connect(tabList, &QToolButton::clicked, this, [this, tabList] { showTabMenu(tabList); });
    layout->addWidget(tabList);

    auto *minimize = new WindowButton(WindowButton::Minimize, m_titleBar);
    m_maximize = new WindowButton(WindowButton::Maximize, m_titleBar);
    auto *close = new WindowButton(WindowButton::Close, m_titleBar);
    minimize->setToolTip(tr("Minimizar"));
    m_maximize->setToolTip(tr("Maximizar"));
    close->setToolTip(tr("Cerrar"));
    for (WindowButton *b : {minimize, m_maximize, close})
        layout->addWidget(b, 0, Qt::AlignTop);
    connect(minimize, &QAbstractButton::clicked, this, &QWidget::showMinimized);
    connect(m_maximize, &QAbstractButton::clicked, this, [this] { isMaximized() ? showNormal() : showMaximized(); });
    connect(close, &QAbstractButton::clicked, this, &QWidget::close);

    setMenuWidget(m_titleBar);
}

void BrowserWindow::buildToolBar()
{
    m_toolbar = new QToolBar(tr("Navegación"), this);
    m_toolbar->setMovable(false);
    m_toolbar->setFloatable(false);
    m_toolbar->toggleViewAction()->setVisible(false);
    m_toolbar->setContentsMargins(6, 4, 6, 4);
    m_toolbar->setMouseTracking(true);
    addToolBar(m_toolbar);

    m_back = m_toolbar->addAction(LineIcons::icon(LineIcons::Kind::Back), tr("Atrás"),
                                  this, [this] { if (auto *v = currentView()) v->back(); });
    m_back->setShortcuts(QKeySequence::Back);

    m_forward = m_toolbar->addAction(LineIcons::icon(LineIcons::Kind::Forward), tr("Adelante"),
                                     this, [this] { if (auto *v = currentView()) v->forward(); });
    m_forward->setShortcuts(QKeySequence::Forward);

    m_reloadIcon = LineIcons::icon(LineIcons::Kind::Reload);
    m_stopIcon = LineIcons::icon(LineIcons::Kind::Close);
    // The button toggles reload/stop; the shortcuts (in buildActions) always reload.
    m_reload = m_toolbar->addAction(m_reloadIcon, tr("Recargar"), this, [this] {
        if (auto *v = currentView())
            v->isLoading() ? v->stop() : v->reload();
    });

    m_urlBar = new QLineEdit(m_toolbar);
    m_urlBar->setProperty("cidPill", true);
    m_urlBar->setPlaceholderText(tr("Buscar o escribir una dirección"));
    m_urlBar->setMinimumHeight(32);
    m_urlBar->setTextMargins(6, 0, 6, 0);
    // Clicked, Ctrl+L, a new tab: what is typed goes to it, not to the page.
    connect(qApp, &QApplication::focusChanged, this, [this](QWidget *, QWidget *now) {
        if (now == m_urlBar)
            if (WebView *view = currentView())
                view->blurPage();
    });
    m_siteInfo = m_urlBar->addAction(QIcon(), QLineEdit::LeadingPosition);
    // On the right, the first one added ends up outermost: star · translator · blocker.
    m_shield = m_urlBar->addAction(QIcon(), QLineEdit::TrailingPosition);
    m_translate = m_urlBar->addAction(TranslatePopup::icon(false), QLineEdit::TrailingPosition);
    connect(m_translate, &QAction::triggered, this, &BrowserWindow::showTranslate);
    connect(TranslateService::instance(), &TranslateService::settingsChanged, this, &BrowserWindow::updateTranslate);
    m_star = m_urlBar->addAction(starIcon(false), QLineEdit::TrailingPosition);
    connect(m_star, &QAction::triggered, this, &BrowserWindow::toggleBookmark);
    connect(Library::instance(), &Library::bookmarksChanged, this, &BrowserWindow::updateStar);
    connect(m_shield, &QAction::triggered, this, [this] {
        AdBlock *adblock = AdBlock::instance();
        adblock->setEnabled(!adblock->isEnabled());
        if (auto *v = currentView()) // reload so the change takes effect
            v->reload();
    });
    connect(AdBlock::instance(), &AdBlock::enabledChanged, this, &BrowserWindow::updateShield);
    connect(AdBlock::instance(), &AdBlock::rulesChanged, this, &BrowserWindow::updateShield);
    m_toolbar->addWidget(m_urlBar);
    // Extensions run in normal windows only, as in Chrome.
    if (!m_private && chromeStyleActive()) {
        m_extensionBar = new QWidget(m_toolbar);
        auto *extLayout = new QHBoxLayout(m_extensionBar);
        extLayout->setContentsMargins(2, 0, 0, 0);
        extLayout->setSpacing(0);
        m_toolbar->addWidget(m_extensionBar);
        connect(Extensions::instance(), &Extensions::changed, this, &BrowserWindow::fillExtensionBar);
        fillExtensionBar();
    }
    connect(m_urlBar, &QLineEdit::returnPressed, this, [this] {
        const QUrl url = urlFromInput(m_urlBar->text());
        if (url.isEmpty())
            return;
        WebView *v = currentView();
        if (!v)
            v = newTab();
        v->load(url);
        v->setFocus();
    });

    // Incognito window: clearly visible badge next to the VPN.
    if (m_private) {
        auto *incognito = new QLabel(tr("Incógnito"));
        incognito->setToolTip(tr("Al cerrar esta ventana se borra todo: historial, cookies y datos de las webs."));
        incognito->setStyleSheet(QStringLiteral("QLabel{background:#2b2c31; color:#ececef; border:1px solid #4a4b52;"
                                                " border-radius:9px; padding:1px 8px; margin:0 2px 0 6px;"
                                                " font-weight:bold; font-size:8pt;}"));
        m_toolbar->addWidget(incognito);
    }

    // Browser-only VPN (vpn.h). A "VPN" pill: gray when off, colored when on.
    m_vpnButton = new QToolButton;
    m_vpnButton->setText(QStringLiteral("VPN"));
    m_vpnButton->setToolButtonStyle(Qt::ToolButtonTextOnly);
    m_vpnButton->setFocusPolicy(Qt::NoFocus);
    m_vpnButton->setCursor(Qt::PointingHandCursor);
    connect(m_vpnButton, &QToolButton::clicked, this, [this] {
        if (closeBubble(m_vpnButton)) // second click: just close
            return;
        auto *popup = new VpnPopup(this, m_vpnButton);
        connect(popup, &VpnPopup::addRequested, this, &BrowserWindow::importVpnConfig);
        showBubble(popup);
    });
    connect(Vpn::instance(), &Vpn::stateChanged, this, &BrowserWindow::updateVpn);
    connect(Vpn::instance(), &Vpn::connected, this, [this] {
        // Whatever failed while connecting is re-requested through the tunnel.
        for (int i = 0; i < tabCount(); ++i)
            if (viewAt(i)->loadFailed())
                viewAt(i)->reload();
    });
    m_toolbar->addWidget(m_vpnButton);
    updateVpn();

    m_downloadsButton = new DownloadsButton([this] { return visibleDownloads(); });
    m_downloadsButton->setIcon(
        LineIcons::icon(LineIcons::Kind::Download));
    m_downloadsButton->setAccessibleName(tr("Descargas"));
    m_downloadsButton->setAutoRaise(true);
    m_downloadsButton->setFocusPolicy(Qt::NoFocus);
    connect(m_downloadsButton, &QToolButton::clicked, this, [this] { showDownloadsMenu(true); });
    m_toolbar->addWidget(m_downloadsButton);
    // A download has ended: a notice, unless the panel is showing it.
    connect(Downloads::instance(), &Downloads::downloadFinished, this, [this](Download *d) {
        if (this != targetWindow(false) || !visibleDownloads().contains(d)
            || qobject_cast<DownloadsBubble *>(m_bubble.data()))
            return;
        showStatus(d->state() == Download::Completed
                       ? tr("Descargado: %1").arg(QDir::toNativeSeparators(d->path()))
                       : tr("Descarga fallida o cancelada: %1").arg(d->fileName()),
                   6000);
    });

    QToolButton *menuButton = toolButton(LineIcons::icon(LineIcons::Kind::Menu),
                                         tr("Menú"));
    connect(menuButton, &QToolButton::clicked, this, [this, menuButton] { showMainMenu(menuButton); });
    m_toolbar->addWidget(menuButton);
}

void BrowserWindow::buildActions()
{
    // Actions with shortcuts (the ☰ menu repeats them, see showMainMenu).
    auto action = [this](const QString &text, const QList<QKeySequence> &keys, auto &&fn) {
        auto *a = new QAction(text, this);
        a->setShortcuts(keys);
        connect(a, &QAction::triggered, this, fn);
        addAction(a);
        return a;
    };

    action({}, {QKeySequence(Qt::CTRL | Qt::Key_H)}, [this] { openInternal(StartPage::historyUrl()); });
    action({}, {QKeySequence(Qt::CTRL | Qt::Key_J)}, [this] { openInternal(StartPage::downloadsUrl()); });
    action({}, {QKeySequence(Qt::Key_F12), QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_I),
                QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_J)}, [this] { toggleDevTools(); });
    action({}, {QKeySequence(Qt::CTRL | Qt::Key_U)}, [this] { viewSource(currentView()); });
    action({}, {QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_O)}, [this] { openInternal(StartPage::bookmarksUrl()); });
    action({}, {QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_N)}, [] { openWindow(true); });
    action({}, {QKeySequence(Qt::CTRL | Qt::Key_T)}, [this] { newTab(); });
    action({}, {QKeySequence(Qt::CTRL | Qt::Key_N)}, [] { openWindow(false); });
    action({}, {QKeySequence(Qt::CTRL | Qt::Key_D)}, [this] { toggleBookmark(); });
    action({}, {QKeySequence(Qt::CTRL | Qt::Key_F)}, [this] { find(); });
    action({}, {QKeySequence(Qt::CTRL | Qt::Key_Plus), QKeySequence(Qt::CTRL | Qt::Key_Equal)},
           [this] { zoomBy(0.1); });
    action({}, {QKeySequence(Qt::CTRL | Qt::Key_Minus)}, [this] { zoomBy(-0.1); });
    action({}, {QKeySequence(Qt::CTRL | Qt::Key_0)}, [this] { if (auto *v = currentView()) v->setZoomFactor(1.0); });
    action({}, {QKeySequence(Qt::Key_F11)}, [this] { setFullScreenMode(!isFullScreen()); });
    action({}, {QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_Q)}, [] { QApplication::closeAllWindows(); });
    action({}, {QKeySequence(Qt::CTRL | Qt::Key_W), QKeySequence(Qt::CTRL | Qt::Key_F4)},
           [this] { closeTab(m_tabBar->currentIndex()); });
    action({}, {QKeySequence(Qt::CTRL | Qt::Key_L), QKeySequence(Qt::ALT | Qt::Key_D), QKeySequence(Qt::Key_F6)},
           [this] { m_urlBar->setFocus(); m_urlBar->selectAll(); });
    action({}, {QKeySequence(Qt::CTRL | Qt::Key_Tab), QKeySequence(Qt::CTRL | Qt::Key_PageDown)}, [this] {
        if (tabCount())
            m_tabBar->setCurrentIndex((m_tabBar->currentIndex() + 1) % tabCount());
    });
    action({}, {QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_Tab), QKeySequence(Qt::CTRL | Qt::Key_PageUp)}, [this] {
        if (tabCount())
            m_tabBar->setCurrentIndex((m_tabBar->currentIndex() + tabCount() - 1) % tabCount());
    });
    action({}, {QKeySequence(Qt::Key_F3)}, [this] { findNext(); });
    action({}, {QKeySequence(Qt::Key_F5), QKeySequence(Qt::CTRL | Qt::Key_R)},
           [this] { if (auto *v = currentView()) v->reload(); });
    action({}, {QKeySequence(Qt::SHIFT | Qt::Key_F5), QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_R)},
           [this] { if (auto *v = currentView()) v->reloadBypassingCache(); });
    m_exitFullScreen = action({}, {QKeySequence(Qt::Key_Escape)}, [this] {
        if (auto *v = currentView())
            v->exitFullScreen();
        setFullScreenMode(false);
    });
    m_exitFullScreen->setEnabled(false); // only in full screen, so Esc isn't stolen from websites
}

void BrowserWindow::runAfterFirstPaint(std::function<void()> fn)
{
    m_afterFirstPaint = std::move(fn);
    // In case the window never gets painted (minimized…).
    QTimer::singleShot(300, this, &BrowserWindow::runAfterFirstPaintNow);
}

void BrowserWindow::runAfterFirstPaintNow()
{
    if (auto fn = std::exchange(m_afterFirstPaint, nullptr))
        fn();
}

void BrowserWindow::paintEvent(QPaintEvent *event)
{
    QMainWindow::paintEvent(event);
    // Painting reaches the compositor at the end of this cycle; pending work goes in the next.
    if (m_afterFirstPaint)
        QTimer::singleShot(0, this, &BrowserWindow::runAfterFirstPaintNow);
}

void BrowserWindow::resizeEvent(QResizeEvent *event)
{
    QMainWindow::resizeEvent(event);
    m_tabBar->setIconSize(m_tabBar->iconSize()); // recomputes the tab width
    if (m_status->isVisible())
        placeStatus();
    placeLoadBar();
}

void BrowserWindow::showEvent(QShowEvent *event)
{
    applyNativeFrame(); // the window exists by now, but isn't on screen yet: it opens animated
    QMainWindow::showEvent(event);
}

void BrowserWindow::applyNativeFrame()
{
#ifdef Q_OS_WIN
    if (!testAttribute(Qt::WA_WState_Created) || isFullScreen())
        return;
    const HWND hwnd = reinterpret_cast<HWND>(winId());
    const LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_STYLE);
    const LONG_PTR wanted = (style & ~LONG_PTR(WS_POPUP)) | WS_OVERLAPPEDWINDOW;
    if (style == wanted)
        return;
    SetWindowLongPtrW(hwnd, GWL_STYLE, wanted);
    // Recomputes the (now empty, see nativeEvent) frame.
    SetWindowPos(hwnd, nullptr, 0, 0, 0, 0,
                 SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
#endif
}

#ifdef Q_OS_WIN
bool BrowserWindow::nativeEvent(const QByteArray &eventType, void *message, qintptr *result)
{
    const MSG *msg = static_cast<const MSG *>(message);
    switch (msg->message) {
    case WM_NCCALCSIZE:
        // The whole window is client area: no frame or title bar is drawn.
        if (msg->wParam && !isFullScreen()) {
            auto *params = reinterpret_cast<NCCALCSIZE_PARAMS *>(msg->lParam);
            // Maximized, Windows makes the window larger than the screen by the width of
            // the (invisible) frame: the content is kept to the work area (without the taskbar).
            if (IsZoomed(msg->hwnd)) {
                MONITORINFO info = {};
                info.cbSize = sizeof info;
                if (GetMonitorInfoW(MonitorFromRect(&params->rgrc[0], MONITOR_DEFAULTTONEAREST), &info))
                    params->rgrc[0] = info.rcWork;
            }
            *result = 0;
            return true;
        }
        break;
    case WM_NCACTIVATE:
        // Changing focus would repaint the standard title bar over the window for a moment.
        *result = DefWindowProcW(msg->hwnd, msg->message, msg->wParam, -1);
        return true;
    default:
        break;
    }
    return QMainWindow::nativeEvent(eventType, message, result);
}
#endif

void BrowserWindow::changeEvent(QEvent *event)
{
    QMainWindow::changeEvent(event);
    if (event->type() == QEvent::WindowStateChange) {
        // Leaving full screen, Qt gives the window its borderless style back.
        if (!isFullScreen())
            QTimer::singleShot(0, this, &BrowserWindow::applyNativeFrame);
        const bool maximized = isMaximized();
        if (!isFullScreen() && !isMinimized() && isVisible())
            appSettings().setValue(QStringLiteral("window/maximized"), maximized);
        if (m_maximize) {
            m_maximize->setKind(maximized ? WindowButton::Restore : WindowButton::Maximize);
            m_maximize->setToolTip(maximized ? tr("Restaurar") : tr("Maximizar"));
        }
        if (maximized)
            setEdgeCursor({});
    }
}

Qt::Edges BrowserWindow::edgesAt(const QPoint &globalPos) const
{
    if (isMaximized() || isFullScreen())
        return {};
    const QPoint p = mapFromGlobal(globalPos);
    Qt::Edges edges;
    if (p.x() < kResizeBorder)
        edges |= Qt::LeftEdge;
    else if (p.x() >= width() - kResizeBorder)
        edges |= Qt::RightEdge;
    if (p.y() < kResizeBorder)
        edges |= Qt::TopEdge;
    else if (p.y() >= height() - kResizeBorder)
        edges |= Qt::BottomEdge;
    return edges;
}

void BrowserWindow::setEdgeCursor(Qt::Edges edges)
{
    if (edges == m_cursorEdges)
        return;
    if (m_cursorEdges)
        QGuiApplication::restoreOverrideCursor();
    m_cursorEdges = edges;
    if (!edges)
        return;
    Qt::CursorShape shape = Qt::SizeVerCursor;
    if (edges == (Qt::LeftEdge | Qt::TopEdge) || edges == (Qt::RightEdge | Qt::BottomEdge))
        shape = Qt::SizeFDiagCursor;
    else if (edges == (Qt::RightEdge | Qt::TopEdge) || edges == (Qt::LeftEdge | Qt::BottomEdge))
        shape = Qt::SizeBDiagCursor;
    else if (edges & (Qt::LeftEdge | Qt::RightEdge))
        shape = Qt::SizeHorCursor;
    QGuiApplication::setOverrideCursor(shape);
}

bool BrowserWindow::eventFilter(QObject *watched, QEvent *event)
{
    const QEvent::Type type = event->type();
    if (watched == m_titleBar && (type == QEvent::DragEnter || type == QEvent::DragMove
                                  || type == QEvent::DragLeave || type == QEvent::Drop))
        return tabDropEvent(event);
    // Qt may pick the main window itself as the drop target even over the
    // title bar (its childAt() misses the menu widget): pass those on too.
    if (watched == this && (type == QEvent::DragEnter || type == QEvent::DragMove
                            || type == QEvent::DragLeave || type == QEvent::Drop))
        return windowDropEvent(event);
    // A click on the address bar when Qt already gave it the focus (no focus change): the
    // page may still have the keyboard.
    if (watched == m_urlBar && type == QEvent::MouseButtonPress)
        if (WebView *view = currentView())
            view->blurPage();
    if (type != QEvent::MouseMove && type != QEvent::MouseButtonPress && type != QEvent::Leave)
        return false;
    if (!watched->isWidgetType() || static_cast<QWidget *>(watched)->window() != this)
        return false;
    if (type == QEvent::Leave) {
        if (watched == this)
            setEdgeCursor({});
        return false;
    }
    const auto *mouse = static_cast<QMouseEvent *>(event);
    const Qt::Edges edges = edgesAt(mouse->globalPosition().toPoint());
    if (type == QEvent::MouseMove) {
        if (mouse->buttons() == Qt::NoButton)
            setEdgeCursor(edges);
        return false;
    }
    if (mouse->button() == Qt::LeftButton && edges && windowHandle()) {
        setEdgeCursor({});
        windowHandle()->startSystemResize(edges);
        return true;
    }
    return false;
}

namespace {
// Dragged CID tab (pointer to its WebView, only valid within this process).
const QString kTabMime = QStringLiteral("application/x-cid-tab");

WebView *draggedView(const QMimeData *mime)
{
    const quintptr ptr = mime->data(kTabMime).toULongLong();
    // Only if it is still a tab of some window (the pointer is never used blindly).
    for (BrowserWindow *window : BrowserWindow::all())
        for (WebView *view : window->findChildren<WebView *>())
            if (quintptr(view) == ptr)
                return view;
    return nullptr;
}
} // namespace

// A tab dragged from this or another window: placed in the gap where it is dropped.
bool BrowserWindow::tabMoveDropEvent(QDropEvent *drop)
{
    WebView *view = draggedView(drop->mimeData());
    BrowserWindow *source = view ? view->browserWindow() : nullptr;
    // Each incognito window has its own profile: its tabs can't be mixed.
    if (!source || source->indexOf(view) < 0 || view->profile() != profile()) {
        m_dropMarker->hide();
        drop->ignore();
        return true;
    }
    const QPoint at = m_tabBar->mapFrom(m_titleBar, drop->position().toPoint());
    const int over = m_tabBar->tabAt(QPoint(at.x(), m_tabBar->height() / 2));
    int insertAt = at.x() < 0 ? 0 : m_tabBar->count();
    if (over >= 0) {
        const QRect r = m_tabBar->tabRect(over);
        insertAt = at.x() < r.center().x() ? over : over + 1;
    }
    drop->setDropAction(Qt::MoveAction);
    drop->accept();

    if (drop->type() == QEvent::Drop) {
        m_dropMarker->hide();
        if (source == this) {
            const int from = indexOf(view);
            const int to = insertAt > from ? insertAt - 1 : insertAt;
            if (to != from)
                m_tabBar->moveTab(from, to);
            m_tabBar->setCurrentIndex(indexOf(view));
        } else {
            source->detachView(source->indexOf(view)); // the source window closes itself if left empty
            attachView(view, insertAt, true);
            activateWindow();
            raise();
        }
        return true;
    }
    showInsertMarker(insertAt);
    return true;
}

void BrowserWindow::showInsertMarker(int insertAt)
{
    const QRect bar = m_tabBar->geometry();
    const int count = m_tabBar->count();
    int x = insertAt < count ? m_tabBar->tabRect(insertAt).left()
                             : (count ? m_tabBar->tabRect(count - 1).right() + 1 : 0);
    x = std::clamp(x, 0, bar.width() - 1) + bar.left();
    m_dropMarker->setStyleSheet(QStringLiteral("background:%1; border-radius:1px;").arg(Bubble::accent.name()));
    m_dropMarker->setGeometry(x - 1, bar.top() + 6, 3, bar.height() - 10);
    m_dropMarker->show();
    m_dropMarker->raise();
}

void BrowserWindow::pageLinkDrag(WebView *view, const QString &json)
{
    // The point comes in the page's device pixels.
    const QJsonObject drag = QJsonDocument::fromJson(json.toUtf8()).object();
    const QString phase = drag.value(QStringLiteral("phase")).toString();
    const QUrl url(drag.value(QStringLiteral("url")).toString());
    const QPointF inPage(drag.value(QStringLiteral("x")).toDouble(), drag.value(QStringLiteral("y")).toDouble());
    const QPoint at = m_titleBar->mapFromGlobal(view->mapToGlobal(inPage / view->devicePixelRatioF())).toPoint();
    if (phase != QLatin1String("move")) // the moves would flood the trace
        Engine::trace(QStringLiteral("link drag ") + phase + QLatin1Char(' ') + url.toString()
                      + QStringLiteral(" at %1,%2 (tab bar %3)").arg(at.x()).arg(at.y()).arg(m_titleBar->rect().contains(at)));
    if (phase == QLatin1String("press") || phase == QLatin1String("start"))
        return;
    if (phase == QLatin1String("cancel") || !url.isValid() || !m_titleBar->rect().contains(at)) {
        m_dropMarker->hide();
        return;
    }
    QMimeData mime;
    mime.setUrls({url});
    if (phase == QLatin1String("end")) {
        QDropEvent drop(QPointF(at), Qt::CopyAction, &mime, Qt::NoButton, Qt::NoModifier);
        tabDropEvent(&drop);
    } else {
        QDragMoveEvent move(at, Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
        tabDropEvent(&move);
    }
}

bool BrowserWindow::windowDropEvent(QEvent *event)
{
    if (event->type() == QEvent::DragLeave)
        return tabDropEvent(event);
    auto *drop = static_cast<QDropEvent *>(event);
    const QPointF at = m_titleBar->mapFrom(this, drop->position());
    if (!m_titleBar->rect().contains(at.toPoint())) {
        m_dropMarker->hide();
        drop->ignore();
        return true;
    }
    const auto actions = drop->possibleActions();
    const QMimeData *mime = drop->mimeData();
    bool handled;
    if (event->type() == QEvent::Drop) {
        QDropEvent translated(at, actions, mime, drop->buttons(), drop->modifiers());
        handled = tabDropEvent(&translated);
        drop->setDropAction(translated.dropAction());
        drop->setAccepted(translated.isAccepted());
    } else if (event->type() == QEvent::DragEnter) {
        QDragEnterEvent translated(at.toPoint(), actions, mime, drop->buttons(), drop->modifiers());
        handled = tabDropEvent(&translated);
        drop->setDropAction(translated.dropAction());
        drop->setAccepted(translated.isAccepted());
    } else {
        QDragMoveEvent translated(at.toPoint(), actions, mime, drop->buttons(), drop->modifiers());
        handled = tabDropEvent(&translated);
        drop->setDropAction(translated.dropAction());
        drop->setAccepted(translated.isAccepted());
    }
    return handled;
}

bool BrowserWindow::tabDropEvent(QEvent *event)
{
    if (event->type() == QEvent::DragLeave) {
        m_dropMarker->hide();
        return true;
    }
    auto *drop = static_cast<QDropEvent *>(event); // DragEnter and DragMove are too
    const QMimeData *mime = drop->mimeData();
    if (mime->hasFormat(kTabMime))
        return tabMoveDropEvent(drop);
    QUrl url;
    if (mime->hasUrls() && !mime->urls().isEmpty())
        url = mime->urls().constFirst();
    else if (mime->hasText())
        url = urlFromInput(mime->text().left(2000)); // text: address or search
    if (!url.isValid() || url.isEmpty()) {
        m_dropMarker->hide();
        drop->ignore();
        return true;
    }

    // Over a tab (its middle half): load there. Near an edge or in the empty
    // area: new tab in that gap.
    const QPoint at = m_tabBar->mapFrom(m_titleBar, drop->position().toPoint());
    const int index = m_tabBar->tabAt(QPoint(at.x(), m_tabBar->height() / 2));
    int insertAt = at.x() < 0 ? 0 : m_tabBar->count();
    bool replace = false;
    if (index >= 0) {
        const QRect r = m_tabBar->tabRect(index);
        const int edge = r.width() / 4;
        if (at.x() < r.left() + edge)
            insertAt = index;
        else if (at.x() > r.right() - edge)
            insertAt = index + 1;
        else
            replace = true;
    }

    drop->setDropAction(Qt::CopyAction);
    drop->accept();
    if (event->type() == QEvent::Drop) {
        m_dropMarker->hide();
        if (replace) {
            m_tabBar->setCurrentIndex(index);
            viewAt(index)->load(url);
        } else {
            WebView *view = newTab(true, url); // appended at the end
            const int from = indexOf(view);
            if (from >= 0 && insertAt < from)
                m_tabBar->moveTab(from, insertAt);
        }
        return true;
    }

    if (!replace) {
        showInsertMarker(insertAt);
        return true;
    }
    m_dropMarker->setStyleSheet(QStringLiteral("background:rgba(239,59,20,0.22); border:2px solid %1;"
                                               " border-radius:8px;").arg(Bubble::accent.name()));
    m_dropMarker->setGeometry(m_tabBar->tabRect(index).translated(m_tabBar->geometry().topLeft()).adjusted(2, 3, -2, -1));
    m_dropMarker->show();
    m_dropMarker->raise();
    return true;
}

void BrowserWindow::showStatus(const QString &message, int timeoutMs)
{
    m_statusTimer->stop();
    if (message.isEmpty() || isFullScreen()) {
        m_status->hide();
        return;
    }
    m_status->setText(m_status->fontMetrics().elidedText(message, Qt::ElideMiddle, width() / 2));
    placeStatus();
    m_status->show();
    m_status->raise();
    if (timeoutMs > 0)
        m_statusTimer->start(timeoutMs);
}

void BrowserWindow::placeStatus()
{
    m_status->adjustSize();
    m_status->move(0, height() - m_status->height());
}

WebProfile *BrowserWindow::profile()
{
    if (!m_profile) {
        m_profile = m_private ? createPrivateProfile() : persistentProfile();
        loadBookmarkIcons(); // engine is up now: load the bookmarks bar icons
    }
    return m_profile;
}

int BrowserWindow::tabCount() const
{
    return m_stack->count();
}

WebView *BrowserWindow::viewAt(int index) const
{
    return qobject_cast<WebView *>(m_stack->widget(index));
}

int BrowserWindow::indexOf(WebView *view) const
{
    return m_stack->indexOf(view);
}

WebView *BrowserWindow::currentView() const
{
    return qobject_cast<WebView *>(m_stack->currentWidget());
}

void BrowserWindow::attachView(WebView *view, int index, bool focus)
{
    view->setWindow(this);
    index = m_stack->insertWidget(index, view); // view first: insertTab may emit currentChanged
    const QString title = view->title();
    m_tabBar->insertTab(index, view->isLoading() || view->icon().isNull() ? QIcon() : view->icon(), tabText(title));
    m_tabBar->setTabToolTip(index, title);

    connect(view, &WebView::titleChanged, this, [this, view](const QString &title) {
        const int i = indexOf(view);
        if (i < 0)
            return;
        m_tabBar->setTabText(i, tabText(title));
        m_tabBar->setTabToolTip(i, title);
        if (view == currentView())
            updateTitle();
    });
    connect(view, &WebView::iconChanged, this, [this, view](const QIcon &icon) {
        const int i = indexOf(view);
        if (i >= 0 && !view->isLoading()) // while loading, the tab shows the spinner
            m_tabBar->setTabIcon(i, icon);
    });
    auto updateIfCurrent = [this, view] {
        if (view == currentView())
            updateNavigation();
    };
    connect(view, &WebView::urlChanged, this, updateIfCurrent);
    connect(view, &WebView::urlChanged, this, &BrowserWindow::scheduleSessionSave);
    connect(view, &WebView::loadStateChanged, this, [this, view] { onLoadState(view); });
    connect(view, &WebView::linkDragged, this, [this, view](const QString &json) { pageLinkDrag(view, json); });
    connect(view->translator(), &PageTranslator::changed, this, [this, view] {
        if (view == currentView())
            updateTranslate();
    });
    connect(view->translator(), &PageTranslator::offer, this, [this, view] { offerTranslate(view); });
    connect(view, &WebView::linkHovered, this, [this](const QString &link) { showStatus(link); });
    connect(view, &WebView::windowCloseRequested, this, [this, view] { closeTab(indexOf(view)); });
    connect(view, &WebView::inspectRequested, this, [this, view](const QPoint &at) {
        showDevTools(view, true);
        view->devTools(false)->inspect(at);
    });
    connect(view, &WebView::viewSourceRequested, this, [this, view] { viewSource(view); });
    // A click in the page: Qt doesn't see it (Chromium's window gets it). The page also takes
    // the focus without one (the window activated, a tab shown or closed…): the open menu
    // only closes if a mouse button is down.
    connect(view, &WebView::focused, this, [this] {
        if (m_bubble && m_bubble->isVisible() && mouseButtonDown())
            m_bubble->close();
        if (m_urlBar->hasFocus())
            m_urlBar->clearFocus();
    });
    connect(view, &WebView::fullScreenRequested, this, &BrowserWindow::setFullScreenMode);
    connect(view, &WebView::permissionRequested, this, &BrowserWindow::handlePermission);

    if (focus)
        m_tabBar->setCurrentIndex(index);
    if (view->isLoading())
        onLoadState(view);
    updateDevPane();
}

void BrowserWindow::toggleDevTools()
{
    if (WebView *view = currentView())
        showDevTools(view, !view->devToolsOpen());
}

void BrowserWindow::showDevTools(WebView *view, bool open)
{
    view->setDevToolsOpen(open);
    if (open)
        view->devTools(true);
    updateDevPane();
    if (open && view == currentView())
        view->devTools(false)->setFocus();
}

// The pane shows the current tab's devtools, if it has them open.
void BrowserWindow::updateDevPane()
{
    WebView *view = currentView();
    DevToolsView *wanted = view && view->devToolsOpen() ? view->devTools(false) : nullptr;
    for (DevToolsView *dev : m_devPane->findChildren<DevToolsView *>(Qt::FindDirectChildrenOnly))
        if (dev != wanted)
            dev->hide();
    if (!wanted) {
        m_devPane->hide();
        return;
    }
    if (wanted->parentWidget() != m_devPane) {
        wanted->setParent(m_devPane);
        m_devPane->layout()->addWidget(wanted);
    }
    wanted->show();
    if (!m_devPane->isVisible()) {
        m_devPane->show();
        const int total = m_split->width();
        m_split->setSizes({total * 3 / 5, total * 2 / 5});
    }
}

void BrowserWindow::viewSource(WebView *view)
{
    if (view && view->url().isValid() && !view->url().scheme().startsWith(QLatin1String("view-source")))
        newTab(true, QUrl(QStringLiteral("view-source:") + view->url().toString()));
}

WebView *BrowserWindow::detachView(int index)
{
    WebView *view = viewAt(index);
    if (!view)
        return nullptr;
    // Drop connections to this window (history ones belong to the view itself).
    disconnect(view, nullptr, this, nullptr);
    disconnect(view->translator(), nullptr, this, nullptr);
    if (m_lastCurrent == view)
        m_lastCurrent = nullptr;
    if (DevToolsView *dev = view->devTools(false); dev && dev->parentWidget() == m_devPane) {
        dev->hide();
        dev->setParent(nullptr); // goes along with the tab
    }
    removeTab(view, index);
    // Another window took it: this one has no role left (if it is the dragging one, it
    // closes when the drag ends, in tearOffTab).
    if (tabCount() == 0 && !m_dragging)
        QTimer::singleShot(0, this, &QWidget::close);
    return view;
}

void BrowserWindow::tearOffTab(int index, const QPoint &globalPos)
{
    WebView *dragged = viewAt(index);
    if (!dragged)
        return;
    // System drag and drop: works across windows on Wayland too (which doesn't
    // tell where each window is). If dropped on the tab bar of a CID
    // window, that window keeps it (tabMoveDropEvent).
    auto *mime = new QMimeData;
    mime->setData(kTabMime, QByteArray::number(quintptr(dragged)));
    auto *drag = new QDrag(m_tabBar);
    drag->setMimeData(mime);
    const QRect rect = m_tabBar->tabRect(index);
    drag->setPixmap(m_tabBar->grab(rect));
    drag->setHotSpot(QPoint(rect.width() / 3, rect.height() / 2));
    QPointer<BrowserWindow> self(this);
    QPointer<WebView> guard(dragged);
    m_dragging = true;
    const Qt::DropAction result = drag->exec(Qt::MoveAction);
    if (!self)
        return;
    m_dragging = false;
    const bool stillHere = guard && indexOf(guard) >= 0;
    // Dropped outside any bar: into a new window (if another tab remains here;
    // not in incognito, since the new window would have another profile).
    if (stillHere && result == Qt::IgnoreAction && tabCount() >= 2 && !m_private)
        detachToNewWindow(indexOf(guard), QCursor::pos().isNull() ? globalPos : QCursor::pos());
    if (tabCount() == 0)
        close();
}

void BrowserWindow::detachToNewWindow(int index, const QPoint &globalPos)
{
    WebView *view = detachView(index);
    if (!view)
        return;
    auto *window = new BrowserWindow(false);
    window->m_profile = m_profile;
    window->setWindowState(Qt::WindowNoState);
    const QSize size = isMaximized() ? QSize(width() * 2 / 3, height() * 2 / 3) : this->size();
    window->resize(size);
    window->move(globalPos - QPoint(size.width() / 4, 20));
    window->attachView(view, 0, true);
    window->show();
    window->loadBookmarkIcons();
    view->setFocus();
}

WebView *BrowserWindow::createView(bool focus)
{
    auto *view = new WebView(profile(), this);
    attachView(view, m_tabBar->count(), focus);
    recordHistory(view);
    return view;
}

WebView *BrowserWindow::newTab(bool focus, const QUrl &url)
{
    WebView *view = createView(false); // made current once loading
    const int index = indexOf(view);

    view->load(url.isEmpty() ? StartPage::url(m_private) : url); // a hidden tab loads when first shown
    if (!focus && !url.isEmpty()) {
        QString host = url.host();
        if (host.startsWith(QLatin1String("www.")))
            host.remove(0, 4);
        m_tabBar->setTabText(index, tabText(host));
        m_tabBar->setTabToolTip(index, url.toString());
    }
    if (focus) {
        m_tabBar->setCurrentIndex(index);
        if (url.isEmpty())
            m_urlBar->setFocus();
    }
    return view;
}

void BrowserWindow::recordHistory(WebView *view)
{
    // History (not in incognito): once the page has been open for a moment, with its
    // title. Also covers sites that change address without reloading (YouTube).
    if (!m_private) {
        auto *record = new QTimer(view);
        record->setSingleShot(true);
        record->setInterval(1500);
        connect(record, &QTimer::timeout, view, [view] {
            if (!view->isLoading() && !view->loadFailed()) // if still loading, recorded when it finishes
                Library::instance()->addVisit(view->url(), view->title());
        });
        connect(view, &WebView::urlChanged, record, qOverload<>(&QTimer::start));
        connect(view, &WebView::titleChanged, record, qOverload<>(&QTimer::start));
        connect(view, &WebView::loadStateChanged, record, [view, record] {
            if (!view->isLoading())
                record->start();
        });
    }
}

WebView *BrowserWindow::newPopupTab(bool focus)
{
    // Its native window must exist now: Chromium creates the popup's page right inside.
    return createView(focus);
}

void BrowserWindow::removeTab(WebView *view, int index)
{
    m_stack->removeWidget(view);
    m_tabBar->removeTab(index);
    m_stack->setCurrentIndex(m_tabBar->currentIndex());
}

void BrowserWindow::closeTab(int index)
{
    WebView *view = viewAt(index);
    if (!view)
        return;
    removeTab(view, index);
    view->deleteLater(); // may come from a signal of the page itself
    if (tabCount() == 0)
        close();
    else
        scheduleSessionSave();
}

void BrowserWindow::moveTab(int from, int to)
{
    QWidget *view = m_stack->widget(from);
    m_stack->removeWidget(view);
    m_stack->insertWidget(to, view);
    m_stack->setCurrentIndex(m_tabBar->currentIndex());
    scheduleSessionSave();
}

void BrowserWindow::onCurrentChanged(int index)
{
    m_stack->setCurrentIndex(index);
    if (m_lastCurrent)
        m_lastCurrent->touch(); // starts counting its inactivity
    WebView *view = viewAt(index);
    m_lastCurrent = view;
    if (view) {
        view->touch();
        view->setLifecycle(WebView::Lifecycle::Active);
    }
    m_urlBar->clearFocus();
    m_loadBar->reset();
    if (view && view->isLoading())
        onLoadState(view);
    updateNavigation();
    updateTitle();
    updateDevPane();
    scheduleSessionSave();
}

void BrowserWindow::onLoadState(WebView *view)
{
    const int i = indexOf(view);
    if (i < 0)
        return;
    if (view->isLoading()) {
        if (!m_spinTimer->isActive()) {
            spinTabs(); // first frame right away, without waiting for the timer
            m_spinTimer->start();
        }
    } else {
        m_tabBar->setTabIcon(i, view->icon());
    }
    if (view == currentView()) {
        placeLoadBar();
        m_loadBar->setState(view->isLoading(), view->progress());
        updateNavigation();
    }
}

void BrowserWindow::placeLoadBar()
{
    const QRect r(m_stack->mapTo(this, QPoint()), m_stack->size()); // the page, right below the toolbar
    m_loadBar->setGeometry(r.x(), r.y(), r.width(), m_loadBar->height());
}

void BrowserWindow::spinTabs()
{
    if (m_spinFrames.isEmpty()) { // drawn once, on first use
        const qreal dpr = devicePixelRatioF();
        const int size = m_tabBar->iconSize().width();
        for (int f = 0; f < kSpinFrames; ++f) {
            QPixmap pm(QSize(size, size) * dpr);
            pm.setDevicePixelRatio(dpr);
            pm.fill(Qt::transparent);
            QPainter p(&pm);
            p.setRenderHint(QPainter::Antialiasing);
            const QRectF r = QRectF(0, 0, size, size).adjusted(2, 2, -2, -2);
            QColor track = palette().color(QPalette::WindowText);
            track.setAlphaF(0.15);
            p.setPen(QPen(track, 2));
            p.drawEllipse(r);
            p.setPen(QPen(Bubble::accent, 2, Qt::SolidLine, Qt::RoundCap));
            p.drawArc(r, (90 - f * 360 / kSpinFrames) * 16, -100 * 16);
            m_spinFrames.append(QIcon(pm));
        }
    }
    m_spinFrame = (m_spinFrame + 1) % kSpinFrames;
    bool any = false;
    for (int i = 0; i < tabCount(); ++i) {
        if (viewAt(i)->isLoading()) {
            m_tabBar->setTabIcon(i, m_spinFrames.at(m_spinFrame));
            any = true;
        }
    }
    if (!any)
        m_spinTimer->stop();
}

void BrowserWindow::updateNavigation()
{
    WebView *view = currentView();
    m_back->setEnabled(view && view->canGoBack());
    m_forward->setEnabled(view && view->canGoForward());

    const bool loading = view && view->isLoading();
    m_reload->setIcon(loading ? m_stopIcon : m_reloadIcon);
    m_reload->setText(loading ? tr("Detener") : tr("Recargar"));

    updateShield();
    const QUrl url = view ? view->url() : QUrl();
    const QString scheme = url.scheme();
    if (scheme == QLatin1String("https")) {
        m_siteInfo->setIcon(LineIcons::icon(LineIcons::Kind::Lock));
        m_siteInfo->setToolTip(tr("Conexión segura"));
        m_siteInfo->setVisible(true);
    } else if (scheme == QLatin1String("http")) {
        m_siteInfo->setIcon(LineIcons::icon(LineIcons::Kind::Unlock));
        m_siteInfo->setToolTip(tr("Conexión no segura"));
        m_siteInfo->setVisible(true);
    } else {
        m_siteInfo->setVisible(false);
    }

    updateStar();
    updateTranslate();
    if (!m_urlBar->hasFocus()) {
        // On the start page, the bar is left empty for typing.
        m_urlBar->setText(isBlankPage(url) ? QString() : url.toDisplayString());
        m_urlBar->setCursorPosition(0);
    }
}

void BrowserWindow::updateVpn()
{
    // "VPN" pill in the icon color: outline when off, filled when on.
    const Vpn *vpn = Vpn::instance();
    const QString accent = Bubble::accent.name();
    QString style;
    QString tip = vpn->statusText();
    switch (vpn->state()) {
    case Vpn::State::Off:
        style = QStringLiteral("border:1px solid %1; color:%1;").arg(accent);
        tip = tr("VPN desactivada");
        break;
    case Vpn::State::Connecting:
        style = QStringLiteral("border:1px dotted %1; color:%1;").arg(accent);
        break;
    case Vpn::State::On:
        style = QStringLiteral("border:1px solid %1; background:%1; color:white;").arg(accent);
        break;
    case Vpn::State::Error:
        style = QStringLiteral("border:1px dashed %1; color:%1;").arg(Bubble::error.name());
        break;
    }
    m_vpnButton->setStyleSheet(QStringLiteral("QToolButton{%1 border-radius:9px; padding:1px 7px;"
                                              " margin:0 4px; font-weight:bold; font-size:8pt;}")
                                   .arg(style));
    m_vpnButton->setToolTip(tip);
}

void BrowserWindow::importVpnConfig()
{
    const QStringList paths = QFileDialog::getOpenFileNames(
        this, tr("Añadir países: ficheros WireGuard"),
        QStandardPaths::writableLocation(QStandardPaths::DownloadLocation),
        tr("WireGuard (*.conf);;Todos los ficheros (*)"));
    QStringList errors;
    for (const QString &path : paths) {
        const QString error = Vpn::instance()->addServer(path);
        if (!error.isEmpty())
            errors << QFileInfo(path).fileName() + QStringLiteral(": ") + error;
    }
    if (!errors.isEmpty())
        QMessageBox::warning(this, tr("VPN"), errors.join(QLatin1Char('\n')));
}

void BrowserWindow::buildBookmarksBar()
{
    m_bookmarksBar = new BookmarksBar(this);
    m_bookmarksBar->setWindowTitle(tr("Marcadores"));
    m_bookmarksBar->setMovable(false);
    m_bookmarksBar->setFloatable(false);
    m_bookmarksBar->toggleViewAction()->setVisible(false);
    m_bookmarksBar->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    m_bookmarksBar->setIconSize(QSize(16, 16));
    m_bookmarksBar->setContentsMargins(6, 0, 6, 2);
    m_bookmarksBar->setStyleSheet(QStringLiteral(
        "QToolBar{border:none; spacing:2px;}"
        "QToolButton{padding:3px 8px; border-radius:6px; font-size:9pt;}"
        "QToolButton:hover{background:rgba(128,128,128,0.2);}"));
    m_bookmarksBar->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(m_bookmarksBar, &BookmarksBar::openInNewTab, this, [this](QAction *a, bool foreground) {
        newTab(foreground, a->data().toUrl());
    });
    connect(m_bookmarksBar, &QWidget::customContextMenuRequested, this, [this](const QPoint &pos) {
        QAction *a = m_bookmarksBar->actionAt(pos);
        if (!a)
            return;
        const QUrl url = a->data().toUrl();
        QWidget *button = m_bookmarksBar->widgetForAction(a);
        closeBubble(nullptr);
        auto *menu = new MenuBubble(this, button, 240);
        menu->addItem({}, tr("Abrir en pestaña nueva"), [this, url] { newTab(true, url); });
        menu->addItem({}, tr("Copiar dirección"), [url] { QGuiApplication::clipboard()->setText(url.toString()); });
        menu->addSeparator();
        menu->addItem({}, tr("Quitar de marcadores"), [url] { Library::instance()->removeBookmark(url); });
        showBubble(menu);
    });
    connect(m_bookmarksBar, &BookmarksBar::moved, Library::instance(), &Library::moveBookmark);
    addToolBarBreak();
    addToolBar(m_bookmarksBar);
    connect(Library::instance(), &Library::bookmarksChanged, this, &BrowserWindow::fillBookmarksBar);
    fillBookmarksBar();
}

void BrowserWindow::fillBookmarksBar()
{
    m_bookmarksBar->clear();
    const QList<Library::Entry> bookmarks = Library::instance()->bookmarks(); // oldest on the left, as in Brave
    const QIcon fallback = LineIcons::icon(LineIcons::Kind::Globe);
    const QFontMetrics fm(m_bookmarksBar->font());
    for (const Library::Entry &b : bookmarks) {
        const QIcon stored = Library::iconFromData(b.icon); // the one it got when imported or saved
        QAction *a = m_bookmarksBar->addAction(stored.isNull() ? fallback : stored,
                                               fm.elidedText(b.title, Qt::ElideRight, 150));
        a->setData(b.url);
        a->setToolTip(b.title + QLatin1Char('\n') + b.url.toDisplayString());
        connect(a, &QAction::triggered, this, [this, url = b.url] {
            WebView *v = currentView();
            v ? v->load(url) : void(newTab(true, url));
        });
    }
    m_bookmarksBar->setVisible(!bookmarks.isEmpty() && !isFullScreen());
    loadBookmarkIcons();
}

void BrowserWindow::loadBookmarkIcons()
{
    // Site icons come from CID's icon cache (no network), kept by the normal profile.
    WebProfile *icons = existingPersistentProfile();
    if (!icons)
        return;
    for (QAction *a : m_bookmarksBar->actions()) {
        const QIcon icon = icons->iconForPage(a->data().toUrl());
        if (!icon.isNull())
            a->setIcon(icon);
    }
}

void BrowserWindow::updateStar()
{
    WebView *view = currentView();
    const QUrl url = view ? view->url() : QUrl();
    const bool recordable = Library::isRecordable(url);
    m_star->setVisible(recordable);
    if (!recordable)
        return;
    const bool saved = Library::instance()->isBookmarked(url);
    m_star->setIcon(starIcon(saved));
    m_star->setToolTip(saved ? tr("Quitar de marcadores (Ctrl+D)") : tr("Añadir a marcadores (Ctrl+D)"));
}

void BrowserWindow::toggleBookmark()
{
    WebView *view = currentView();
    if (!view || !Library::isRecordable(view->url()))
        return;
    Library *library = Library::instance();
    if (library->isBookmarked(view->url())) {
        library->removeBookmark(view->url());
        showStatus(tr("Quitado de marcadores"), 1500);
    } else {
        library->addBookmark(view->url(), view->title(), view->icon());
        showStatus(tr("Añadido a marcadores"), 1500);
    }
}

void BrowserWindow::openInternal(const QUrl &url)
{
    // Internal page in a tab, as in Brave. If one is already open, it is reused.
    for (int i = 0; i < tabCount(); ++i)
        if (StartPage::isLibraryPage(viewAt(i)->url())) {
            m_tabBar->setCurrentIndex(i);
            if (viewAt(i)->url() != url)
                viewAt(i)->load(url);
            return;
        }
    // An unused new tab (the start page) is reused.
    WebView *view = currentView();
    if (view && StartPage::isStartPage(view->url()) && !view->canGoBack())
        view->load(url);
    else
        newTab(true, url);
}

void BrowserWindow::updateShield()
{
    const AdBlock *adblock = AdBlock::instance();
    const bool on = adblock->isEnabled();
    m_shield->setIcon(shieldIcon(on));
    m_shield->setToolTip(on ? tr("Bloqueador de anuncios activado (%1 bloqueados). Clic para desactivar.")
                                  .arg(adblock->blockedCount())
                            : tr("Bloqueador de anuncios desactivado. Clic para activar."));
}

void BrowserWindow::updateTranslate()
{
    WebView *view = currentView();
    PageTranslator *t = view ? view->translator() : nullptr;
    const bool visible = t && t->canTranslate() && TranslateService::instance()->isEnabled();
    m_translate->setVisible(visible);
    if (!visible)
        return;
    const bool translated = t->state() == PageTranslator::State::Translated
                            || t->state() == PageTranslator::State::Translating;
    m_translate->setIcon(TranslatePopup::icon(translated));
    m_translate->setToolTip(translated ? tr("Página traducida al %1. Clic para ver el original o cambiar de idioma.")
                                             .arg(TranslateService::languageName(t->translatedTo()))
                                       : tr("Traducir esta página"));
}

void BrowserWindow::showTranslate()
{
    QWidget *anchor = nullptr;
    for (QToolButton *b : m_urlBar->findChildren<QToolButton *>())
        if (b->defaultAction() == m_translate)
            anchor = b;
    if (!anchor || closeBubble(anchor))
        return;
    WebView *view = currentView();
    if (!view)
        return;
    showBubble(new TranslatePopup(this, anchor, view->translator()));
}

void BrowserWindow::offerTranslate(WebView *view)
{
    // Page in another language: open the bubble, as in Brave. Once per site and without
    // getting in the way (not with another menu open nor while typing in the bar).
    const QString host = view->url().host();
    if (view != currentView() || !isActiveWindow() || m_urlBar->hasFocus() || m_offeredHosts.contains(host)
        || (m_bubble && m_bubble->isVisible()))
        return;
    m_offeredHosts.insert(host);
    showTranslate();
}

void BrowserWindow::fillExtensionBar()
{
    QLayout *layout = m_extensionBar->layout();
    while (QLayoutItem *item = layout->takeAt(0)) {
        if (QWidget *w = item->widget()) {
            if (m_bubble && m_bubble->anchor() == w)
                m_bubble->close();
            w->deleteLater();
        }
        delete item;
    }
    for (const Extensions::Item &item : Extensions::instance()->items()) {
        if (!item.enabled)
            continue;
        QIcon icon = Extensions::icon(item);
        if (icon.isNull())
            icon = LineIcons::icon(LineIcons::Kind::Puzzle);
        QToolButton *button = toolButton(icon, item.name);
        button->setParent(m_extensionBar);
        connect(button, &QToolButton::clicked, this, [this, id = item.id, button] { showExtension(id, button); });
        layout->addWidget(button);
    }
    m_extensionBar->setVisible(layout->count() > 0);
}

void BrowserWindow::showExtension(const QString &id, QWidget *anchor)
{
    if (closeBubble(anchor))
        return;
    const Extensions::Item item = Extensions::instance()->item(id);
    if (item.id.isEmpty())
        return;
    WebView *view = currentView();
    if (item.popup.isValid() && view) {
        // The popup acts on this tab: it needs the id extensions know it by.
        QPointer<QWidget> button = anchor;
        view->windowId([this, button, url = item.popup](int windowId) {
            if (button && isVisible())
                showBubble(new ExtensionPopup(this, button, url, windowId));
        });
        return;
    }
    // No popup (it acts when clicked, which only Chrome's own toolbar can do): its
    // name, its options and the management page.
    auto *menu = new MenuBubble(this, anchor, 280);
    menu->addCaption(item.name);
    if (item.options.isValid())
        menu->addItem({}, tr("Opciones"), [this, url = item.options] { newTab(true, url); });
    menu->addItem({}, tr("Gestionar extensión"), [this, id] { newTab(true, Extensions::manageUrl(id)); });
    showBubble(menu);
}

BrowserWindow *BrowserWindow::targetWindow(bool normalOnly)
{
    // The active window, or else the first one; with normalOnly, never an incognito one.
    auto *active = qobject_cast<BrowserWindow *>(QApplication::activeWindow());
    if (active && !(normalOnly && active->m_private))
        return active;
    for (BrowserWindow *window : all())
        if (!(normalOnly && window->m_private))
            return window;
    return nullptr;
}

void BrowserWindow::openInNewTab(const QUrl &url)
{
    BrowserWindow *target = targetWindow(true);
    if (!target) {
        target = new BrowserWindow();
        target->show();
    }
    target->newTab(true, url);
    target->activateWindow();
}

void BrowserWindow::updateTitle()
{
    WebView *view = currentView();
    QString title = view && !view->title().isEmpty() ? view->title() + QStringLiteral(" — CID")
                                                     : QStringLiteral("CID");
    if (m_private)
        title += tr(" (incógnito)");
    setWindowTitle(title);
}

bool BrowserWindow::closeBubble(QWidget *anchor)
{
    // Closes the open menu; true if it was this button's (its second click only closes).
    if (!m_bubble || !m_bubble->isVisible())
        return false;
    const bool same = m_bubble->anchor() == anchor;
    m_bubble->close();
    return same;
}

void BrowserWindow::showBubble(Bubble *bubble)
{
    m_bubble = bubble;
    bubble->popup();
}

void BrowserWindow::showMainMenu(QWidget *anchor)
{
    if (closeBubble(anchor))
        return;
    auto *menu = new MenuBubble(this, anchor, 340);
    menu->addItem(LineIcons::icon(LineIcons::Kind::History), tr("Historial"),
                  [this] { openInternal(StartPage::historyUrl()); }, tr("Ctrl+H"));
    menu->addItem(LineIcons::icon(LineIcons::Kind::Download),
                  tr("Descargas"), [this] { openInternal(StartPage::downloadsUrl()); }, tr("Ctrl+J"));
    menu->addItem(LineIcons::icon(LineIcons::Kind::Bookmarks), tr("Marcadores"),
                  [this] { openInternal(StartPage::bookmarksUrl()); }, tr("Ctrl+Mayús+O"));
    menu->addItem(LineIcons::icon(LineIcons::Kind::Key),
                  tr("Contraseñas"), [this] { openInternal(StartPage::passwordsUrl()); });
    menu->addItem(LineIcons::icon(LineIcons::Kind::Puzzle),
                  tr("Extensiones"), [this] { openInternal(StartPage::extensionsUrl()); });
    menu->addItem(LineIcons::icon(LineIcons::Kind::Settings),
                  tr("Configuración"), [this] { openInternal(StartPage::settingsUrl()); });
    menu->addSeparator();
    menu->addItem(LineIcons::icon(LineIcons::Kind::Code),
                  tr("Ver código fuente"), [this] { viewSource(currentView()); }, tr("Ctrl+U"));
    menu->addSeparator();
    menu->addItem(LineIcons::icon(LineIcons::Kind::Incognito),
                  tr("Nueva ventana de incógnito"), [] { openWindow(true); }, tr("Ctrl+Mayús+N"));
    showBubble(menu);
}

void BrowserWindow::showTabMenu(QWidget *anchor)
{
    if (closeBubble(anchor))
        return;
    auto *menu = new MenuBubble(this, anchor, 320);
    menu->addCaption(tr("Pestañas abiertas"));
    for (int i = 0; i < tabCount(); ++i) {
        QPointer<WebView> view = viewAt(i);
        menu->addItem(m_tabBar->tabIcon(i), m_tabBar->tabText(i), [this, view] {
            for (int t = 0; t < tabCount(); ++t)
                if (viewAt(t) == view)
                    m_tabBar->setCurrentIndex(t);
        }, {}, i == m_tabBar->currentIndex());
    }
    showBubble(menu);
}

QList<Download *> BrowserWindow::visibleDownloads() const
{
    // An incognito window without a profile yet has downloaded nothing.
    if (m_private && !m_profile)
        return {};
    return Downloads::instance()->visibleTo(m_private ? m_profile : nullptr);
}

void BrowserWindow::showDownloadsMenu(bool toggle)
{
    if (qobject_cast<DownloadsBubble *>(m_bubble.data())) {
        if (toggle)
            m_bubble->close();
        return; // already open: it follows the list by itself
    }
    if (m_bubble)
        m_bubble->close();
    if (!m_downloadsButton->isVisible())
        return; // full screen: no toolbar to point at
    m_downloadsButton->markSeen();
    auto *bubble = new DownloadsBubble(this, m_downloadsButton, [this] { return visibleDownloads(); },
                                       [this](const QUrl &url) { startDownload(m_private ? m_profile : nullptr, url); });
    connect(bubble, &QObject::destroyed, m_downloadsButton, &DownloadsButton::markSeen);
    connect(bubble, &DownloadsBubble::showAllRequested, this, [this] { openInternal(StartPage::downloadsUrl()); });
    showBubble(bubble);
}

void BrowserWindow::downloadStarted(Download *download, WebView *emptyTab)
{
    if (const int index = emptyTab ? indexOf(emptyTab) : -1; index >= 0) {
        if (tabCount() > 1 && download && !download->isFinished()) {
            // Out of sight, but alive until the download ends: in CEF a download belongs to
            // the browser it started in, and closing that browser stops it.
            WebView *view = detachView(index);
            view->setParent(this);
            view->hide();
            connect(download, &Download::finished, view, &QObject::deleteLater);
            connect(download, &QObject::destroyed, view, &QObject::deleteLater);
            scheduleSessionSave();
        } else if (tabCount() > 1) {
            closeTab(index);
        } else {
            emptyTab->load(StartPage::url(m_private));
        }
    }
    if (!download) // "Save as" was cancelled: only the empty tab had to go
        return;
    // Not over cid:descargas, which already shows it.
    if (WebView *view = currentView(); view && view->url() == StartPage::downloadsUrl())
        return;
    showDownloadsMenu(false);
}

void BrowserWindow::startDownload(WebProfile *profile, const QUrl &url)
{
    const bool incognito = profile && profile->isOffTheRecord();
    // A window of that profile, the active one first: Chromium downloads from one of its tabs.
    QList<BrowserWindow *> windows = all();
    if (BrowserWindow *active = targetWindow(false); active && windows.removeOne(active))
        windows.prepend(active);
    for (BrowserWindow *window : windows) {
        if (window->m_private != incognito || (incognito && window->m_profile != profile))
            continue;
        QList<WebView *> views{window->currentView()};
        for (int i = 0; i < window->tabCount(); ++i)
            views.append(window->viewAt(i));
        for (WebView *view : views) {
            if (view && view->browser()) {
                view->browser()->GetHost()->StartDownload(toCef(url.toString()));
                return;
            }
        }
    }
}

void BrowserWindow::setFullScreenMode(bool on)
{
    if (on == isFullScreen())
        return;
    m_titleBar->setVisible(!on);
    m_toolbar->setVisible(!on);
    m_bookmarksBar->setVisible(!on && !m_bookmarksBar->actions().isEmpty());
    m_exitFullScreen->setEnabled(on);
    // Only the full-screen flag is set or cleared: that way the system remembers whether the
    // window was maximized. Requesting "maximize" right on exit doesn't work on Wayland
    // (KWin left it as a normal window, sometimes off-screen).
    setWindowState(on ? windowState() | Qt::WindowFullScreen : windowState() & ~Qt::WindowFullScreen);
}

void BrowserWindow::handlePermission(const PermissionRequest &request)
{
    using T = PermissionRequest::Type;
    QString what;
    switch (request.type) {
    case T::Microphone: what = tr("usar el micrófono"); break;
    case T::Camera: what = tr("usar la cámara"); break;
    case T::CameraAndMicrophone: what = tr("usar la cámara y el micrófono"); break;
    case T::Screen: what = tr("compartir tu pantalla"); break;
    case T::Geolocation: what = tr("conocer tu ubicación"); break;
    case T::Clipboard: what = tr("acceder al portapapeles"); break;
    case T::PointerLock: what = tr("capturar el ratón"); break;
    default:
        // Notifications, local fonts, etc.: denied without asking.
        request.answer(false);
        return;
    }
    const auto answer = QMessageBox::question(
        this, tr("Permiso solicitado"),
        tr("%1 quiere %2. ¿Permitirlo?").arg(request.origin.host(), what));
    request.answer(answer == QMessageBox::Yes);
}

void BrowserWindow::suspendIdleTabs()
{
    using L = WebView::Lifecycle;
    for (int i = 0; i < tabCount(); ++i) {
        if (i == m_tabBar->currentIndex())
            continue;
        QPointer<WebView> view = viewAt(i);
        // Still loading: freezing would stop the load half way. Not loaded yet (or
        // discarded): it costs nothing.
        if (view->isLoading() || view->isDeferred())
            continue;
        const qint64 idle = view->idleMs();
        const bool discard = idle >= kDiscardAfterMs && view->lifecycle() != L::Discarded;
        const bool freeze = !discard && idle >= kFreezeAfterMs && view->lifecycle() == L::Active;
        if (!discard && !freeze)
            continue;
        // Playing sound or video, using the camera, with devtools: leave alone.
        view->checkBusy([this, view, discard](bool busy) {
            if (!view || busy || view == currentView())
                return;
            view->setLifecycle(discard ? L::Discarded : L::Frozen);
        });
    }
}

void BrowserWindow::find()
{
    bool ok = false;
    const QString text = QInputDialog::getText(this, tr("Buscar en la página"), tr("Texto:"),
                                               QLineEdit::Normal, m_lastFind, &ok);
    if (!ok)
        return;
    m_lastFind = text;
    findNext();
}

void BrowserWindow::findNext()
{
    if (auto *v = currentView())
        v->findText(m_lastFind);
}

void BrowserWindow::zoomBy(qreal delta)
{
    if (auto *v = currentView())
        v->setZoomFactor(qBound(0.25, v->zoomFactor() + delta, 5.0));
}

namespace {
std::optional<QStringList> g_restartArgs;

// ---- Session: the tabs of the normal windows, reopened at the next start ----

const QString kSessionWindows = QStringLiteral("session/windows"); // JSON, see sessionEntry()
const QString kSessionTabs = QStringLiteral("session/tabs");       // before 0.1.1: one window
const QString kSessionCurrent = QStringLiteral("session/current");

bool worthRestoring(const QUrl &url)
{
    return url.isValid() && !isBlankPage(url);
}
}

QJsonObject BrowserWindow::sessionEntry() const
{
    QJsonArray tabs;
    int current = 0;
    for (int i = 0; i < tabCount(); ++i) {
        const QUrl url = viewAt(i)->targetUrl();
        if (!worthRestoring(url))
            continue;
        if (i == m_tabBar->currentIndex())
            current = int(tabs.size());
        tabs.append(url.toString());
    }
    return {{QStringLiteral("tabs"), tabs},
            {QStringLiteral("current"), current},
            {QStringLiteral("geometry"), QString::fromLatin1(saveGeometry().toBase64())}};
}

void BrowserWindow::saveSession(const BrowserWindow *last)
{
    // The window in front goes first: it is the one CID opens with.
    QList<const BrowserWindow *> windows;
    for (const BrowserWindow *window : all())
        if (window != last && window->inSession())
            windows << window;
    const auto front = std::find_if(windows.begin(), windows.end(),
                                    [](const BrowserWindow *w) { return w == QApplication::activeWindow(); });
    if (last)
        windows.prepend(last);
    else if (front != windows.end())
        std::rotate(windows.begin(), front, front + 1);
    QJsonArray entries;
    for (const BrowserWindow *window : windows) {
        const QJsonObject entry = window->sessionEntry();
        if (!entry.value(QStringLiteral("tabs")).toArray().isEmpty())
            entries.append(entry);
    }
    for (const QJsonValue &closed : g_closedWindows)
        entries.append(closed);
    QSettings settings = appSettings();
    settings.setValue(kSessionWindows, QString::fromUtf8(QJsonDocument(entries).toJson(QJsonDocument::Compact)));
    settings.remove(kSessionTabs);
    settings.remove(kSessionCurrent);
}

void BrowserWindow::scheduleSessionSave()
{
    if (m_private || g_sessionClosed)
        return;
    static QTimer *timer = [] {
        auto *t = new QTimer(qApp);
        t->setSingleShot(true);
        t->setInterval(1500);
        QObject::connect(t, &QTimer::timeout, qApp, [] {
            if (g_sessionClosed)
                return;
            g_closedWindows = {}; // those windows were closed on their own, not on quitting
            saveSession();
        });
        return t;
    }();
    timer->start();
}

QList<BrowserWindow::SessionWindow> BrowserWindow::savedSession()
{
    const QSettings settings = appSettings();
    QList<SessionWindow> windows;
    if (!settings.contains(kSessionWindows)) { // saved by an earlier CID
        SessionWindow window;
        for (const QString &url : settings.value(kSessionTabs).toStringList())
            window.tabs << QUrl(url);
        window.current = settings.value(kSessionCurrent).toInt();
        windows << window;
    } else {
        const QJsonArray entries = QJsonDocument::fromJson(settings.value(kSessionWindows).toString().toUtf8()).array();
        for (const QJsonValue &value : entries) {
            const QJsonObject entry = value.toObject();
            SessionWindow window;
            for (const QJsonValue &url : entry.value(QStringLiteral("tabs")).toArray())
                window.tabs << QUrl(url.toString());
            window.current = entry.value(QStringLiteral("current")).toInt();
            window.geometry = QByteArray::fromBase64(entry.value(QStringLiteral("geometry")).toString().toLatin1());
            windows << window;
        }
    }
    windows.removeIf([](const SessionWindow &w) { return w.tabs.isEmpty(); });
    for (SessionWindow &window : windows)
        window.current = qBound(0, window.current, int(window.tabs.size()) - 1);
    return windows;
}

void BrowserWindow::restoreTabs(const SessionWindow &saved, bool focus)
{
    for (qsizetype i = 0; i < saved.tabs.size(); ++i)
        newTab(focus && i == saved.current, saved.tabs.at(i));
}

void BrowserWindow::restoreWindows(const QList<SessionWindow> &windows)
{
    for (const SessionWindow &saved : windows) {
        auto *window = new BrowserWindow(false);
        if (!saved.geometry.isEmpty())
            window->restoreGeometry(saved.geometry);
        window->restoreTabs(saved, true);
        window->show();
    }
}

void BrowserWindow::closeEvent(QCloseEvent *event)
{
    QMainWindow::closeEvent(event);
    if (!event->isAccepted())
        return;
    // Closing the window destroys its native window right after this, and Chromium's
    // windows inside it along, while the GPU process still draws into them (a playing
    // video): it lost its context, restarted, and the new one crashed on the missing
    // windows. They wait in the parking window until their browsers close.
    for (WebView *view : findChildren<WebView *>())
        view->parkForClose();
    if (m_private || g_sessionClosed)
        return;
    const QList<BrowserWindow *> windows = all();
    if (std::any_of(windows.begin(), windows.end(), [this](BrowserWindow *w) { return w != this && w->inSession(); })) {
        const QJsonObject entry = sessionEntry();
        if (!entry.value(QStringLiteral("tabs")).toArray().isEmpty())
            g_closedWindows.append(entry);
        scheduleSessionSave();
    } else {
        saveSession(this);
        g_sessionClosed = true;
    }
}

const QStringList *BrowserWindow::restartArgs()
{
    return g_restartArgs ? &*g_restartArgs : nullptr;
}

void BrowserWindow::restart()
{
    // The new CID is launched in main() once this one has released the profile (if it started
    // earlier, Chromium would find it locked). It reopens the tabs from the saved session.
    g_restartArgs = QStringList();
    QTimer::singleShot(0, qApp, [] {
        QApplication::closeAllWindows();
        QApplication::quit();
    });
}

QUrl BrowserWindow::urlFromInput(const QString &input)
{
    const QString text = input.trimmed();
    if (text.isEmpty())
        return {};

    static const char *const schemes[] = {"about:", "file:", "data:", "view-source:", "chrome:", "cid:"};
    bool hasScheme = text.contains(QLatin1String("://"));
    for (const char *s : schemes)
        hasScheme = hasScheme || text.startsWith(QLatin1String(s));

    const bool looksLikeHost = !text.contains(QLatin1Char(' '))
        && (text.contains(QLatin1Char('.')) || text.startsWith(QLatin1String("localhost")));

    if (hasScheme || looksLikeHost) {
        const QUrl url = QUrl::fromUserInput(text);
        if (url.isValid())
            return url;
    }

    return SearchEngine::searchUrl(text);
}

void BrowserWindow::notify(const QString &message)
{
    if (BrowserWindow *target = targetWindow(false))
        target->showStatus(message, 6000);
}
