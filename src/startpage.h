#pragma once

#include <QUrl>
#include <QObject>

#include "schemejob.h"

class WebProfile;

// CID internal pages (cid: scheme), served from the program's resources with no
// network: they open instantly and work offline.
//  - cid:inicio      start page: the icon and a search box (the engine chosen in Settings).
//  - cid:historial   history, like Brave's: grouped by day, with search.
//  - cid:marcadores  bookmarks: rename, remove and reorder by dragging.
//  - cid:descargas   downloads, like Brave's: grouped by day, with search, live progress.
//  - cid:contrasenas saved passwords (Chromium's password manager, shown by CID).
//  - cid:importar    import and export bookmarks (Brave, Chrome… HTML file) and passwords (CSV).
//  - cid:extensiones the translator (preinstalled); Chrome extensions, when CEF allows them.
//  - cid:configuracion settings.
// Pages request data from cid:api/… with a secret key only they know (embedded
// in their HTML): a website can't read the history or touch the bookmarks.
class StartPage : public QObject
{
    Q_OBJECT
public:
    static void install(WebProfile *profile);

    static QUrl url(bool incognito = false);
    static bool isStartPage(const QUrl &url);
    static QUrl historyUrl();
    static QUrl bookmarksUrl();
    static QUrl downloadsUrl();
    static QUrl extensionsUrl();
    static QUrl settingsUrl();
    static QUrl passwordsUrl();
    static bool isLibraryPage(const QUrl &url);

    void requestStarted(SchemeJob *job);

private:
    explicit StartPage(WebProfile *profile);
    WebProfile *m_profile;
    void api(SchemeJob *job, const QString &call);
    void favicon(SchemeJob *job);
    void fileIcon(SchemeJob *job);
    void importBookmarks(SchemeJob *job);
    void exportBookmarks(SchemeJob *job);
    class Args; // cid:api/… parameters
    void extensions(SchemeJob *job, const QString &call, const Args &arg);
    void passwords(SchemeJob *job, const QString &call, const Args &arg);
    void downloads(SchemeJob *job, const QString &call, const Args &arg);
};
