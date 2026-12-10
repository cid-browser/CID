#include "flags.h"
#include "lineicons.h"

#include <QHash>
#include <QIconEngine>
#include <QImage>
#include <QPainter>
#include <QPainterPath>
#include <QPixmap>

#include <cmath>
#include <functional>

using namespace Qt::StringLiterals;

namespace Flags {
namespace {

// Every flag is drawn on a 30×20 canvas (3:2), fitted into the icon's rect.
constexpr qreal W = 30, H = 20;

using Painter = std::function<void(QPainter &)>;

QColor rgb(QRgb value)
{
    return QColor::fromRgb(value);
}

void fill(QPainter &p, const QRectF &r, QRgb color)
{
    p.fillRect(r, rgb(color));
}

void horizontal(QPainter &p, std::initializer_list<QRgb> colors)
{
    const qreal h = H / colors.size();
    qreal y = 0;
    for (QRgb c : colors) {
        fill(p, QRectF(0, y, W, h + 0.05), c);
        y += h;
    }
}

void vertical(QPainter &p, std::initializer_list<QRgb> colors)
{
    const qreal w = W / colors.size();
    qreal x = 0;
    for (QRgb c : colors) {
        fill(p, QRectF(x, 0, w + 0.05, H), c);
        x += w;
    }
}

void stripes(QPainter &p, int count, QRgb a, QRgb b)
{
    const qreal h = H / count;
    for (int i = 0; i < count; ++i)
        fill(p, QRectF(0, i * h, W, h + 0.05), i % 2 ? b : a);
}

// Scandinavian cross: background, cross and, if any, a thinner cross inside it.
void nordic(QPainter &p, QRgb background, QRgb cross, QRgb inner = 0)
{
    fill(p, QRectF(0, 0, W, H), background);
    const auto draw = [&p](qreal width, QRgb color) {
        fill(p, QRectF(0, (H - width) / 2, W, width), color);
        fill(p, QRectF(11 - width / 2, 0, width, H), color);
    };
    draw(inner ? 5 : 4, cross);
    if (inner)
        draw(2.5, inner);
}

void disc(QPainter &p, const QPointF &center, qreal radius, QRgb color)
{
    p.setPen(Qt::NoPen);
    p.setBrush(rgb(color));
    p.drawEllipse(center, radius, radius);
}

void star(QPainter &p, const QPointF &center, qreal radius, QRgb color, int points = 5)
{
    QPainterPath path;
    for (int i = 0; i < points * 2; ++i) {
        const qreal r = i % 2 ? radius * 0.42 : radius;
        const qreal a = (-90.0 + i * 180.0 / points) * M_PI / 180.0;
        const QPointF pt(center.x() + r * std::cos(a), center.y() + r * std::sin(a));
        i ? path.lineTo(pt) : path.moveTo(pt);
    }
    path.closeSubpath();
    p.setPen(Qt::NoPen);
    p.setBrush(rgb(color));
    p.drawPath(path);
}

// White crescent opening to the right, on a background of the given colour.
void crescent(QPainter &p, const QPointF &center, qreal radius, QRgb color, QRgb background)
{
    disc(p, center, radius, color);
    disc(p, center + QPointF(radius * 0.3, 0), radius * 0.8, background);
}

void line(QPainter &p, const QPointF &a, const QPointF &b, qreal width, QRgb color)
{
    p.setPen(QPen(rgb(color), width, Qt::SolidLine, Qt::FlatCap));
    p.drawLine(a, b);
}

void unionJack(QPainter &p)
{
    fill(p, QRectF(0, 0, W, H), 0x012169);
    p.save();
    p.setClipRect(QRectF(0, 0, W, H));
    line(p, {0, 0}, {W, H}, 4, 0xFFFFFF);
    line(p, {W, 0}, {0, H}, 4, 0xFFFFFF);
    line(p, {0, 0}, {W, H}, 1.4, 0xC8102E);
    line(p, {W, 0}, {0, H}, 1.4, 0xC8102E);
    p.restore();
    fill(p, QRectF(0, 7, W, 6), 0xFFFFFF);
    fill(p, QRectF(12, 0, 6, H), 0xFFFFFF);
    fill(p, QRectF(0, 8.3, W, 3.4), 0xC8102E);
    fill(p, QRectF(13.3, 0, 3.4, H), 0xC8102E);
}

// Australia and New Zealand: the Union Jack in the corner and stars on blue.
void southernCross(QPainter &p, QRgb starColor)
{
    fill(p, QRectF(0, 0, W, H), 0x012169);
    p.save();
    p.scale(0.5, 0.5);
    unionJack(p);
    p.restore();
    for (const QPointF &c : {QPointF(22.5, 4.5), QPointF(19.5, 10), QPointF(25.5, 9), QPointF(22.5, 16)})
        star(p, c, 1.6, starColor);
}

const QHash<QString, Painter> &painters()
{
    static const QHash<QString, Painter> table = {
        {u"AR"_s, [](QPainter &p) { horizontal(p, {0x74ACDF, 0xFFFFFF, 0x74ACDF}); disc(p, {15, 10}, 2.2, 0xF6B40E); }},
        {u"AT"_s, [](QPainter &p) { horizontal(p, {0xED2939, 0xFFFFFF, 0xED2939}); }},
        {u"AU"_s, [](QPainter &p) { southernCross(p, 0xFFFFFF); }},
        {u"BE"_s, [](QPainter &p) { vertical(p, {0x000000, 0xFDDA24, 0xEF3340}); }},
        {u"BG"_s, [](QPainter &p) { horizontal(p, {0xFFFFFF, 0x00966E, 0xD62612}); }},
        {u"BR"_s, [](QPainter &p) {
             fill(p, QRectF(0, 0, W, H), 0x009C3B);
             p.setPen(Qt::NoPen);
             p.setBrush(rgb(0xFEDF00));
             p.drawPolygon(QPolygonF({{15, 2.5}, {27, 10}, {15, 17.5}, {3, 10}}));
             disc(p, {15, 10}, 4.3, 0x002776);
         }},
        {u"CA"_s, [](QPainter &p) {
             vertical(p, {0xD80621, 0xFFFFFF, 0xFFFFFF, 0xD80621});
             // Simplified maple leaf.
             const QPolygonF leaf({{15, 3.5}, {16.4, 6.3}, {18.2, 5.6}, {17.6, 9.2}, {20.5, 7.8}, {19.8, 10},
                                   {21.2, 10.8}, {17.6, 13.4}, {18, 14.6}, {15.4, 14.1}, {15.4, 17}, {14.6, 17},
                                   {14.6, 14.1}, {12, 14.6}, {12.4, 13.4}, {8.8, 10.8}, {10.2, 10}, {9.5, 7.8},
                                   {12.4, 9.2}, {11.8, 5.6}, {13.6, 6.3}});
             p.setPen(Qt::NoPen);
             p.setBrush(rgb(0xD80621));
             p.drawPolygon(leaf);
         }},
        {u"CH"_s, [](QPainter &p) {
             fill(p, QRectF(0, 0, W, H), 0xDA291C);
             fill(p, QRectF(13, 4, 4, 12), 0xFFFFFF);
             fill(p, QRectF(9, 8, 12, 4), 0xFFFFFF);
         }},
        {u"CL"_s, [](QPainter &p) {
             horizontal(p, {0xFFFFFF, 0xD52B1E});
             fill(p, QRectF(0, 0, 10, 10), 0x0039A6);
             star(p, {5, 5}, 2.6, 0xFFFFFF);
         }},
        {u"CO"_s, [](QPainter &p) {
             fill(p, QRectF(0, 0, W, 10), 0xFCD116);
             fill(p, QRectF(0, 10, W, 5), 0x003893);
             fill(p, QRectF(0, 15, W, 5), 0xCE1126);
         }},
        {u"CZ"_s, [](QPainter &p) {
             horizontal(p, {0xFFFFFF, 0xD7141A});
             p.setPen(Qt::NoPen);
             p.setBrush(rgb(0x11457E));
             p.drawPolygon(QPolygonF({{0, 0}, {15, 10}, {0, 20}}));
         }},
        {u"DE"_s, [](QPainter &p) { horizontal(p, {0x000000, 0xDD0000, 0xFFCE00}); }},
        {u"DK"_s, [](QPainter &p) { nordic(p, 0xC8102E, 0xFFFFFF); }},
        {u"EE"_s, [](QPainter &p) { horizontal(p, {0x0072CE, 0x000000, 0xFFFFFF}); }},
        {u"ES"_s, [](QPainter &p) {
             fill(p, QRectF(0, 0, W, H), 0xAA151B);
             fill(p, QRectF(0, 5, W, 10), 0xF1BF00);
         }},
        {u"FI"_s, [](QPainter &p) { nordic(p, 0xFFFFFF, 0x002F6C); }},
        {u"FR"_s, [](QPainter &p) { vertical(p, {0x0055A4, 0xFFFFFF, 0xEF4135}); }},
        {u"GB"_s, [](QPainter &p) { unionJack(p); }},
        {u"GR"_s, [](QPainter &p) {
             stripes(p, 9, 0x0D5EAF, 0xFFFFFF);
             fill(p, QRectF(0, 0, 11.1, 11.1), 0x0D5EAF);
             fill(p, QRectF(0, 4.45, 11.1, 2.2), 0xFFFFFF);
             fill(p, QRectF(4.45, 0, 2.2, 11.1), 0xFFFFFF);
         }},
        {u"HK"_s, [](QPainter &p) {
             fill(p, QRectF(0, 0, W, H), 0xDE2910);
             p.setPen(Qt::NoPen);
             p.setBrush(Qt::white);
             for (int i = 0; i < 5; ++i) {
                 p.save();
                 p.translate(15, 10);
                 p.rotate(i * 72);
                 p.drawEllipse(QRectF(-1.6, -6.5, 3.2, 6));
                 p.restore();
             }
         }},
        {u"HU"_s, [](QPainter &p) { horizontal(p, {0xCD2A3E, 0xFFFFFF, 0x436F4D}); }},
        {u"IE"_s, [](QPainter &p) { vertical(p, {0x169B62, 0xFFFFFF, 0xFF883E}); }},
        {u"IL"_s, [](QPainter &p) {
             fill(p, QRectF(0, 0, W, H), 0xFFFFFF);
             fill(p, QRectF(0, 2, W, 2.6), 0x0038B8);
             fill(p, QRectF(0, 15.4, W, 2.6), 0x0038B8);
             p.setPen(QPen(rgb(0x0038B8), 0.9));
             p.setBrush(Qt::NoBrush);
             p.drawPolygon(QPolygonF({{15, 6.3}, {18.2, 11.8}, {11.8, 11.8}}));
             p.drawPolygon(QPolygonF({{15, 13.7}, {11.8, 8.2}, {18.2, 8.2}}));
         }},
        {u"IN"_s, [](QPainter &p) {
             horizontal(p, {0xFF9933, 0xFFFFFF, 0x138808});
             p.setPen(QPen(rgb(0x000080), 0.8));
             p.setBrush(Qt::NoBrush);
             p.drawEllipse(QPointF(15, 10), 2.6, 2.6);
         }},
        {u"IS"_s, [](QPainter &p) { nordic(p, 0x02529C, 0xFFFFFF, 0xDC1E35); }},
        {u"IT"_s, [](QPainter &p) { vertical(p, {0x009246, 0xFFFFFF, 0xCE2B37}); }},
        {u"JP"_s, [](QPainter &p) {
             fill(p, QRectF(0, 0, W, H), 0xFFFFFF);
             disc(p, {15, 10}, 6, 0xBC002D);
         }},
        {u"KR"_s, [](QPainter &p) {
             fill(p, QRectF(0, 0, W, H), 0xFFFFFF);
             p.setPen(Qt::NoPen);
             p.setBrush(rgb(0xCD2E3A));
             p.drawPie(QRectF(10, 5, 10, 10), 0, 180 * 16);
             p.setBrush(rgb(0x0047A0));
             p.drawPie(QRectF(10, 5, 10, 10), 0, -180 * 16);
             for (const auto &[a, b] : {std::pair<QPointF, QPointF>{{4, 3.5}, {7.5, 7}}, {{22.5, 13}, {26, 16.5}},
                                        {{22.5, 7}, {26, 3.5}}, {{4, 16.5}, {7.5, 13}}})
                 line(p, a, b, 1.6, 0x000000);
         }},
        {u"LU"_s, [](QPainter &p) { horizontal(p, {0xEF3340, 0xFFFFFF, 0x00A3E0}); }},
        {u"MX"_s, [](QPainter &p) {
             vertical(p, {0x006847, 0xFFFFFF, 0xCE1126});
             disc(p, {15, 10}, 2.4, 0x8C5A2B);
         }},
        {u"MY"_s, [](QPainter &p) {
             stripes(p, 14, 0xCC0001, 0xFFFFFF);
             fill(p, QRectF(0, 0, 15, 11.43), 0x010066);
             crescent(p, {6, 5.7}, 4, 0xFFCC00, 0x010066);
             star(p, {11, 5.7}, 2.3, 0xFFCC00, 7);
         }},
        {u"NL"_s, [](QPainter &p) { horizontal(p, {0xAE1C28, 0xFFFFFF, 0x21468B}); }},
        {u"NO"_s, [](QPainter &p) { nordic(p, 0xBA0C2F, 0xFFFFFF, 0x00205B); }},
        {u"NZ"_s, [](QPainter &p) { southernCross(p, 0xC8102E); }},
        {u"PE"_s, [](QPainter &p) { vertical(p, {0xD91023, 0xFFFFFF, 0xD91023}); }},
        {u"PL"_s, [](QPainter &p) { horizontal(p, {0xFFFFFF, 0xDC143C}); }},
        {u"PT"_s, [](QPainter &p) {
             fill(p, QRectF(0, 0, 12, H), 0x006600);
             fill(p, QRectF(12, 0, 18, H), 0xFF0000);
             disc(p, {12, 10}, 3.6, 0xFFCC00);
             disc(p, {12, 10}, 2.2, 0xFF0000);
         }},
        {u"RO"_s, [](QPainter &p) { vertical(p, {0x002B7F, 0xFCD116, 0xCE1126}); }},
        {u"RS"_s, [](QPainter &p) { horizontal(p, {0xC6363C, 0x0C4076, 0xFFFFFF}); }},
        {u"SE"_s, [](QPainter &p) { nordic(p, 0x006AA7, 0xFECC00); }},
        {u"SG"_s, [](QPainter &p) {
             horizontal(p, {0xEF3340, 0xFFFFFF});
             crescent(p, {6.5, 5}, 3.4, 0xFFFFFF, 0xEF3340);
             for (const QPointF &c : {QPointF(10.5, 2.6), QPointF(8.6, 4.2), QPointF(12.4, 4.2), QPointF(9.4, 6.6),
                                      QPointF(11.6, 6.6)})
                 star(p, c, 0.9, 0xFFFFFF);
         }},
        {u"SK"_s, [](QPainter &p) { horizontal(p, {0xFFFFFF, 0x0B4EA2, 0xEE1C25}); }},
        {u"TR"_s, [](QPainter &p) {
             fill(p, QRectF(0, 0, W, H), 0xE30A17);
             crescent(p, {11, 10}, 5, 0xFFFFFF, 0xE30A17);
             star(p, {17.5, 10}, 2.4, 0xFFFFFF);
         }},
        {u"TW"_s, [](QPainter &p) {
             fill(p, QRectF(0, 0, W, H), 0xFE0000);
             fill(p, QRectF(0, 0, 15, 10), 0x000095);
             star(p, {7.5, 5}, 3.4, 0xFFFFFF, 12);
             disc(p, {7.5, 5}, 1.9, 0x000095);
             disc(p, {7.5, 5}, 1.5, 0xFFFFFF);
         }},
        {u"UA"_s, [](QPainter &p) { horizontal(p, {0x0057B7, 0xFFD700}); }},
        {u"US"_s, [](QPainter &p) {
             stripes(p, 13, 0xB22234, 0xFFFFFF);
             fill(p, QRectF(0, 0, 12, 10.77), 0x3C3B6E);
             for (int row = 0; row < 4; ++row)
                 for (int col = 0; col < 4; ++col)
                     disc(p, {1.6 + col * 2.9 + (row % 2) * 1.0, 1.6 + row * 2.5}, 0.45, 0xFFFFFF);
         }},
        {u"ZA"_s, [](QPainter &p) {
             horizontal(p, {0xE03C31, 0x001489});
             QPainterPath y;
             y.moveTo(0, 0);
             y.lineTo(12, 10);
             y.lineTo(W, 10);
             y.moveTo(0, H);
             y.lineTo(12, 10);
             p.setBrush(Qt::NoBrush);
             p.setPen(QPen(Qt::white, 6.6, Qt::SolidLine, Qt::FlatCap, Qt::MiterJoin));
             p.drawPath(y);
             p.setPen(QPen(rgb(0x007749), 4, Qt::SolidLine, Qt::FlatCap, Qt::MiterJoin));
             p.drawPath(y);
             p.setPen(QPen(rgb(0xFFB81C), 1.2));
             p.setBrush(Qt::black);
             p.drawPolygon(QPolygonF({{-1, 3.6}, {7.6, 10}, {-1, 16.4}}));
         }},
    };
    return table;
}

QString normalized(const QString &code)
{
    const QString upper = code.trimmed().toUpper();
    return upper == QLatin1String("UK") ? QStringLiteral("GB") : upper;
}

class Engine : public QIconEngine
{
public:
    explicit Engine(Painter painter) : m_painter(std::move(painter)) {}

