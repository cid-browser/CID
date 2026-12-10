#include "defaultbrowser.h"
#include "browserwindow.h"
#include "bubble.h"
#include "settings.h"

#include <QApplication>
#include <QDesktopServices>
#include <QDir>
#include <QEvent>
#include <QFile>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPointer>
#include <QProcess>
#include <QPushButton>
#include <QStandardPaths>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>

#include <algorithm>

#ifdef Q_OS_WIN
#include <QOperatingSystemVersion>
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shlobj.h>
#endif

namespace DefaultBrowser {
namespace {

const auto kAskedKey = QStringLiteral("defaultBrowserAsked");

QString tr(const char *text)
{
    return QCoreApplication::translate("DefaultBrowser", text);
}

#ifdef Q_OS_WIN

// Names under which CID appears in the registry (the same in every version).
const auto kProgId = QStringLiteral("CIDHTML");
const auto kClientKey = QStringLiteral("HKEY_CURRENT_USER\\Software\\Clients\\StartMenuInternet\\CID");
const auto kProgIdKey = QStringLiteral("HKEY_CURRENT_USER\\Software\\Classes\\CIDHTML");

QString exePath()
{
    return QDir::toNativeSeparators(QCoreApplication::applicationFilePath());
}

QString openCommand()
{
    return QStringLiteral("\"%1\" \"%2\"").arg(exePath(), QStringLiteral("%1"));
}

// Registers CID as a browser for the current user (no admin rights needed):
// this is what makes it appear in Settings → Apps → Default apps.
void registerApp()
{
    const QString exe = exePath();
    const QString icon = QStringLiteral("\"%1\",0").arg(exe);
    const QString description = tr("Navegador web ligero basado en Chromium");

    QSettings progId(kProgIdKey, QSettings::NativeFormat);
    progId.setValue(QStringLiteral("Default"), tr("Documento HTML de CID"));
    progId.setValue(QStringLiteral("FriendlyTypeName"), tr("Documento HTML de CID"));
    progId.setValue(QStringLiteral("DefaultIcon/Default"), icon);
    progId.setValue(QStringLiteral("shell/open/command/Default"), openCommand());
    progId.setValue(QStringLiteral("Application/ApplicationName"), QStringLiteral("CID"));
    progId.setValue(QStringLiteral("Application/ApplicationDescription"), description);
    progId.setValue(QStringLiteral("Application/ApplicationIcon"), icon);
    progId.setValue(QStringLiteral("Application/ApplicationCompany"), QStringLiteral("CID"));
    progId.sync();

    QSettings client(kClientKey, QSettings::NativeFormat);
    client.setValue(QStringLiteral("Default"), QStringLiteral("CID"));
    client.setValue(QStringLiteral("DefaultIcon/Default"), icon);
    client.setValue(QStringLiteral("shell/open/command/Default"), QStringLiteral("\"%1\"").arg(exe));
    client.setValue(QStringLiteral("Capabilities/ApplicationName"), QStringLiteral("CID"));
    client.setValue(QStringLiteral("Capabilities/ApplicationDescription"), description);
    client.setValue(QStringLiteral("Capabilities/ApplicationIcon"), icon);
    client.setValue(QStringLiteral("Capabilities/StartMenu/StartMenuInternet"), QStringLiteral("CID"));
    for (const char *scheme : {"http", "https"})
        client.setValue(QStringLiteral("Capabilities/URLAssociations/") + QLatin1String(scheme), kProgId);
    for (const char *ext : {".htm", ".html", ".shtml", ".xht", ".xhtml", ".pdf"})
        client.setValue(QStringLiteral("Capabilities/FileAssociations/") + QLatin1String(ext), kProgId);
    client.sync();

    QSettings registered(QStringLiteral("HKEY_CURRENT_USER\\Software\\RegisteredApplications"),
                         QSettings::NativeFormat);
    registered.setValue(QStringLiteral("CID"),
                        QStringLiteral("Software\\Clients\\StartMenuInternet\\CID\\Capabilities"));
    registered.sync();

    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr); // so Windows notices right away
}

#else

bool isFlatpak()
{
    return QFile::exists(QStringLiteral("/.flatpak-info"));
}

QString desktopId()
{
    QString id = QGuiApplication::desktopFileName(); // "cid" (or CID_APP_ID's value)
    if (!id.endsWith(QLatin1String(".desktop")))
        id += QLatin1String(".desktop");
    return id;
}

// Inside the Flatpak xdg-settings can't see the host's choice: read it from the
// files the desktop writes (read-only access in the manifest). KDE keeps it in
// kdeglobals ([General] BrowserApplication), the others in mimeapps.list.
// "cid.desktop" is CID installed outside the Flatpak: still CID.
bool flatpakIsDefault()
{
    const QString config = QDir::homePath() + QLatin1String("/.config/");
    const auto isCid = [](QString id) {
        id = id.trimmed();
        if (id.startsWith(QLatin1Char('!'))) // "!command" instead of a desktop entry
            return false;
        if (!id.endsWith(QLatin1String(".desktop")))
            id += QLatin1String(".desktop");
        return id == desktopId() || id == QLatin1String("cid.desktop");
    };
    // First value of "key=" in [group] of an ini-like file, or empty.
    const auto read = [](const QString &path, const QString &group, const QString &key) {
        QFile file(path);
        if (!file.open(QIODevice::ReadOnly | QIODevice::Text))
            return QString();
        bool inGroup = false;
        while (!file.atEnd()) {
            const QString line = QString::fromUtf8(file.readLine()).trimmed();
            if (line.startsWith(QLatin1Char('[')))
                inGroup = line == QLatin1Char('[') + group + QLatin1Char(']');
            else if (inGroup && line.startsWith(key + QLatin1Char('=')))
                return line.mid(key.size() + 1).section(QLatin1Char(';'), 0, 0);
        }
        return QString();
    };
    for (const char *scheme : {"x-scheme-handler/https", "x-scheme-handler/http"}) {
        const QString id = read(config + QLatin1String("mimeapps.list"), QStringLiteral("Default Applications"),
                                QLatin1String(scheme));
        if (!id.isEmpty())
            return isCid(id);
    }
    return isCid(read(config + QLatin1String("kdeglobals"), QStringLiteral("General"),
                      QStringLiteral("BrowserApplication")));
}

// xdg-settings get/set default-web-browser; false if missing or it fails.
bool xdgSettings(const QStringList &args, QString *output = nullptr)
{
    const QString exe = QStandardPaths::findExecutable(QStringLiteral("xdg-settings"));
    if (exe.isEmpty())
        return false;
    QProcess process;
    process.start(exe, args);
    if (!process.waitForFinished(5000)) {
        process.kill();
        process.waitForFinished(500);
        return false;
    }
    if (output)
        *output = QString::fromUtf8(process.readAllStandardOutput()).trimmed();
    return process.exitStatus() == QProcess::NormalExit && process.exitCode() == 0;
}

#endif

// ---- First-run prompt ----

// Card centered over the dimmed window, like the confirmation dialogs of the CID
// pages (History, Settings…): rounded corners and pill buttons.
class Card : public QWidget
{
public:
    using QWidget::QWidget;

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        QPainterPath path;
        path.addRoundedRect(QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5), 14, 14);
        p.setPen(QPen(QColor(128, 128, 128, 115), 1));
        p.setBrush(Bubble::background(palette()));
        p.drawPath(path);
    }
};

