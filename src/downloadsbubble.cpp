#include "downloadsbubble.h"
#include "downloads.h"
#include "lineicons.h"
#include "webprofile.h"

#include <QApplication>
#include <QDesktopServices>
#include <QDir>
#include <QFileInfo>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QMouseEvent>
#include <QPainter>
#include <QProgressBar>
#include <QPushButton>
#include <QScrollArea>
#include <QStyle>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>

namespace {

constexpr int kWidth = 400;
constexpr int kMaxListHeight = 400; // taller lists scroll
constexpr int kFileIcon = 32;

QString timeLeft(qint64 seconds)
{
    if (seconds < 60)
        return QObject::tr("quedan %1 s").arg(std::max<qint64>(seconds, 1));
    if (seconds < 3600)
        return QObject::tr("quedan %1 min").arg((seconds + 30) / 60);
    return QObject::tr("quedan %1 h %2 min").arg(seconds / 3600).arg(seconds % 3600 / 60);
}

// One line of text, shortened to its width.
class ElidedLabel : public QWidget
{
public:
    ElidedLabel(qreal scale, Qt::TextElideMode mode, QWidget *parent)
        : QWidget(parent)
        , m_mode(mode)
    {
        setAttribute(Qt::WA_TransparentForMouseEvents);
        QFont f = font();
        f.setPointSizeF(f.pointSizeF() * scale);
        setFont(f);
        setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    }
    void setText(const QString &text)
    {
        if (text != m_text) {
            m_text = text;
            update();
        }
    }
    void setColor(const QColor &color)
    {
        m_color = color;
        update();
    }
    QSize sizeHint() const override { return QSize(0, fontMetrics().height()); }
    QSize minimumSizeHint() const override { return sizeHint(); }

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter p(this);
        p.setPen(m_color.isValid() ? m_color : palette().color(QPalette::WindowText));
        p.drawText(rect(), Qt::AlignLeft | Qt::AlignVCenter, fontMetrics().elidedText(m_text, m_mode, width()));
    }

private:
    Qt::TextElideMode m_mode;
    QString m_text;
    QColor m_color;
};

QToolButton *rowButton(const QIcon &icon, const QString &glyph, const QString &tip, QWidget *parent)
{
    auto *button = new QToolButton(parent);
    if (icon.isNull())
        button->setText(glyph);
    else
        button->setIcon(icon);
    button->setIconSize(QSize(16, 16));
    button->setToolTip(tip);
    button->setAccessibleName(tip);
    button->setAutoRaise(true);
    button->setFocusPolicy(Qt::NoFocus);
    button->setCursor(Qt::PointingHandCursor);
    button->setFixedSize(28, 28);
    return button;
}