    void paint(QPainter *painter, const QRect &rect, QIcon::Mode mode, QIcon::State) override
    {
        // The largest 3:2 rectangle centred in rect.
        qreal w = rect.width(), h = w * H / W;
        if (h > rect.height()) {
            h = rect.height();
            w = h * W / H;
        }
        const QRectF target(rect.x() + (rect.width() - w) / 2, rect.y() + (rect.height() - h) / 2, w, h);
        const qreal radius = h * 0.12;
        painter->save();
        painter->setRenderHint(QPainter::Antialiasing);
        if (mode == QIcon::Disabled)
            painter->setOpacity(0.4);
        QPainterPath clip;
        clip.addRoundedRect(target, radius, radius);
        painter->setClipPath(clip);
        painter->translate(target.topLeft());
        painter->scale(w / W, h / H);
        m_painter(*painter);
        painter->restore();
        // A faint edge, so white flags still show on a white background.
        painter->save();
        painter->setRenderHint(QPainter::Antialiasing);
        painter->setPen(QPen(QColor(128, 128, 128, 110), 1));
        painter->setBrush(Qt::NoBrush);
        painter->drawRoundedRect(target.adjusted(0.5, 0.5, -0.5, -0.5), radius, radius);
        painter->restore();
    }

    QPixmap pixmap(const QSize &size, QIcon::Mode mode, QIcon::State state) override
    {
        return scaledPixmap(size, mode, state, 1.0);
    }

    QPixmap scaledPixmap(const QSize &size, QIcon::Mode mode, QIcon::State state, qreal scale) override
    {
        QImage image(size * scale, QImage::Format_ARGB32_Premultiplied);
        image.fill(Qt::transparent);
        {
            QPainter painter(&image);
            paint(&painter, image.rect(), mode, state);
        }
        image.setDevicePixelRatio(scale);
        return QPixmap::fromImage(image);
    }

    QSize actualSize(const QSize &size, QIcon::Mode, QIcon::State) override { return size; }
    QIconEngine *clone() const override { return new Engine(m_painter); }
    QString key() const override { return QStringLiteral("cid-flag"); }
    bool isNull() override { return false; }

private:
    Painter m_painter;
};

} // namespace

bool has(const QString &countryCode)
{
    return painters().contains(normalized(countryCode));
}

QIcon icon(const QString &countryCode)
{
    const auto it = painters().constFind(normalized(countryCode));
    if (it == painters().constEnd())
        return LineIcons::icon(LineIcons::Kind::Globe);
    return QIcon(new Engine(it.value()));
}

} // namespace Flags