class Prompt : public QWidget
{
public:
    explicit Prompt(QWidget *window)
        : QWidget(window)
    {
        setAttribute(Qt::WA_DeleteOnClose);
        setFocusPolicy(Qt::StrongFocus);

        m_card = new Card(this);
        m_card->setFixedWidth(440);
        auto *box = new QVBoxLayout(m_card);
        box->setContentsMargins(24, 24, 24, 20);
        box->setSpacing(0);

        auto *logo = new QLabel(m_card);
        logo->setPixmap(QApplication::windowIcon().pixmap(QSize(52, 52)));
        box->addWidget(logo);
        box->addSpacing(14);

        auto *title = new QLabel(tr("¿Hacer de CID tu navegador predeterminado?"), m_card);
        QFont bold = title->font();
        bold.setBold(true);
        bold.setPointSizeF(bold.pointSizeF() * 1.25);
        title->setFont(bold);
        title->setWordWrap(true);
        box->addWidget(title);
        box->addSpacing(8);

        QString text = tr("Los enlaces que abras desde otras aplicaciones (correo, documentos, chats…) "
                          "se abrirán en CID, con su VPN y su bloqueador de anuncios.");
        if (support() == Support::SystemSettings)
            text += QLatin1Char(' ') + tr("Se abrirá la Configuración de Windows: elige CID como navegador web.");
        auto *body = new QLabel(text, m_card);
        body->setWordWrap(true);
        body->setStyleSheet(QStringLiteral("color:palette(placeholder-text);"));
        box->addWidget(body);
        box->addSpacing(6);

        auto *hint = new QLabel(tr("Puedes cambiarlo cuando quieras en Configuración."), m_card);
        hint->setWordWrap(true);
        QFont hintFont = hint->font();
        hintFont.setPointSizeF(hintFont.pointSizeF() * 0.92);
        hint->setFont(hintFont);
        hint->setStyleSheet(QStringLiteral("color:palette(placeholder-text);"));
        box->addWidget(hint);
        box->addSpacing(22);

        auto *buttons = new QHBoxLayout;
        buttons->setSpacing(10);
        buttons->addStretch();
        auto *later = new QPushButton(tr("Ahora no"), m_card);
        later->setCursor(Qt::PointingHandCursor);
        later->setStyleSheet(QStringLiteral(
            "QPushButton{min-height:36px; padding:0 18px; border-radius:18px; background:transparent;"
            " border:1px solid rgba(128,128,128,0.45);}"
            "QPushButton:hover{background:rgba(128,128,128,0.18);}"));
        auto *accept = new QPushButton(tr("Establecer como predeterminado"), m_card);
        accept->setCursor(Qt::PointingHandCursor);
        accept->setStyleSheet(QStringLiteral(
            "QPushButton{min-height:36px; padding:0 20px; border-radius:18px; border:none;"
            " background:%1; color:white; font-weight:600;}"
            "QPushButton:hover{background:%2;}")
                                  .arg(Bubble::accent.name(), Bubble::accent.lighter(112).name()));
        buttons->addWidget(later);
        buttons->addWidget(accept);
        box->addLayout(buttons);

        connect(later, &QPushButton::clicked, this, &QWidget::close);
        connect(accept, &QPushButton::clicked, this, [this] {
            close();
            const Support how = support();
            if (!makeDefault())
                BrowserWindow::notify(tr("No se ha podido poner CID como navegador predeterminado. "
                                         "Puedes hacerlo desde la configuración del sistema."));
            else if (how == Support::SystemSettings)
                BrowserWindow::notify(tr("En la Configuración de Windows, elige CID como navegador web."));
            else
                BrowserWindow::notify(tr("CID es ahora tu navegador predeterminado."));
        });

        window->installEventFilter(this);
        setGeometry(window->rect());
        show();
        raise();
        accept->setFocus();
    }

protected:
    void resizeEvent(QResizeEvent *) override
    {
        const int w = m_card->width();
        m_card->resize(w, m_card->hasHeightForWidth() ? m_card->heightForWidth(w) : m_card->sizeHint().height());
        m_card->move((width() - m_card->width()) / 2, std::max(0, (height() - m_card->height()) / 2 - 20));
    }

