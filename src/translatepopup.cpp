#include "translatepopup.h"
#include "translator.h"

#include <QComboBox>
#include <QHBoxLayout>
#include <QIcon>
#include <QPainterPath>
#include <QLabel>
#include <QPainter>
#include <QPixmap>
#include <QPushButton>
#include <QToolButton>
#include <QVBoxLayout>

#include <cctype>

namespace {

constexpr int kWidth = 320;

// The translate symbol (文A) from Chrome and Brave, as an SVG path on a 24×24 grid.
const char kTranslatePath[] =
    "M12.87 15.07l-2.54-2.51.03-.03c1.74-1.94 2.98-4.17 3.71-6.53H17V4h-7V2H8v2H1v1.99h11.17C11.5 7.92 10.44 9.75 9 "
    "11.35 8.07 10.32 7.3 9.19 6.69 8h-2c.73 1.63 1.73 3.17 2.98 4.56l-5.09 5.02L4 19l5-5 3.11 3.11.76-2.04zM18.5 "
    "10h-2L12 22h2l1.12-3h4.75L21 22h2l-4.5-12zm-2.62 7l1.62-4.33L19.12 17h-3.24z";

// The SVG path commands it uses (M L H V C Z, absolute and relative), drawn with
// QPainter: no need for Qt's SVG plugin, which isn't always installed.
QPainterPath svgPath(const char *d)
{
    QPainterPath path;
    QPointF pos, start;
    char command = 0;
    const char *c = d;
    const auto number = [&c]() {
        while (*c == ' ' || *c == ',')
            ++c;
        // By hand: strtod follows the locale, and in Spanish expects a decimal comma.
        double sign = 1, value = 0, scale = 0;
        if (*c == '-' || *c == '+')
            sign = *c++ == '-' ? -1 : 1;
        for (; std::isdigit(static_cast<unsigned char>(*c)) || (*c == '.' && scale == 0); ++c) {
            if (*c == '.')
                scale = 1;
            else if (scale == 0)
                value = value * 10 + (*c - '0');
            else
                value += (*c - '0') * (scale /= 10);
        }
        return sign * value;
    };
    for (;;) {
        while (*c == ' ' || *c == ',')
            ++c;
        if (!*c)
            break;
        if (std::isalpha(static_cast<unsigned char>(*c)))
            command = *c++;
        const bool rel = std::islower(static_cast<unsigned char>(command));
        const QPointF base = rel ? pos : QPointF();
        switch (std::toupper(static_cast<unsigned char>(command))) {
        case 'M': {
            const double x = number(), y = number();
            pos = base + QPointF(x, y);
            path.moveTo(pos);
            start = pos;
            command = rel ? 'l' : 'L'; // more pairs after M are lines
            break;
        }
        case 'L': {
            const double x = number(), y = number();
            pos = base + QPointF(x, y);
            path.lineTo(pos);
            break;
        }
        case 'H':
            pos.setX((rel ? pos.x() : 0) + number());
            path.lineTo(pos);
            break;
        case 'V':
            pos.setY((rel ? pos.y() : 0) + number());
            path.lineTo(pos);
            break;
        case 'C': {
            const double x1 = number(), y1 = number(), x2 = number(), y2 = number(), x = number(), y = number();
            path.cubicTo(base + QPointF(x1, y1), base + QPointF(x2, y2), base + QPointF(x, y));
            pos = base + QPointF(x, y);
            break;
        }
        case 'Z':
            path.closeSubpath();
            pos = start;
            command = 0;
            break;
        default:
            return path; // not used by this icon
        }
    }
    return path;
}

QIcon makeIcon(const QColor &color)
{
    static const QPainterPath shape = svgPath(kTranslatePath);
    QIcon icon;
    for (int size : {16, 20, 24, 32, 48}) {
        QPixmap pm(size, size);
        pm.fill(Qt::transparent);
        QPainter p(&pm);
        p.setRenderHint(QPainter::Antialiasing);
        p.scale(size / 24.0, size / 24.0);
        p.setPen(Qt::NoPen);
        p.setBrush(color);
        p.drawPath(shape);
        p.end();
        icon.addPixmap(pm);
    }
    return icon;
}

} // namespace

