#include "lineicons.h"

#include <QGuiApplication>
#include <QIconEngine>
#include <QImage>
#include <QMimeDatabase>
#include <QPainter>
#include <QPainterPath>
#include <QPalette>
#include <QPixmap>

#include <cmath>

namespace LineIcons {
namespace {

// All drawings use a 24×24 grid, scaled to the requested size.
constexpr qreal kGrid = 24.0;
constexpr qreal kStroke = 1.75;

void polyline(QPainterPath &path, std::initializer_list<QPointF> points)
{
    bool first = true;
    for (const QPointF &pt : points) {
        first ? path.moveTo(pt) : path.lineTo(pt);
        first = false;
    }
}

void line(QPainterPath &path, qreal x1, qreal y1, qreal x2, qreal y2)
{
    path.moveTo(x1, y1);
    path.lineTo(x2, y2);
}

QPainterPath shape(Kind kind)
{
    QPainterPath p;
    switch (kind) {
    case Kind::Add:
        line(p, 5, 12, 19, 12);
        line(p, 12, 5, 12, 19);
        break;
    case Kind::ChevronDown:
        polyline(p, {{6, 9}, {12, 15}, {18, 9}});
        break;
    case Kind::Back:
        line(p, 19, 12, 5, 12);
        polyline(p, {{12, 19}, {5, 12}, {12, 5}});
        break;
    case Kind::Forward:
        line(p, 5, 12, 19, 12);
        polyline(p, {{12, 5}, {19, 12}, {12, 19}});
        break;
    case Kind::Reload: {
        const QRectF circle(3, 3, 18, 18);
        p.arcMoveTo(circle, 0);
        p.arcTo(circle, 0, -315);
        p.lineTo(21, 8);
        polyline(p, {{21, 3}, {21, 8}, {16, 8}});
        break;
    }
    case Kind::Close:
        line(p, 6, 6, 18, 18);
        line(p, 18, 6, 6, 18);
        break;
    case Kind::Download:
        line(p, 12, 3, 12, 15);
        polyline(p, {{7, 10}, {12, 15}, {17, 10}});
        p.moveTo(3, 15);
        p.lineTo(3, 19);
        p.quadTo(3, 21, 5, 21);
        p.lineTo(19, 21);
        p.quadTo(21, 21, 21, 19);
        p.lineTo(21, 15);
        break;
    case Kind::Menu:
        line(p, 4, 6, 20, 6);
        line(p, 4, 12, 20, 12);
        line(p, 4, 18, 20, 18);
        break;
    case Kind::Lock:
    case Kind::Unlock: {
        p.addRoundedRect(QRectF(5, 11, 14, 10), 2, 2);
        const QRectF shackle(8, 3, 8, 8);
        p.moveTo(8, 11);
        p.lineTo(8, 7);
        p.arcTo(shackle, 180, kind == Kind::Lock ? -180 : -140);
        if (kind == Kind::Lock)
            p.lineTo(16, 11);
        break;
    }
    case Kind::Globe:
        p.addEllipse(QRectF(3, 3, 18, 18));
        p.addEllipse(QRectF(7.5, 3, 9, 18));
        line(p, 3, 12, 21, 12);
        break;
    case Kind::Puzzle: {
        // A square piece with knobs on the top and right sides.
        p.moveTo(4, 7);
        p.lineTo(9, 7);
        p.arcTo(QRectF(8, 2.5, 5, 5), 233.13, -286.26);
        p.lineTo(17, 7);
        p.lineTo(17, 12);
        p.arcTo(QRectF(16.5, 11, 5, 5), 143.13, -286.26);
        p.lineTo(17, 20);
        p.lineTo(4, 20);
        p.closeSubpath();
        p.translate(-0.75, 0.75);
        break;
    }
    case Kind::Key:
        // A ring and a shaft with two teeth, at an angle.
        p.addEllipse(QRectF(3, 11, 9, 9));
        line(p, 10.7, 12.3, 20.5, 2.5);
        line(p, 16, 7, 19, 10);
        line(p, 19, 4, 21, 6);
        break;
    case Kind::History: {
        const QRectF circle(3, 3, 18, 18);
        p.arcMoveTo(circle, 180);
        p.arcTo(circle, 180, 315);
        p.lineTo(3, 8);
        polyline(p, {{3, 3}, {3, 8}, {8, 8}});
        polyline(p, {{12, 7}, {12, 12}, {16, 14}});
        break;
    }
    case Kind::Bookmarks:
        p.moveTo(19, 21);
        p.lineTo(12, 17);
        p.lineTo(5, 21);
        p.lineTo(5, 5);
        p.quadTo(5, 3, 7, 3);
        p.lineTo(17, 3);
        p.quadTo(19, 3, 19, 5);
        p.closeSubpath();
        break;
    case Kind::Settings: {
        // Eight teeth around a ring, and the hole in the middle.
        constexpr qreal inner = 7.2, outer = 9.8;
        auto at = [](qreal r, qreal degrees) {
            const qreal a = degrees * M_PI / 180.0;
            return QPointF(12 + r * std::cos(a), 12 + r * std::sin(a));
        };
        for (int i = 0; i < 8; ++i) {
            const qreal a = i * 45.0;
            const QPointF start = at(inner, a - 15);
            i ? p.lineTo(start) : p.moveTo(start);
            p.lineTo(at(outer, a - 9));
            p.lineTo(at(outer, a + 9));
            p.lineTo(at(inner, a + 15));
        }
        p.closeSubpath();
        p.addEllipse(QPointF(12, 12), 3, 3);
        break;
    }
    case Kind::Code:
        polyline(p, {{16, 18}, {22, 12}, {16, 6}});
        polyline(p, {{8, 6}, {2, 12}, {8, 18}});
        break;
    case Kind::Incognito:
        // Hat with its brim, and round glasses.
        line(p, 2, 11, 22, 11);
        p.moveTo(5, 11);
        p.lineTo(7, 4.6);
        p.quadTo(7.3, 3.6, 8.3, 4);
        p.lineTo(12, 5.4);
        p.lineTo(15.7, 4);
        p.quadTo(16.7, 3.6, 17, 4.6);
        p.lineTo(19, 11);
        p.addEllipse(QPointF(7, 17), 3, 3);
        p.addEllipse(QPointF(17, 17), 3, 3);
        p.moveTo(10, 17);
        p.quadTo(12, 15.5, 14, 17);
        break;
    case Kind::Pause:
        line(p, 9, 5, 9, 19);
        line(p, 15, 5, 15, 19);
        break;
    case Kind::Play:
        p.moveTo(7, 4.5);
        p.lineTo(19, 12);
        p.lineTo(7, 19.5);
        p.closeSubpath();
        break;
    case Kind::Folder:
        p.moveTo(4, 20);
        p.lineTo(20, 20);
        p.quadTo(22, 20, 22, 18);
        p.lineTo(22, 9);
        p.quadTo(22, 7, 20, 7);
        p.lineTo(12, 7);
        p.lineTo(10, 4);
        p.lineTo(4, 4);
        p.quadTo(2, 4, 2, 6);
        p.lineTo(2, 18);
        p.quadTo(2, 20, 4, 20);
        break;
    case Kind::Trash:
        line(p, 3, 6, 21, 6);
        polyline(p, {{9, 6}, {9, 3}, {15, 3}, {15, 6}});
        p.moveTo(5, 6);
        p.lineTo(6, 19);
        p.quadTo(6.2, 21, 8, 21);
        p.lineTo(16, 21);
        p.quadTo(17.8, 21, 18, 19);
        p.lineTo(19, 6);
        line(p, 10, 11, 10, 16);
        line(p, 14, 11, 14, 16);
        break;
    case Kind::List:
        for (qreal y : {6.0, 12.0, 18.0}) {
            line(p, 8, y, 21, y);
            line(p, 3.5, y, 3.51, y); // a dot (round caps)
        }
        break;
    }
    return p;
}

enum class FileType { Document, Pdf, Image, Video, Audio, Archive, Program, Sheet, Slides, Code };

FileType fileType(const QString &fileName)
{
    // Qt's own MIME database (also on Windows), by the extension only: the same answer
    // on every system.
    const QMimeType mime = QMimeDatabase().mimeTypeForFile(fileName, QMimeDatabase::MatchExtension);
    const QString name = mime.name();
    const auto is = [&mime](std::initializer_list<const char *> types) {
        for (const char *type : types)
            if (mime.inherits(QLatin1String(type)))
                return true;
        return false;
    };
    // The name and its aliases (.iso is "application/vnd.efi.iso", alias "x-cd-image").
    const QStringList names = QStringList(name) + mime.aliases();
    const auto contains = [&names](std::initializer_list<const char *> parts) {
        for (const char *part : parts)
            for (const QString &n : names)
                if (n.contains(QLatin1String(part)))
                    return true;
        return false;
    };
    if (name.startsWith(QLatin1String("image/")))
        return FileType::Image;
    if (name.startsWith(QLatin1String("video/")))
        return FileType::Video;
    if (name.startsWith(QLatin1String("audio/")))
        return FileType::Audio;
    if (is({"application/pdf"}))
        return FileType::Pdf;
    if (contains({"spreadsheet", "excel"}) || is({"text/csv"}))
        return FileType::Sheet;
    if (contains({"presentation", "powerpoint"}))
        return FileType::Slides;
    if (contains({"zip", "compressed", "x-7z", "x-rar", "x-tar", "x-xz", "x-bzip", "zstd", "x-lzma",
                  "x-archive", "x-cpio", "x-iso9660", "cd-image"}))
        return FileType::Archive;
    if (contains({"executable", "x-msdownload", "x-msi", "x-ms-installer", "x-sharedlib", "debian.binary-package",
                  "x-rpm", "appimage", "flatpak", "x-apple-diskimage", "android.package-archive"}))
        return FileType::Program;
    if (is({"application/json", "application/xml", "text/html", "application/javascript", "text/css"})
        || name.startsWith(QLatin1String("text/x-")) || contains({"script", "x-python", "x-java"}))
        return FileType::Code;
    return FileType::Document;
}

QColor fileColor(FileType type)
{
    switch (type) {
    case FileType::Pdf: return QColor(0xE5, 0x39, 0x35);
    case FileType::Image: return QColor(0x2E, 0xA0, 0x4F);
    case FileType::Video: return QColor(0x9C, 0x4D, 0xCC);
    case FileType::Audio: return QColor(0xE9, 0x1E, 0x63);
    case FileType::Archive: return QColor(0xE8, 0x9B, 0x00);
    case FileType::Program: return QColor(0x60, 0x7D, 0x8B);
    case FileType::Sheet: return QColor(0x1E, 0x8E, 0x3E);
    case FileType::Slides: return QColor(0xE8, 0x71, 0x0A);
    case FileType::Code: return QColor(0x00, 0x89, 0x7B);
    case FileType::Document: break;
    }
    return QColor(0x3B, 0x82, 0xF6);
}

// The page, and the type's symbol inside it (what's drawn filled goes in `solid`).
QPainterPath filePage(FileType type, QPainterPath &solid)
{
    QPainterPath p;
    p.moveTo(14, 2);
    p.lineTo(6, 2);
    p.quadTo(4, 2, 4, 4);
    p.lineTo(4, 20);
    p.quadTo(4, 22, 6, 22);
    p.lineTo(18, 22);
    p.quadTo(20, 22, 20, 20);
    p.lineTo(20, 8);
    p.closeSubpath();
    polyline(p, {{14, 2}, {14, 8}, {20, 8}});
    switch (type) {
    case FileType::Document:
    case FileType::Pdf:
        line(p, 8, 12, 16, 12);
        line(p, 8, 15, 16, 15);
        line(p, 8, 18, 13, 18);
        break;
    case FileType::Image:
        polyline(p, {{7.5, 19}, {10.5, 14.5}, {12.5, 17}, {14, 15.5}, {16.5, 19}});
        solid.addEllipse(QPointF(9, 11), 1.3, 1.3);
        break;
    case FileType::Video:
        solid.moveTo(9.5, 11.5);
        solid.lineTo(15.5, 15);
        solid.lineTo(9.5, 18.5);
        solid.closeSubpath();
        break;
    case FileType::Audio:
        polyline(p, {{12.5, 18}, {12.5, 11}, {15.5, 12.5}});
        solid.addEllipse(QPointF(10.8, 18), 1.9, 1.5);
        break;
    case FileType::Archive:
        for (qreal y : {3.5, 7.5})
            line(p, 9, y, 10.5, y);
        for (qreal y : {5.5, 9.5})
            line(p, 10.5, y, 12, y);
        p.addRoundedRect(QRectF(9, 12, 3, 5), 0.8, 0.8);
        break;
    case FileType::Program:
        p.addRoundedRect(QRectF(7.5, 11, 9, 8), 1, 1);
        line(p, 7.5, 13.5, 16.5, 13.5);
        break;
    case FileType::Sheet:
        p.addRect(QRectF(7.5, 11, 9, 8));
        line(p, 7.5, 15, 16.5, 15);
        line(p, 12, 11, 12, 19);
        break;
    case FileType::Slides:
        p.addRect(QRectF(7.5, 11, 9, 6));
        line(p, 12, 17, 12, 19.5);
        break;
    case FileType::Code:
        polyline(p, {{10, 12}, {8, 15}, {10, 18}});
        polyline(p, {{14, 12}, {16, 15}, {14, 18}});
        break;
    }
    return p;
}

class Engine : public QIconEngine
{
public:
    // Without a colour, the palette's text colour at paint time.
    Engine(QPainterPath stroke, QColor color = QColor(), QPainterPath solid = QPainterPath())
        : m_stroke(std::move(stroke)), m_solid(std::move(solid)), m_color(color)
    {
    }

