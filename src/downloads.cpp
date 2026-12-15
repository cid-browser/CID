#include "downloads.h"
#include "lineicons.h"
#include "settings.h"
#include "webprofile.h"

#include <QApplication>
#include <QDesktopServices>
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocale>
#include <QProcess>
#include <QSaveFile>
#include <QTimer>

#include <algorithm>

#ifdef Q_OS_WIN
#include <string>
#include <windows.h>
#include <shlobj.h>
#endif

namespace {

constexpr int kMaxSaved = 100; // downloads kept in the history

QString historyFile()
{
    return dataPath(QStringLiteral("downloads.json"));
}

const char *stateName(Download::State state)
{
    switch (state) {
    case Download::Completed: return "completed";
    case Download::Cancelled: return "cancelled";
    default: return "interrupted";
    }
}

} // namespace

QString formatBytes(qint64 bytes)
{
    return QLocale().formattedDataSize(std::max<qint64>(bytes, 0), 1, QLocale::DataSizeTraditionalFormat);
}

// Opens the file's folder with the file selected, where the system allows it.
void showInFolder(const QString &path)
{
    const QString folder = QFileInfo(path).absolutePath();
#ifdef Q_OS_WIN
    // Through the shell, not by starting explorer.exe: that would be a child of CID, and the
    // folder window (with whatever is started from it, such as CID's installer) would then go
    // down with CID's process tree when the installer closes CID.
    const std::wstring native = QDir::toNativeSeparators(path).toStdWString();
    PIDLIST_ABSOLUTE item = nullptr;
    if (SUCCEEDED(SHParseDisplayName(native.c_str(), nullptr, &item, 0, nullptr))) {
        const HRESULT result = SHOpenFolderAndSelectItems(item, 0, nullptr, 0);
        ILFree(item);
        if (SUCCEEDED(result))
            return;
    }
#else
    // The file manager's D-Bus interface (Dolphin, Nautilus, Nemo…); if it doesn't answer, the folder.
    auto *process = new QProcess(qApp);
    QObject::connect(process, &QProcess::finished, process, [process, folder](int code, QProcess::ExitStatus status) {
        if (code != 0 || status != QProcess::NormalExit)
            QDesktopServices::openUrl(QUrl::fromLocalFile(folder));
        process->deleteLater();
    });
    QObject::connect(process, &QProcess::errorOccurred, process, [process, folder](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart) {
            QDesktopServices::openUrl(QUrl::fromLocalFile(folder));
            process->deleteLater();
        }
    });
    process->start(QStringLiteral("dbus-send"),
                   {QStringLiteral("--session"), QStringLiteral("--print-reply"),
                    QStringLiteral("--dest=org.freedesktop.FileManager1"), QStringLiteral("--type=method_call"),
                    QStringLiteral("/org/freedesktop/FileManager1"),
                    QStringLiteral("org.freedesktop.FileManager1.ShowItems"),
                    QStringLiteral("array:string:") + QUrl::fromLocalFile(path).toString(QUrl::FullyEncoded),
                    QStringLiteral("string:")});
    return;
#endif
    QDesktopServices::openUrl(QUrl::fromLocalFile(folder));
}

// ---- Download ----

QIcon Download::icon() const
{
    // Drawn by CID from the file type, so it looks the same on every system and theme.
    return LineIcons::fileIcon(fileName());
}


bool Download::fileExists() const
{
    return m_state == Completed && QFileInfo::exists(path());
}

void Download::pause()
{
    if (m_control && m_state == InProgress && !m_paused) {
        m_control->Pause();
        m_paused = true;
        m_speed = 0;
        emit changed();
    }
}

void Download::resume()
{
    if (m_control && m_state == InProgress && m_paused) {
        m_control->Resume();
        m_paused = false;
        emit changed();
    }
}

void Download::cancel()
{
    if (m_control && m_state == InProgress)
        m_control->Cancel(); // OnDownloadUpdated then reports it cancelled
}

void Download::update(CefRefPtr<CefDownloadItem> item, CefRefPtr<CefDownloadItemCallback> control)
{
    m_control = control;
    m_received = item->GetReceivedBytes();
    m_total = item->GetTotalBytes();
    m_paused = item->IsPaused();
    m_speed = m_paused ? 0 : item->GetCurrentSpeed();
    const State before = m_state;
    if (item->IsComplete())
        m_state = Completed;
    else if (item->IsCanceled())
        m_state = Cancelled;
    else if (item->IsInterrupted())
        m_state = Interrupted;
    if (m_state != InProgress) {
        m_control = nullptr;
        m_speed = 0;
        m_paused = false;
        if (m_state == Completed)
            m_total = m_received;
    }
    emit changed();
    emit Downloads::instance()->progressChanged();
    if (before == InProgress && m_state != InProgress) {
        emit finished();
        emit Downloads::instance()->downloadFinished(this);
        Downloads::instance()->scheduleSave();
    }
}

