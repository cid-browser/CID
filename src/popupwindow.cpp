#include "popupwindow.h"
#include "browserwindow.h"
#include "lineicons.h"
#include "webview.h"

#include <QHBoxLayout>
#include <QLabel>
#include <QScreen>
#include <QVBoxLayout>

namespace {

const QSize kDefaultSize(500, 640); // when the page gives no size
const QSize kMinSize(260, 200);
constexpr int kBarHeight = 28;
constexpr int kIconSize = 14;

} // namespace

PopupWindow::PopupWindow(BrowserWindow *opener, WebProfile *profile, const QSize &requested)
    : QWidget(opener, Qt::Dialog) // above the window it came from (transient for it), and closed with it
    , m_view(new WebView(profile, opener)) // tabs it opens go to the window it came from
    , m_site(new QLabel)
{
    setAttribute(Qt::WA_DeleteOnClose);

    // The site, always in sight: who is asking for the password.
    auto *bar = new QWidget;
    bar->setFixedHeight(kBarHeight);
    auto *barLayout = new QHBoxLayout(bar);
    barLayout->setContentsMargins(10, 0, 10, 0);
    barLayout->setSpacing(6);
    auto *lock = new QLabel;
    lock->setPixmap(LineIcons::icon(LineIcons::Kind::Lock).pixmap(kIconSize, kIconSize));
    barLayout->addWidget(lock);
    m_site->setTextInteractionFlags(Qt::TextSelectableByMouse);
    barLayout->addWidget(m_site, 1);

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    layout->addWidget(bar);
    layout->addWidget(m_view, 1);

    connect(m_view, &WebView::urlChanged, this, [this, lock](const QUrl &url) {
        lock->setVisible(url.scheme() == QLatin1String("https"));
        showSite();
    });
    connect(m_view, &WebView::titleChanged, this, &PopupWindow::showSite);
    connect(m_view, &WebView::windowCloseRequested, this, &QWidget::close);

    // The size the page asked for (that of its contents), within the screen, centred on
    // the window it came from. Not where the page asked: pages work it out from
    // window.screenX/screenY, 0 for CID's pages (each lives inside CID's window), so it
    // stuck to the left edge of the screen.
    QScreen *screen = opener ? opener->screen() : QWidget::screen();
    const QRect available = screen ? screen->availableGeometry() : QRect(0, 0, 1280, 800);
    QSize content(requested.width() > 0 ? requested.width() : kDefaultSize.width(),
                  requested.height() > 0 ? requested.height() : kDefaultSize.height());
    content = content.expandedTo(kMinSize).boundedTo(available.size() - QSize(0, kBarHeight));
    resize(content.width(), content.height() + kBarHeight);
    QRect frame(QPoint(), size());
    frame.moveCenter(opener ? opener->geometry().center() : available.center());
    frame.moveLeft(qBound(available.left(), frame.left(), available.right() - frame.width()));
    frame.moveTop(qBound(available.top(), frame.top(), available.bottom() - frame.height()));
    move(frame.topLeft());

    showSite();
    show(); // its native window must exist now: Chromium creates the page right inside
}

void PopupWindow::showSite()
{
    const QUrl url = m_view->url();
    QString host = url.host();
    if (host.isEmpty())
        host = url.scheme() == QLatin1String("about") ? QString() : url.toString();
    m_site->setText(host);
    const QString title = m_view->title();
    setWindowTitle(title.isEmpty() || title == host ? host : title + QStringLiteral(" — ") + host);
}
