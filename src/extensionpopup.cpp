#include "extensionpopup.h"
#include "browserwindow.h"
#include "extensions.h"
#include "profile.h"
#include "webview.h"

#include <QVBoxLayout>

namespace {

constexpr int kMargin = 6;
const QSize kMinSize(25, 25);
const QSize kMaxSize(800, 600);
const QSize kStartSize(360, 200);

// The size the page asks for: its width without wrapping (max-content), and its height
// at that width. Measured in CID's world, putting the page's own style back.
constexpr char kMeasure[] = R"JS(
(() => {
  const html = document.documentElement;
  if (!html || !document.body) return null;
  const saved = html.getAttribute('style');
  html.style.width = 'max-content';
  const w = Math.ceil(html.getBoundingClientRect().width);
  html.style.width = Math.min(Math.max(w, 25), 800) + 'px';
  html.style.height = 'auto';
  const h = Math.ceil(Math.max(html.getBoundingClientRect().height, document.body.scrollHeight));
  saved === null ? html.removeAttribute('style') : html.setAttribute('style', saved);
  return [w, h];
})()
)JS";

} // namespace

ExtensionPopup::ExtensionPopup(BrowserWindow *window, QWidget *anchor, const QUrl &url, int windowId)
    : Bubble(window, anchor, kStartSize.width() + 2 * kMargin + 2)
{
    auto *box = new QVBoxLayout(newContent());
    box->setContentsMargins(kMargin, kMargin, kMargin, kMargin);
    m_view = new WebView(persistentProfile(), window);
    // Alloy style: to Chromium a Chrome-style page is a window, and giving it the focus
    // would make it the extension's "current window" instead of the tab. Extension pages
    // have their APIs in either style.
    m_view->setAlloyStyle();
    m_view->setAutoResize(kMinSize, kMaxSize);
    // The blank page a view starts with has a size too: only the popup's counts.
    connect(m_view, &WebView::autoResized, this, [this, url](const QSize &size) {
        if (m_view->url().scheme() != url.scheme())
            return;
        m_autoResized = true;
        m_fit.stop();
        resizeTo(size);
    });
    m_view->addScript({QStringLiteral("cid-extension-compat"), Extensions::compatScript(windowId)});
    m_view->setFixedSize(kStartSize);
    box->addWidget(m_view);
    connect(m_view, &WebView::windowCloseRequested, this, &QWidget::close);
    // Often in the first moments (the page builds itself), now and then afterwards.
    m_fit.setInterval(150);
    connect(&m_fit, &QTimer::timeout, this, [this, ticks = 0]() mutable {
        fit();
        if (++ticks == 20)
            m_fit.setInterval(1000);
    });
    connect(m_view, &WebView::loadFinished, this, [this] { m_fit.start(); fit(); });
    m_view->load(url);
    m_view->setFocus();
}

void ExtensionPopup::fit()
{
    if (m_autoResized)
        return;
    QPointer<ExtensionPopup> self = this;
    m_view->runJavaScript(QString::fromLatin1(kMeasure), true, [self](const QVariant &result) {
        const QVariantList size = result.toList();
        if (!self || self->m_autoResized || size.size() != 2)
            return;
        self->resizeTo(QSize(size.at(0).toInt(), size.at(1).toInt()));
    });
}

void ExtensionPopup::resizeTo(QSize size)
{
    size = size.expandedTo(kMinSize).boundedTo(kMaxSize);
    if (size == m_view->size())
        return;
    m_view->setFixedSize(size);
    setBubbleWidth(size.width() + 2 * kMargin + 2);
}