// ---- Downloads ----

Downloads *Downloads::instance()
{
    static Downloads *downloads = new Downloads;
    return downloads;
}

Downloads::Downloads()
    : QObject(qApp)
{
    load();
    // Whatever is pending is written before quitting (downloads in progress, as interrupted).
    connect(qApp, &QCoreApplication::aboutToQuit, this, [this] {
        if (m_savePending)
            save();
    });
}

QList<Download *> Downloads::visibleTo(const WebProfile *profile) const
{
    const bool incognito = profile && profile->isOffTheRecord();
    QList<Download *> result;
    for (Download *d : m_list)
        if (incognito ? d->m_offTheRecord && d->m_profile == profile : !d->m_offTheRecord)
            result.append(d);
    return result;
}

Download *Downloads::newDownload()
{
    auto *d = new Download(this);
    d->m_id = ++m_lastId;
    return d;
}

Download *Downloads::find(int id) const
{
    for (Download *d : m_list)
        if (d->m_id == id)
            return d;
    return nullptr;
}

Download *Downloads::create(const QString &directory, const QString &fileName, const QUrl &url, WebProfile *profile)
{
    Download *d = newDownload();
    d->m_directory = directory;
    d->m_fileName = fileName;
    d->m_url = url;
    d->m_started = QDateTime::currentDateTime();
    d->m_offTheRecord = !profile || profile->isOffTheRecord();
    d->m_profile = profile;
    if (d->m_offTheRecord && profile) {
        // The incognito window has closed: nothing of it is kept.
        connect(profile, &QObject::destroyed, d, [this, d] { remove(d); });
    }
    m_list.append(d);
    emit listChanged();
    emit progressChanged();
    if (!d->m_offTheRecord)
        scheduleSave();
    return d;
}

void Downloads::remove(Download *download)
{
    if (!m_list.removeOne(download))
        return;
    if (download->m_state == Download::InProgress && download->m_control)
        download->m_control->Cancel();
    const bool saved = !download->m_offTheRecord;
    download->deleteLater();
    emit listChanged();
    emit progressChanged();
    if (saved)
        scheduleSave();
}

void Downloads::removeFinished(const QList<Download *> &downloads)
{
    bool any = false;
    for (Download *d : downloads) {
        if (d->isFinished() && m_list.contains(d)) {
            m_list.removeOne(d);
            d->deleteLater();
            any = true;
        }
    }
    if (!any)
        return;
    emit listChanged();
    emit progressChanged();
    scheduleSave();
}

void Downloads::load()
{
    const QJsonArray entries = QJsonDocument::fromJson(readFile(historyFile())).array();
    for (const QJsonValue &value : entries) {
        const QJsonObject o = value.toObject();
        Download *d = newDownload();
        d->m_fileName = o.value(QLatin1String("name")).toString();
        d->m_directory = o.value(QLatin1String("dir")).toString();
        d->m_url = QUrl(o.value(QLatin1String("url")).toString());
        d->m_total = qint64(o.value(QLatin1String("total")).toDouble());
        d->m_received = qint64(o.value(QLatin1String("received")).toDouble());
        d->m_started = QDateTime::fromString(o.value(QLatin1String("started")).toString(), Qt::ISODate);
        const QString state = o.value(QLatin1String("state")).toString();
        d->m_state = state == QLatin1String("completed")   ? Download::Completed
                     : state == QLatin1String("cancelled") ? Download::Cancelled
                                                           : Download::Interrupted;
        if (d->m_fileName.isEmpty())
            delete d;
        else
            m_list.append(d);
    }
}

void Downloads::scheduleSave()
{
    if (m_savePending)
        return;
    m_savePending = true;
    QTimer::singleShot(1000, this, [this] {
        if (m_savePending)
            save();
    });
}

void Downloads::save()
{
    m_savePending = false;
    QJsonArray entries;
    for (Download *d : m_list) {
        if (d->m_offTheRecord)
            continue;
        QJsonObject o;
        o.insert(QLatin1String("name"), d->m_fileName);
        o.insert(QLatin1String("dir"), d->m_directory);
        o.insert(QLatin1String("url"), d->m_url.toString());
        o.insert(QLatin1String("total"), double(d->m_total));
        o.insert(QLatin1String("received"), double(d->m_received));
        o.insert(QLatin1String("started"), d->m_started.toString(Qt::ISODate));
        // One still under way doesn't survive CID closing: it's kept as interrupted.
        o.insert(QLatin1String("state"), QLatin1String(stateName(d->m_state)));
        entries.append(o);
    }
    while (entries.size() > kMaxSaved)
        entries.removeFirst();
    QDir().mkpath(QFileInfo(historyFile()).absolutePath());
    QSaveFile file(historyFile());
    if (file.open(QIODevice::WriteOnly)) {
        file.write(QJsonDocument(entries).toJson(QJsonDocument::Compact));
        file.commit();
    }
}
