#pragma once

#include <QDateTime>
#include <QIcon>
#include <QList>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QUrl>

#include "include/cef_download_handler.h"

class WebProfile;

// A file being downloaded, or downloaded before (the history is kept between sessions,
// except for incognito windows' downloads).
class Download : public QObject
{
    Q_OBJECT
public:
    enum State { InProgress, Completed, Cancelled, Interrupted };

    int id() const { return m_id; } // for cid:descargas, during this session
    QString fileName() const { return m_fileName; }
    QString directory() const { return m_directory; }
    QString path() const { return m_directory + QLatin1Char('/') + m_fileName; }
    QUrl url() const { return m_url; }
    State state() const { return m_state; }
    bool isPaused() const { return m_paused; }
    bool isFinished() const { return m_state != InProgress; }
    bool fileExists() const; // a completed download whose file is still there
    qint64 receivedBytes() const { return m_received; }
    qint64 totalBytes() const { return m_total; } // <= 0: unknown
    qint64 bytesPerSecond() const { return m_speed; }
    QDateTime started() const { return m_started; }
    // The incognito profile it belongs to (null for normal windows' downloads).
    bool isOffTheRecord() const { return m_offTheRecord; }
    WebProfile *profile() const { return m_profile; }

    QIcon icon() const; // the file type's, or the file's own once it's there

    void pause();
    void resume();
    void cancel();

signals:
    void changed();  // progress or state
    void finished(); // completed, cancelled or failed

private:
    friend class WebClient;
    friend class Downloads;
    using QObject::QObject;
    void update(CefRefPtr<CefDownloadItem> item, CefRefPtr<CefDownloadItemCallback> control);

    int m_id = 0;
    QString m_fileName;
    QString m_directory;
    QUrl m_url;
    State m_state = InProgress;
    bool m_paused = false;
    qint64 m_received = 0;
    qint64 m_total = 0;
    qint64 m_speed = 0;
    QDateTime m_started;
    bool m_offTheRecord = false;
    QPointer<WebProfile> m_profile;
    CefRefPtr<CefDownloadItemCallback> m_control; // pause, resume, cancel
};

// All the downloads, newest last. Those of normal windows are saved in downloads.json.
class Downloads : public QObject
{
    Q_OBJECT
public:
    static Downloads *instance();

    const QList<Download *> &list() const { return m_list; }
    // Those a window of `profile` shows: normal windows don't see incognito downloads, and
    // each incognito window sees only its own.
    QList<Download *> visibleTo(const WebProfile *profile) const;

    Download *create(const QString &directory, const QString &fileName, const QUrl &url, WebProfile *profile);
    Download *find(int id) const;
    void remove(Download *download); // from the list (the file stays)
    void removeFinished(const QList<Download *> &downloads);

signals:
    void listChanged();
    void progressChanged(); // any download's progress or state
    void downloadFinished(Download *download);

private:
    friend class Download;
    Downloads();
    Download *newDownload();
    void load();
    void scheduleSave();
    void save();

    QList<Download *> m_list;
    int m_lastId = 0;
    bool m_savePending = false;
};

// "12,3 MB" in the interface's language.
QString formatBytes(qint64 bytes);
// Opens the file's folder with the file selected, where the system allows it.
void showInFolder(const QString &path);