// A download in the panel: icon, name, progress and its buttons.
class DownloadRow : public QFrame
{
public:
    DownloadRow(Download *download, bool canRetry, QWidget *parent)
        : QFrame(parent)
        , m_download(download)
    {
        setObjectName(QStringLiteral("downloadRow"));
        setAttribute(Qt::WA_Hover);
        setAttribute(Qt::WA_StyledBackground);
        setStyleSheet(QStringLiteral("#downloadRow{border-radius:6px;}"
                                     "#downloadRow:hover{background:rgba(128,128,128,0.18);}"));
        auto *layout = new QHBoxLayout(this);
        layout->setContentsMargins(8, 6, 4, 6);
        layout->setSpacing(10);

        m_icon = new QLabel(this);
        m_icon->setFixedSize(kFileIcon, kFileIcon);
        m_icon->setAttribute(Qt::WA_TransparentForMouseEvents);
        layout->addWidget(m_icon, 0, Qt::AlignVCenter);

        auto *text = new QVBoxLayout;
        text->setSpacing(3);
        text->setContentsMargins(0, 0, 0, 0);
        m_name = new ElidedLabel(1.0, Qt::ElideMiddle, this); // the extension stays visible
        m_name->setText(download->fileName());
        text->addWidget(m_name);
        m_bar = new QProgressBar(this);
        m_bar->setTextVisible(false);
        m_bar->setFixedHeight(4);
        m_bar->setAttribute(Qt::WA_TransparentForMouseEvents);
        m_bar->setStyleSheet(QStringLiteral("QProgressBar{border:none; border-radius:2px; background:rgba(128,128,128,0.28);}"
                                            "QProgressBar::chunk{border-radius:2px; background:%1;}")
                                 .arg(Bubble::accent.name()));
        text->addWidget(m_bar);
        m_status = new ElidedLabel(0.88, Qt::ElideRight, this);
        text->addWidget(m_status);
        layout->addLayout(text, 1);

        m_pause = rowButton(LineIcons::icon(LineIcons::Kind::Pause), QStringLiteral("⏸"), tr("Pausar"), this);
        m_resume = rowButton(LineIcons::icon(LineIcons::Kind::Play), QStringLiteral("▶"), tr("Reanudar"), this);
        m_retry = rowButton(LineIcons::icon(LineIcons::Kind::Reload), QStringLiteral("↻"), tr("Reintentar"), this);
        m_folder = rowButton(LineIcons::icon(LineIcons::Kind::Folder), QStringLiteral("📁"),
                             tr("Mostrar en la carpeta"), this);
        m_cancel = rowButton(LineIcons::icon(LineIcons::Kind::Close), QStringLiteral("✕"), tr("Cancelar"), this);
        m_remove = rowButton(LineIcons::icon(LineIcons::Kind::Close), QStringLiteral("✕"),
                             tr("Quitar de la lista"), this);
        auto *buttons = new QHBoxLayout;
        buttons->setSpacing(0);
        for (QToolButton *b : {m_pause, m_resume, m_retry, m_folder, m_cancel, m_remove})
            buttons->addWidget(b, 0, Qt::AlignVCenter);
        layout->addLayout(buttons);
        m_canRetry = canRetry && download->url().isValid() && !download->url().isLocalFile();

        connect(m_pause, &QToolButton::clicked, download, &Download::pause);
        connect(m_resume, &QToolButton::clicked, download, &Download::resume);
        connect(m_cancel, &QToolButton::clicked, download, &Download::cancel);
        connect(m_folder, &QToolButton::clicked, this, [this] {
            if (m_download)
                showInFolder(m_download->path());
        });
        connect(m_retry, &QToolButton::clicked, this, [this] {
            if (onRetry)
                onRetry();
        });
        connect(m_remove, &QToolButton::clicked, this, [this] {
            if (m_download)
                Downloads::instance()->remove(m_download);
        });
        refresh();
    }

    std::function<void()> onOpen;
    std::function<void()> onRetry;

    // Shows the download's current state; true if the row's height may have changed.
    bool refresh()
    {
        Download *d = m_download;
        if (!d)
            return false;
        const bool running = d->state() == Download::InProgress;
        const bool available = d->fileExists();
        const bool barBefore = !m_bar->isHidden();

        // The icon: the file's own once it's there; grayed when it's gone or never arrived.
        if (m_iconState != int(d->state()) * 2 + available) {
            m_iconState = int(d->state()) * 2 + available;
            const QIcon icon = d->icon();
            m_icon->setPixmap(icon.pixmap(QSize(kFileIcon, kFileIcon), devicePixelRatioF(),
                                          running || available ? QIcon::Normal : QIcon::Disabled));
        }
        const QColor muted = palette().color(QPalette::PlaceholderText);
        m_name->setColor(running || available ? QColor() : muted);

        QString status;
        QColor color = muted;
        switch (d->state()) {
        case Download::InProgress: {
            const qint64 got = d->receivedBytes();
            const qint64 total = d->totalBytes();
            QStringList parts;
            if (d->isPaused())
                parts << tr("En pausa");
            parts << (total > 0 ? tr("%1 / %2").arg(formatBytes(got), formatBytes(total)) : formatBytes(got));
            if (!d->isPaused() && d->bytesPerSecond() > 0) {
                parts << tr("%1/s").arg(formatBytes(d->bytesPerSecond()));
                if (total > got)
                    parts << timeLeft((total - got) / d->bytesPerSecond());
            }
            status = parts.join(QStringLiteral(" · "));
            if (total > 0) {
                m_bar->setRange(0, 1000);
                m_bar->setValue(int(std::clamp<qint64>(got * 1000 / total, 0, 1000)));
            } else {
                m_bar->setRange(0, 0); // busy
            }
            break;
        }
        case Download::Completed:
            if (available) {
                status = formatBytes(d->totalBytes());
                if (!d->url().host().isEmpty())
                    status += QStringLiteral(" · ") + d->url().host();
            } else {
                status = tr("Archivo eliminado");
            }
            break;
        case Download::Cancelled:
            status = tr("Cancelada");
            break;
        case Download::Interrupted:
            status = tr("Error en la descarga");
            color = Bubble::error;
            break;
        }
        m_status->setText(status);
        m_status->setColor(color);

        m_bar->setVisible(running);
        m_pause->setVisible(running && !d->isPaused());
        m_resume->setVisible(running && d->isPaused());
        m_cancel->setVisible(running);
        m_folder->setVisible(available);
        m_retry->setVisible(!running && !available && m_canRetry);
        m_remove->setVisible(!running);
        setCursor(available ? Qt::PointingHandCursor : Qt::ArrowCursor);
        setToolTip(available ? QDir::toNativeSeparators(d->path()) : d->fileName());
        return barBefore != running;
    }

protected:
    void mouseReleaseEvent(QMouseEvent *event) override
    {
        if (event->button() == Qt::LeftButton && rect().contains(event->position().toPoint()) && m_download
            && m_download->fileExists() && onOpen)
            onOpen();
        QFrame::mouseReleaseEvent(event);
    }

private:
    QPointer<Download> m_download;
    bool m_canRetry = false;
    int m_iconState = -1;
    QLabel *m_icon;
    ElidedLabel *m_name;
    ElidedLabel *m_status;
    QProgressBar *m_bar;
    QToolButton *m_pause, *m_resume, *m_retry, *m_folder, *m_cancel, *m_remove;
};

} // namespace