    void paint(QPainter *painter, const QRect &rect, QIcon::Mode mode, QIcon::State) override
    {
        QColor color = m_color;
        if (!color.isValid()) {
            const QPalette palette = QGuiApplication::palette();
            color = palette.color(mode == QIcon::Selected ? QPalette::HighlightedText : QPalette::WindowText);
        }
        if (mode == QIcon::Disabled)
            color.setAlphaF(color.alphaF() * 0.4);
        const qreal side = std::min(rect.width(), rect.height());
        painter->save();
        painter->setRenderHint(QPainter::Antialiasing);
        painter->translate(rect.x() + (rect.width() - side) / 2.0, rect.y() + (rect.height() - side) / 2.0);
        painter->scale(side / kGrid, side / kGrid);
        painter->setPen(QPen(color, kStroke, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        painter->setBrush(Qt::NoBrush);
        painter->drawPath(m_stroke);
        if (!m_solid.isEmpty()) {
            painter->setPen(Qt::NoPen);
            painter->setBrush(color);
            painter->drawPath(m_solid);
        }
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
    QIconEngine *clone() const override { return new Engine(m_stroke, m_color, m_solid); }
    QString key() const override { return QStringLiteral("cid-line-icon"); }
    bool isNull() override { return false; }

private:
    QPainterPath m_stroke;
    QPainterPath m_solid;
    QColor m_color;
};

} // namespace

QIcon icon(Kind kind)
{
    return QIcon(new Engine(shape(kind)));
}

QIcon fileIcon(const QString &fileName)
{
    const FileType type = fileType(fileName);
    QPainterPath solid;
    QPainterPath page = filePage(type, solid);
    return QIcon(new Engine(std::move(page), fileColor(type), std::move(solid)));
}

} // namespace LineIcons