    void paintEvent(QPaintEvent *) override
    {
        QPainter(this).fillRect(rect(), QColor(0, 0, 0, 140));
    }

    void mousePressEvent(QMouseEvent *event) override
    {
        if (!m_card->geometry().contains(event->position().toPoint()))
            close(); // click outside: «Ahora no» (Not now)
    }

    void keyPressEvent(QKeyEvent *event) override
    {
        if (event->key() == Qt::Key_Escape)
            close();
        else
            QWidget::keyPressEvent(event);
    }

    bool eventFilter(QObject *watched, QEvent *event) override
    {
        if (watched == parentWidget() && event->type() == QEvent::Resize)
            setGeometry(parentWidget()->rect());
        return false;
    }

private:
    QWidget *m_card;
};

} // namespace

Support support()
{
#ifdef Q_OS_WIN
    return Support::SystemSettings;
#else
    if (isFlatpak() || QStandardPaths::findExecutable(QStringLiteral("xdg-settings")).isEmpty())
        return Support::None;
    return Support::Direct;
#endif
}

bool isDefault()
{
#ifdef Q_OS_WIN
    const QSettings choice(QStringLiteral("HKEY_CURRENT_USER\\Software\\Microsoft\\Windows\\Shell\\Associations"
                                          "\\UrlAssociations\\https\\UserChoice"),
                           QSettings::NativeFormat);
    return choice.value(QStringLiteral("ProgId")).toString() == kProgId;
#else
    if (isFlatpak())
        return flatpakIsDefault();
    if (support() == Support::None)
        return false;
    QString current;
    return xdgSettings({QStringLiteral("get"), QStringLiteral("default-web-browser")}, &current)
        && current == desktopId();
#endif
}

bool makeDefault()
{
#ifdef Q_OS_WIN
    registerApp();
    // Windows 11 opens CID's page directly; Windows 10, the default apps page.
    const bool win11 = QOperatingSystemVersion::current() >= QOperatingSystemVersion::Windows11;
    return QDesktopServices::openUrl(QUrl(win11 ? QStringLiteral("ms-settings:defaultapps?registeredAppUser=CID")
                                                : QStringLiteral("ms-settings:defaultapps")));
#else
    if (support() == Support::None)
        return false;
    return xdgSettings({QStringLiteral("set"), QStringLiteral("default-web-browser"), desktopId()});
#endif
}

void refreshRegistration()
{
#ifdef Q_OS_WIN
    const QSettings progId(kProgIdKey, QSettings::NativeFormat);
    const QString command = progId.value(QStringLiteral("shell/open/command/Default")).toString();
    if (!command.isEmpty() && command != openCommand())
        registerApp();
#endif
}

void askOnFirstRun(QWidget *window)
{
    QSettings settings = appSettings();
    if (settings.value(kAskedKey, false).toBool())
        return;
    settings.setValue(kAskedKey, true); // only once, whatever the user decides
    settings.sync();
    if (support() == Support::None || isDefault())
        return;
    // A moment after opening: the window and its page show first.
    QTimer::singleShot(700, window, [window = QPointer<QWidget>(window)] {
        if (window && window->isVisible())
            new Prompt(window);
    });
}

} // namespace DefaultBrowser