QIcon TranslatePopup::icon(bool active)
{
    static const QIcon on = makeIcon(Bubble::accent);
    static const QIcon off = makeIcon(QColor(160, 160, 160));
    return active ? on : off;
}

TranslatePopup::TranslatePopup(QWidget *window, QWidget *anchor, PageTranslator *translator)
    : Bubble(window, anchor, kWidth)
    , m_translator(translator)
{
    connect(translator, &PageTranslator::changed, this, &TranslatePopup::rebuild);
    connect(translator, &QObject::destroyed, this, &QWidget::close);
    connect(TranslateService::instance(), &TranslateService::settingsChanged, this, &TranslatePopup::rebuild);
    translator->detectLanguage(); // if the page doesn't state its language
    rebuild();
}

void TranslatePopup::rebuild()
{
    if (!m_translator)
        return;
    PageTranslator *t = m_translator;
    TranslateService *service = TranslateService::instance();
    QWidget *content = newContent();
    auto *box = new QVBoxLayout(content);
    box->setContentsMargins(14, 10, 10, 12);
    box->setSpacing(8);

    const QString target = t->state() == PageTranslator::State::Original || t->translatedTo().isEmpty()
                               ? service->targetLanguage() : t->translatedTo();
    const QString source = t->pageLanguage();
    const QString sourceName = source.isEmpty() ? tr("Idioma detectado") : TranslateService::languageName(source);
    const QString targetName = TranslateService::languageName(target);
    const QString accent = Bubble::accent.name();

    // Header: icon, title, ⋮ and close.
    auto *header = new QHBoxLayout;
    header->setSpacing(6);
    auto *logo = new QLabel(content);
    logo->setPixmap(icon(true).pixmap(18, 18));
    header->addWidget(logo);
    auto *title = new QLabel(tr("Traducir página"), content);
    QFont bold = title->font();
    bold.setBold(true);
    title->setFont(bold);
    header->addWidget(title, 1);
    auto headerButton = [content](const QString &text, const QString &tip) {
        auto *b = new QToolButton(content);
        b->setText(text);
        b->setToolTip(tip);
        b->setAutoRaise(true);
        b->setCursor(Qt::PointingHandCursor);
        b->setFocusPolicy(Qt::NoFocus);
        b->setFixedSize(26, 26);
        return b;
    };
    auto *more = headerButton(QStringLiteral("⋮"), tr("Opciones"));
    more->setCheckable(true);
    more->setChecked(m_options);
    connect(more, &QToolButton::clicked, this, [this] {
        m_options = !m_options;
        rebuild();
    });
    header->addWidget(more);
    auto *closeButton = headerButton(QStringLiteral("×"), tr("Cerrar"));
    connect(closeButton, &QToolButton::clicked, this, &QWidget::close);
    header->addWidget(closeButton);
    box->addLayout(header);

    // Tabs: page language | target language.
    const bool translated = t->state() == PageTranslator::State::Translating
                            || t->state() == PageTranslator::State::Translated;
    auto *tabs = new QHBoxLayout;
    tabs->setSpacing(0);
    const QString tabStyle = QStringLiteral(
        "QPushButton{border:none; border-bottom:2px solid rgba(128,128,128,0.35); padding:6px 4px;}"
        "QPushButton:hover{background:rgba(128,128,128,0.12);}"
        "QPushButton:checked{border-bottom:2px solid %1; color:%1; font-weight:bold;}").arg(accent);
    auto tab = [&](const QString &text, bool checked, auto fn) {
        auto *b = new QPushButton(text, content);
        b->setCheckable(true);
        b->setChecked(checked);
        b->setStyleSheet(tabStyle);
        b->setCursor(Qt::PointingHandCursor);
        b->setFocusPolicy(Qt::NoFocus);
        connect(b, &QPushButton::clicked, this, fn);
        tabs->addWidget(b, 1);
    };
    tab(sourceName, !translated, [this] {
        if (m_translator)
            m_translator->restore();
    });
    tab(targetName, translated, [this, target] {
        if (m_translator)
            m_translator->translate(target);
    });
    box->addLayout(tabs);

    // Status.
    QString status;
    Tone tone = Tone::Muted;
    switch (t->state()) {
    case PageTranslator::State::Original:
        status = t->isForeign() || source.isEmpty()
                     ? tr("Pulsa «%1» para traducir la página.").arg(targetName)
                     : tr("La página ya está en %1.").arg(targetName);
        break;
    case PageTranslator::State::Translating:
        status = t->progress() > 0 ? tr("Traduciendo… %1 %").arg(t->progress()) : tr("Traduciendo…");
        tone = Tone::Accent;
        break;
    case PageTranslator::State::Translated:
        status = tr("Página traducida al %1 con Google Translate.").arg(targetName);
        break;
    case PageTranslator::State::Error:
        status = t->error();
        tone = Tone::Error;
        break;
    }
    box->addWidget(statusLabel(status, tone, content));

    // Options (⋮).
    if (m_options) {
        box->addWidget(separator(content));
        auto *rows = new QVBoxLayout;
        rows->setSpacing(1);
        auto option = [&](const QString &text, bool checked, auto fn) {
            auto *row = new QPushButton(content);
            row->setStyleSheet(Bubble::rowStyle());
            row->setCursor(Qt::PointingHandCursor);
            row->setFocusPolicy(Qt::NoFocus);
            row->setMinimumHeight(30);
            auto *inner = new QHBoxLayout(row);
            inner->setContentsMargins(8, 0, 8, 0);
            auto *label = new QLabel(text, row);
            label->setAttribute(Qt::WA_TransparentForMouseEvents);
            inner->addWidget(label, 1);
            if (checked)
                inner->addWidget(checkMark(row));
            connect(row, &QPushButton::clicked, this, fn);
            rows->addWidget(row);
        };
        if (!source.isEmpty() && source != target) {
            const bool always = service->alwaysTranslate(source);
            option(tr("Traducir siempre del %1").arg(sourceName), always, [source, always] {
                TranslateService::instance()->setAlwaysTranslate(source, !always);
            });
            const bool never = service->neverTranslate(source);
            option(tr("No traducir nunca del %1").arg(sourceName), never, [source, never] {
                TranslateService::instance()->setNeverTranslate(source, !never);
            });
        }
        const QString host = t->host();
        if (!host.isEmpty()) {
            const bool neverSite = service->neverSite(host);
            option(tr("No traducir nunca este sitio"), neverSite, [host, neverSite] {
                TranslateService::instance()->setNeverSite(host, !neverSite);
            });
        }
        box->addLayout(rows);

        // Target language.
        auto *pick = new QHBoxLayout;
        pick->setContentsMargins(8, 4, 4, 0);
        pick->addWidget(new QLabel(tr("Traducir al"), content));
        auto *combo = new QComboBox(content);
        const QStringList codes = TranslateService::languages();
        for (const QString &code : codes)
            combo->addItem(TranslateService::languageName(code), code);
        combo->setCurrentIndex(std::max(0, int(codes.indexOf(target))));
        combo->setMaxVisibleItems(14);
        connect(combo, &QComboBox::activated, this, [this, combo] {
            const QString code = combo->currentData().toString();
            TranslateService::instance()->setTargetLanguage(code);
            if (m_translator)
                m_translator->translate(code);
        });
        pick->addWidget(combo, 1);
        box->addLayout(pick);
    }

    place(); // on resize, keep it in place
}
