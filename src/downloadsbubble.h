#pragma once

#include "bubble.h"

#include <QToolButton>
#include <QList>
#include <QUrl>

#include <functional>

class Download;
class QTimer;

// The downloads a window shows (see Downloads::visibleTo), newest last.
using DownloadSource = std::function<QList<Download *>()>;

// The downloads panel, as in Brave: each file with its icon, a progress bar, speed and time
// left, and buttons to pause, resume, cancel, retry or show it in its folder. Click on a
// finished one to open it.
class DownloadsBubble : public Bubble
{
    Q_OBJECT
public:
    // retry: starts again the download of a URL, from the window's current tab.
    DownloadsBubble(QWidget *window, QWidget *anchor, DownloadSource source, std::function<void(const QUrl &)> retry);

signals:
    void showAllRequested(); // cid:descargas

private:
    void rebuild();

    DownloadSource m_source;
    std::function<void(const QUrl &)> m_retry;
};

// The toolbar's downloads button: a ring around the icon shows the progress of what's being
// downloaded, and a dot that something finished since the panel was last opened.
class DownloadsButton : public QToolButton
{
    Q_OBJECT
public:
    explicit DownloadsButton(DownloadSource source, QWidget *parent = nullptr);
    void markSeen(); // the panel has been opened

protected:
    void paintEvent(QPaintEvent *event) override;

private:
    void updateProgress();

    DownloadSource m_source;
    bool m_active = false;
    qreal m_progress = -1; // 0..1, or -1 if the size is unknown (the ring spins)
    bool m_unseen = false;
    int m_spin = 0;
    QTimer *m_spinTimer;
};
