#include "vpnpopup.h"
#include "vpn.h"
#include "flags.h"

#include <QAbstractButton>
#include <QHBoxLayout>
#include <QLabel>
#include <QPainter>
#include <QPushButton>
#include <QToolButton>
#include <QVBoxLayout>

namespace {

constexpr int kWidth = 290;

// Phone-style toggle switch.
class Switch : public QAbstractButton
{
public:
    explicit Switch(QWidget *parent = nullptr)
        : QAbstractButton(parent)
    {
        setCheckable(true);
        setCursor(Qt::PointingHandCursor);
        setFixedSize(38, 22);
    }

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        QColor track = isChecked() ? Bubble::accent : QColor(128, 128, 128, 150);
        if (!isEnabled())
            track.setAlphaF(0.4);
        p.setPen(Qt::NoPen);
        p.setBrush(track);
        p.drawRoundedRect(rect(), height() / 2.0, height() / 2.0);
        p.setBrush(Qt::white);
        const int d = height() - 6;
        p.drawEllipse(isChecked() ? width() - d - 3 : 3, 3, d, d);
    }
};

} // namespace

VpnPopup::VpnPopup(QWidget *window, QWidget *anchor)
    : Bubble(window, anchor, kWidth)
{
    rebuild();
    connect(Vpn::instance(), &Vpn::stateChanged, this, &VpnPopup::rebuild);
}

void VpnPopup::rebuild()
{
    // The content is rebuilt from scratch (the old one is deleted later: the state change
    // may come from one of its buttons that's still handling the click).
    QWidget *content = newContent();

    Vpn *vpn = Vpn::instance();
    auto *box = new QVBoxLayout(content);
    box->setContentsMargins(14, 10, 14, 12);
    box->setSpacing(6);

    // Header: title and switch.
    auto *header = new QHBoxLayout;
    auto *title = new QLabel(tr("VPN"), content);
    QFont bold = title->font();
    bold.setBold(true);
    bold.setPointSizeF(bold.pointSizeF() * 1.15);
    title->setFont(bold);
    header->addWidget(title);
    header->addStretch();
    auto *toggle = new Switch(content);
    toggle->setChecked(vpn->isEnabled());
    toggle->setToolTip(vpn->isEnabled() ? tr("Desactivar") : tr("Activar"));
    connect(toggle, &QAbstractButton::clicked, vpn, [vpn](bool on) { vpn->setEnabled(on); });
    header->addWidget(toggle);
    box->addLayout(header);

    // Status.
    QString status;
    Tone tone = Tone::Muted;
    switch (vpn->state()) {
    case Vpn::State::Off:
        status = tr("Desactivada: navegas con tu conexión normal.");
        break;
    case Vpn::State::Connecting:
        status = vpn->statusText(); // with Tor, the progress
        tone = Tone::Accent;
        break;
    case Vpn::State::On:
        status = tr("Conectada · %1\nIP %2").arg(vpn->exitCountry(), vpn->exitIp());
        tone = Tone::Accent;
        break;
    case Vpn::State::Error:
        status = vpn->statusText() + tr("\nSin conexión para no salir sin VPN.");
        tone = Tone::Error;
        break;
    }
    box->addWidget(statusLabel(status, tone, content));

    box->addSpacing(2);
    box->addWidget(separator(content));

    // Countries: the Tor ones (built in) and imported WireGuard servers.
    const QList<Vpn::Server> servers = vpn->servers();
    const QString current = vpn->currentServer();
    const QString rowStyle = Bubble::rowStyle();
    bool torCaption = false, wgCaption = false;
    for (const Vpn::Server &server : servers) {
        if (server.tor && !torCaption) {
            box->addWidget(smallLabel(tr("Tor · gratis y sin cuenta, algo más lento"), content));
            torCaption = true;
        } else if (!server.tor && !wgCaption) {
            box->addSpacing(4);
            box->addWidget(smallLabel(tr("Tus servidores WireGuard"), content));
            wgCaption = true;
        }
        auto *row = new QHBoxLayout;
        row->setSpacing(2);
        const bool selected = server.id == current;
        auto *pick = new QPushButton(server.label, content);
        pick->setIcon(Flags::icon(server.country)); // a globe for "any country"
        pick->setIconSize(QSize(21, 14));
        pick->setStyleSheet(rowStyle + (selected ? QStringLiteral("QPushButton{font-weight:bold;}") : QString()));
        pick->setCursor(Qt::PointingHandCursor);
        pick->setToolTip(tr("Salir por aquí"));
        const QString id = server.id;
        connect(pick, &QPushButton::clicked, vpn, [vpn, id] { vpn->selectServer(id); });
        row->addWidget(pick, 1);
        if (selected)
            row->addWidget(checkMark(content));
        if (!server.tor) {
            auto *remove = new QToolButton(content);
            remove->setText(QStringLiteral("×"));
            remove->setAutoRaise(true);
            remove->setToolTip(tr("Quitar este servidor"));
            remove->setCursor(Qt::PointingHandCursor);
            connect(remove, &QToolButton::clicked, vpn, [vpn, id] { vpn->removeServer(id); });
            row->addWidget(remove);
        }
        box->addLayout(row);
    }

    auto *add = new QPushButton(tr("＋  Añadir servidor WireGuard…"), content);
    add->setToolTip(tr("Ficheros .conf de ProtonVPN, Mullvad… Más rápidos que Tor."));
    add->setStyleSheet(rowStyle + QStringLiteral("QPushButton{color:%1;}").arg(accent.name()));
    add->setCursor(Qt::PointingHandCursor);
    connect(add, &QPushButton::clicked, this, [this] {
        close();
        emit addRequested();
    });
    box->addWidget(add);

    place(); // on resize, keep it in place
}
