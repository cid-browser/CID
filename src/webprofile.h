#pragma once

#include <QHash>
#include <QIcon>
#include <QList>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QUrl>

#include "include/cef_request_context.h"

// A browsing profile: the normal one (cookies, cache and history on disk) or an incognito
// one (all in memory), on a CEF request context: its tabs share cookies and cache, and
// it holds what CID adds to their pages.
class WebProfile : public QObject
{
    Q_OBJECT
public:
    // A script run in every page at document start. Lines "// @match <glob>" in a
    // "// ==UserScript==" header limit it to those addresses.
    struct Script {
        QString name;
        QString source;
        bool isolated = false;  // in CID's own world: the page can't see or touch it
        bool documentReady = false; // after the DOM is built, not at document start
    };

    explicit WebProfile(bool offTheRecord, QObject *parent = nullptr);
    ~WebProfile() override;

    CefRefPtr<CefRequestContext> context() const { return m_context; }
    bool isOffTheRecord() const { return m_offTheRecord; }

    QList<Script> scripts() const { return m_scripts; }
    void insertScript(const Script &script); // replaces one with the same name
    void removeScript(const QString &name);

    bool forceDark() const { return m_forceDark; }
    void setForceDark(bool on);

    static QString downloadPath();
    void deleteAllCookies();

    // The site's icon, from CID's icon cache (no network); null if unknown.
    QIcon iconForPage(const QUrl &page) const;
    void storeIcon(const QUrl &page, const QImage &image);

signals:
    void scriptsChanged();
    void forceDarkChanged(bool on);

private:
    bool m_offTheRecord;
    CefRefPtr<CefRequestContext> m_context;
    QList<Script> m_scripts;
    bool m_forceDark = false;
    QHash<QString, QIcon> m_icons; // by host
};