// ---- DownloadsBubble ----

DownloadsBubble::DownloadsBubble(QWidget *window, QWidget *anchor, DownloadSource source,
                                 std::function<void(const QUrl &)> retry)
    : Bubble(window, anchor, kWidth)
    , m_source(std::move(source))
    , m_retry(std::move(retry))
{
    rebuild();
    // Downloads added or removed: the list again (their progress updates each row).
    connect(Downloads::instance(), &Downloads::listChanged, this, [this] {
        rebuild();
        place();
    });
}

void DownloadsBubble::rebuild()
{
    QWidget *content = newContent();
    auto *box = new QVBoxLayout(content);
    box->setContentsMargins(6, 6, 6, 6);
    box->setSpacing(2);

    auto *title = new QLabel(tr("Descargas"), content);
    QFont f = title->font();
    f.setBold(true);
    title->setFont(f);
    title->setContentsMargins(8, 4, 8, 4);
    box->addWidget(title);

    const QList<Download *> list = m_source ? m_source() : QList<Download *>();
    bool anyFinished = false;
    if (list.isEmpty()) {
        auto *empty = new QLabel(tr("No hay descargas"), content);
        empty->setAlignment(Qt::AlignCenter);
        empty->setContentsMargins(0, 18, 0, 18);
        empty->setStyleSheet(QStringLiteral("color:palette(placeholder-text);"));
        box->addWidget(empty);
    } else {
        auto *area = new QScrollArea(content);
        area->setObjectName(QStringLiteral("downloadsArea"));
        area->setFrameShape(QFrame::NoFrame);
        area->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        area->setWidgetResizable(true);
        area->setStyleSheet(QStringLiteral("#downloadsArea, #downloadsList{background:transparent;}"));
        area->viewport()->setAutoFillBackground(false);
        auto *inner = new QWidget;
        inner->setObjectName(QStringLiteral("downloadsList"));
        auto *rows = new QVBoxLayout(inner);
        rows->setContentsMargins(0, 0, 0, 0);
        rows->setSpacing(1);
        // Fits the list's height to its rows, up to kMaxListHeight.
        auto fit = [area, inner] {
            inner->layout()->activate();
            area->setFixedHeight(std::min(inner->sizeHint().height(), kMaxListHeight));
        };
        for (auto it = list.crbegin(); it != list.crend(); ++it) { // newest first
            Download *d = *it;
            anyFinished |= d->isFinished();
            auto *row = new DownloadRow(d, bool(m_retry), inner);
            const QString path = d->path();
            row->onOpen = [this, path] {
                close();
                QDesktopServices::openUrl(QUrl::fromLocalFile(path));
            };
            const QPointer<Download> download = d;
            row->onRetry = [this, download] {
                if (!download)
                    return;
                const QUrl url = download->url();
                Downloads::instance()->remove(download);
                m_retry(url);
            };
            connect(d, &Download::changed, row, [this, row, fit] {
                if (row->refresh()) {
                    fit();
                    place();
                }
            });
            rows->addWidget(row);
        }
        area->setWidget(inner);
        fit();
        box->addWidget(area);
    }

    box->addWidget(separator(content, QStringLiteral(" margin:4px 6px;")));
    auto footerButton = [content, box](const QIcon &icon, const QString &text) {
        auto *button = new QPushButton(icon, text, content);
        button->setStyleSheet(rowStyle());
        button->setIconSize(QSize(16, 16));
        button->setCursor(Qt::PointingHandCursor);
        button->setFocusPolicy(Qt::NoFocus);
        button->setMinimumHeight(30);
        box->addWidget(button);
        return button;
    };
    QPushButton *open = footerButton(LineIcons::icon(LineIcons::Kind::Folder), tr("Abrir carpeta de descargas"));
    connect(open, &QPushButton::clicked, this, [this] {
        close();
        QDesktopServices::openUrl(QUrl::fromLocalFile(WebProfile::downloadPath()));
    });
    QPushButton *all = footerButton(LineIcons::icon(LineIcons::Kind::List),
                                    tr("Ver todas las descargas"));
    connect(all, &QPushButton::clicked, this, [this] {
        close();
        emit showAllRequested();
    });
    QPushButton *clear = footerButton(LineIcons::icon(LineIcons::Kind::Trash),
                                      tr("Borrar la lista de descargas"));
    clear->setEnabled(anyFinished);
    connect(clear, &QPushButton::clicked, this, [this] {
        // Later: the list is rebuilt, and this button deleted, when it changes.
        QTimer::singleShot(0, this, [this] { Downloads::instance()->removeFinished(m_source()); });
    });
}

