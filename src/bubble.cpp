#include "bubble.h"

#include <QApplication>
#include <QFrame>
#include <QHBoxLayout>
#include <QIcon>
#include <QKeyEvent>
#include <QLabel>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>

namespace {
constexpr int kArrowW = 18;
constexpr int kArrowH = 9;
constexpr int kRadius = 10;
constexpr int kArrowInset = 34; // from the tip to the bubble's nearest edge
constexpr int kMargin = 6;      // minimum gap to the window edges
} // namespace

const QColor Bubble::accent(0xef, 0x3b, 0x14);
const QColor Bubble::error(0xe8, 0x11, 0x23);

QColor Bubble::background(const QPalette &palette)
{
    // Slightly lighter than the bar (dark theme) or white (light theme): stands out from what's below.
    const QColor window = palette.color(QPalette::Window);
    return window.lightness() < 128 ? window.lighter(135) : QColor(Qt::white);
}

QString Bubble::rowStyle()
{
    return QStringLiteral("QPushButton{text-align:left; padding:5px 8px; border:none; border-radius:6px;}"
                          "QPushButton:hover{background:rgba(128,128,128,0.18);}"
                          "QPushButton:disabled{color:rgba(150,150,150,0.6);}");
}

QLabel *Bubble::statusLabel(const QString &text, Tone tone, QWidget *parent)
{
    QLabel *label = smallLabel(text, parent);
    const QString color = tone == Tone::Accent ? accent.name()
                          : tone == Tone::Error ? error.name()
                                                : QStringLiteral("palette(placeholder-text)");
    label->setStyleSheet(QStringLiteral("color:%1;").arg(color));
    return label;
}

QLabel *Bubble::smallLabel(const QString &text, QWidget *parent)
{
    auto *label = new QLabel(text, parent);
    QFont f = label->font();
    f.setPointSizeF(f.pointSizeF() * 0.9);
    label->setFont(f);
    label->setWordWrap(true);
    return label;
}

QFrame *Bubble::separator(QWidget *parent, const QString &extraStyle)
{
    auto *line = new QFrame(parent);
    line->setFrameShape(QFrame::HLine);
    line->setStyleSheet(QStringLiteral("color:rgba(128,128,128,0.35);") + extraStyle);
    return line;
}

QLabel *Bubble::checkMark(QWidget *parent)
{
    auto *check = new QLabel(QStringLiteral("✓"), parent);
    check->setAttribute(Qt::WA_TransparentForMouseEvents);
    check->setStyleSheet(QStringLiteral("color:%1; font-weight:bold;").arg(accent.name()));
    return check;
}

Bubble::Bubble(QWidget *window, QWidget *anchor, int width)
    : QWidget(window)
    , m_anchor(anchor)
    , m_width(width)
{
    setAttribute(Qt::WA_DeleteOnClose);
    // A native window of its own: the page below is Chromium's native window, which
    // would otherwise cover it.
    setAttribute(Qt::WA_NativeWindow);
    setAttribute(Qt::WA_DontCreateNativeAncestors);
    hide();
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(1, kArrowH + 1, 1, 1);
    // Computed content size: with a fixed width, long texts know their height.
    layout->setSizeConstraint(QLayout::SetFixedSize);
}

QWidget *Bubble::newContent()
{
    if (m_content) {
        m_content->hide();
        layout()->removeWidget(m_content);
        m_content->deleteLater();
    }
    m_content = new QWidget(this);
    m_content->setFixedWidth(m_width - 2);
    layout()->addWidget(m_content);
    return m_content;
}

void Bubble::setBubbleWidth(int width)
{
    m_width = width;
    if (m_content)
        m_content->setFixedWidth(width - 2);
    place();
}

void Bubble::popup()
{
    place();
    show();
    raise();
    qApp->installEventFilter(this); // click outside or Esc: close
}

void Bubble::place()
{
    if (!m_anchor)
        return;
    // Content rebuilt while the bubble is visible: Qt would show the new widgets a
    // moment later and, meanwhile, the bubble would paint with no size.
    if (isVisible() && m_content) {
        m_content->show();
        for (QWidget *w : m_content->findChildren<QWidget *>())
            if (!w->testAttribute(Qt::WA_WState_ExplicitShowHide))
                w->show();
    }
    // Wrapped labels: the layout's size hint guesses their width and falls short of
    // lines (the bubble got cut off at the bottom). The real width is known: ask the
    // content for its height at that width.
    if (m_content && m_content->hasHeightForWidth())
        m_content->setFixedHeight(m_content->heightForWidth(m_width - 2));
    layout()->activate(); // while hidden it hasn't computed its size yet
    resize(m_width, sizeHint().height());
    // Downward and toward the window center: on a right-side button it grows to
    // the left and vice versa. The tip points at the button; never leaves the window.
    QWidget *window = parentWidget();
    const QPoint tip = m_anchor->mapTo(window, QPoint(m_anchor->width() / 2, m_anchor->height()));
    const int wanted = tip.x() > window->width() / 2 ? tip.x() + kArrowInset - m_width : tip.x() - kArrowInset;
    const int x = std::max(kMargin, std::min(wanted, window->width() - m_width - kMargin));
    m_arrowX = tip.x() - x;
    move(x, tip.y() + 2);
    update();
}