// ---- DownloadsButton ----

DownloadsButton::DownloadsButton(DownloadSource source, QWidget *parent)
    : QToolButton(parent)
    , m_source(std::move(source))
    , m_spinTimer(new QTimer(this))
{
    m_spinTimer->setInterval(40);
    connect(m_spinTimer, &QTimer::timeout, this, [this] {
        m_spin = (m_spin + 12) % 360;
        update();
    });
    connect(Downloads::instance(), &Downloads::progressChanged, this, &DownloadsButton::updateProgress);
    connect(Downloads::instance(), &Downloads::downloadFinished, this, [this](Download *d) {
        if (d->state() == Download::Completed && m_source().contains(d)) {
            m_unseen = true;
            update();
        }
    });
    updateProgress();
}

void DownloadsButton::markSeen()
{
    if (m_unseen) {
        m_unseen = false;
        update();
    }
}

void DownloadsButton::updateProgress()
{
    qint64 got = 0, total = 0;
    int running = 0;
    bool unknown = false;
    for (Download *d : m_source()) {
        if (d->state() != Download::InProgress)
            continue;
        ++running;
        if (d->totalBytes() > 0) {
            got += d->receivedBytes();
            total += d->totalBytes();
        } else {
            unknown = true;
        }
    }
    m_active = running > 0;
    m_progress = unknown || total <= 0 ? -1 : qreal(got) / total;
    const bool spin = m_active && m_progress < 0;
    if (spin != m_spinTimer->isActive())
        spin ? m_spinTimer->start() : m_spinTimer->stop();
    setToolTip(running ? tr("Descargas: %1 en curso").arg(running) : tr("Descargas"));
    update();
}

void DownloadsButton::paintEvent(QPaintEvent *event)
{
    QToolButton::paintEvent(event);
    if (!m_active && !m_unseen)
        return;
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    if (m_active) {
        const int side = std::min(width(), height()) - 4;
        const QRectF ring(QPointF((width() - side) / 2.0 + 1, (height() - side) / 2.0 + 1), QSizeF(side - 2, side - 2));
        p.setPen(QPen(QColor(128, 128, 128, 80), 2));
        p.drawEllipse(ring);
        p.setPen(QPen(Bubble::accent, 2, Qt::SolidLine, Qt::RoundCap));
        if (m_progress >= 0)
            p.drawArc(ring, 90 * 16, -int(std::max<qreal>(m_progress, 0.02) * 360 * 16));
        else
            p.drawArc(ring, (90 - m_spin) * 16, -100 * 16);
    } else {
        p.setPen(Qt::NoPen);
        p.setBrush(Bubble::accent);
        p.drawEllipse(QPointF(width() - 7, 7), 3.5, 3.5);
    }
}