bool Bubble::eventFilter(QObject *watched, QEvent *event)
{
    switch (event->type()) {
    case QEvent::MouseButtonPress: {
        // Outside the bubble it closes; on its button the button decides (open or close).
        auto *w = qobject_cast<QWidget *>(watched);
        if (w && w->isWindow() && w != parentWidget())
            break; // another window (file picker, context menu…)
        if (w && !isAncestorOf(w) && w != this && w != m_anchor)
            close();
        break;
    }
    case QEvent::KeyPress:
        if (static_cast<QKeyEvent *>(event)->key() == Qt::Key_Escape) {
            close();
            return true;
        }
        break;
    case QEvent::Resize:
        if (watched == parentWidget())
            place();
        break;
    case QEvent::WindowDeactivate:
        if (watched == parentWidget())
            close();
        break;
    default:
        break;
    }
    return false;
}

void Bubble::paintEvent(QPaintEvent *)
{
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    const QRectF body = QRectF(rect()).adjusted(0.5, kArrowH + 0.5, -0.5, -0.5);
    QPainterPath path;
    path.addRoundedRect(body, kRadius, kRadius);
    const qreal ax = std::max<qreal>(kRadius + kArrowW / 2.0, std::min<qreal>(m_arrowX, width() - kRadius - kArrowW / 2.0));
    QPainterPath arrow;
    arrow.moveTo(ax - kArrowW / 2.0, body.top() + 1);
    arrow.lineTo(ax, 0.5);
    arrow.lineTo(ax + kArrowW / 2.0, body.top() + 1);
    arrow.closeSubpath();
    p.setBrush(background(palette()));
    p.setPen(QPen(QColor(128, 128, 128, 140), 1));
    p.drawPath(path.united(arrow));
}

// ---- MenuBubble ----

MenuBubble::MenuBubble(QWidget *window, QWidget *anchor, int width)
    : Bubble(window, anchor, width)
{
    m_box = new QVBoxLayout(newContent());
    m_box->setContentsMargins(6, 6, 6, 6);
    m_box->setSpacing(1);
}

void MenuBubble::addItem(const QIcon &icon, const QString &text, std::function<void()> fn, const QString &hint,
                         bool current, bool enabled)
{
    auto *row = new QPushButton(m_box->parentWidget());
    row->setStyleSheet(rowStyle() + (current ? QStringLiteral("QPushButton{font-weight:bold;}") : QString()));
    row->setIcon(icon);
    row->setIconSize(QSize(16, 16));
    row->setEnabled(enabled);
    row->setCursor(enabled ? Qt::PointingHandCursor : Qt::ArrowCursor);
    row->setFocusPolicy(Qt::NoFocus);

    // Text on the left and, on the right, the shortcut or the ✓ of the current option.
    auto *inner = new QHBoxLayout(row);
    inner->setContentsMargins(icon.isNull() ? 10 : 34, 0, 10, 0);
    auto *label = new QLabel(row);
    label->setAttribute(Qt::WA_TransparentForMouseEvents);
    inner->addWidget(label, 1);
    QLabel *side = nullptr;
    if (current) {
        side = checkMark(row);
    } else if (!hint.isEmpty()) {
        side = new QLabel(hint, row);
        side->setAttribute(Qt::WA_TransparentForMouseEvents);
        side->setStyleSheet(QStringLiteral("color:rgba(150,150,150,0.9);"));
    }
    if (side)
        inner->addWidget(side);
    const int sideWidth = side ? label->fontMetrics().horizontalAdvance(side->text()) + 12 : 0;
    const int room = bubbleWidth() - 2 - 12 - (icon.isNull() ? 20 : 44) - sideWidth;
    label->setText(label->fontMetrics().elidedText(text, Qt::ElideRight, room));
    label->setToolTip(text);
    if (!enabled)
        label->setStyleSheet(QStringLiteral("color:rgba(150,150,150,0.6);"));
    if (current) {
        QFont f = label->font();
        f.setBold(true);
        label->setFont(f);
    }
    row->setAccessibleName(text);
    row->setMinimumHeight(30);

    connect(row, &QPushButton::clicked, this, [this, fn] {
        close();
        if (fn)
            QTimer::singleShot(0, qApp, fn); // after closing (may open dialogs)
    });
    m_box->addWidget(row);
}

void MenuBubble::addSeparator()
{
    m_box->addWidget(separator(m_box->parentWidget(), QStringLiteral(" margin:4px 6px;")));
}

void MenuBubble::addCaption(const QString &text)
{
    auto *label = new QLabel(text, m_box->parentWidget());
    label->setStyleSheet(QStringLiteral("color:rgba(150,150,150,0.9); padding:4px 10px 2px 10px;"));
    QFont f = label->font();
    f.setPointSizeF(f.pointSizeF() * 0.9);
    label->setFont(f);
    m_box->addWidget(label);
}
