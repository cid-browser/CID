#pragma once

#include <QByteArray>
#include <QObject>
#include <QUrl>

#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

class QNetworkAccessManager;

// Ad and tracker blocker using EasyList lists (Adblock Plus network rules).
//  - Whole-domain rules (||domain^): 64-bit hashes in sorted vectors.
//  - Rules with path or type (||domain/path, ||domain^$script): indexed by domain.
//  - Generic rules (/fbevents.js): indexed by a keyword from the pattern; on each
//    request only rules whose keywords appear in the URL are checked (like uBlock).
//  - uBlock's scriptlets ("##+js(…)"): packed for renderers, which run them in the
//    pages (see scriptlets.h), as Brave does.
//  - uBlock's redirects ("$redirect=noop.js"): some blocked requests get one of uBlock's
//    neutral resources instead of failing, as in uBlock and Brave. Sites that check for
//    an ad blocker (YouTube) watch whether their ad scripts and requests fail.
class AdBlock : public QObject
{
    Q_OBJECT
public:
    static AdBlock *instance();

    // Loads the saved lists (in the background) and schedules their update.
    void start();

    bool isEnabled() const { return m_enabled.load(std::memory_order_relaxed); }
    void setEnabled(bool enabled);

    // One of uBlock's neutral resources (an empty script, a 1x1 GIF…). None: no mimeType.
    struct Redirect {
        QByteArray mimeType;
        QByteArray body;
    };

    // Should this request be blocked? firstParty is the page making it; resourceType, CEF's
    // (cef_resource_type_t). Thread-safe: CEF asks on its IO thread. If it is blocked and
    // the lists say so, *redirect is what to answer it with instead of failing it.
    bool shouldBlock(const QUrl &url, const QUrl &firstParty, int resourceType, Redirect *redirect = nullptr);

    // Element hiding (the lists' "##" rules), as CSS that hides what they select. For a
    // page of this host: its site's rules and the generic ones every page gets.
    // *none: the site has no element hiding at all ($elemhide).
    QByteArray cosmeticForPage(const QByteArray &host, bool *none = nullptr) const;
    // The generic rules for elements with these classes (".name") or ids ("#name"),
    // those found in the page: most need one, and are only sent where it is present.
    QByteArray cosmeticForTokens(const QByteArray &host, const QList<QByteArray> &tokens) const;

    // Are these hosts of different sites (by registrable domain)?
    static bool isThirdParty(const QByteArray &host, const QByteArray &pageHost);

    // Until the saved lists are loaded at start-up nothing could be blocked: requests
    // wait for them. Returns true if they are loaded; if not, false, and run() is called
    // (on another thread) once they are, or after a few seconds at most.
    bool whenRulesLoaded(std::function<void()> run);

    quint64 blockedCount() const { return m_blocked.load(std::memory_order_relaxed); }

    // The scriptlets for renderers (scriptlets.h: pack()) and a number that changes with
    // them (new lists, the blocker turned on or off). No pack while the blocker is off.
    std::pair<int, std::shared_ptr<const std::string>> scriptlets() const;

    struct Pattern {
        QByteArray text;          // ABP pattern in lowercase: * anything, ^ separator, | end
        quint32 types = 0;        // resource types it applies to (0 = all)
        bool thirdParty = false;  // only if the request is cross-site
        bool firstParty = false;  // only if it is not
        bool exception = false;   // @@: allows instead of blocking
        bool anchorStart = false; // generic with leading '|': must start the URL
        // $domain=: pages it applies to (includes) and doesn't (excludes), as hashes in
        // Rules::domains from domainsAt on: first the includes, then the excludes.
        quint16 includes = 0;
        quint16 excludes = 0;
        quint32 domainsAt = 0;
        // $redirect=name / $redirect-rule=name: Rules::resources[resource - 1] answers the
        // request. redirect= also blocks; redirect-rule= only redirects what other rules
        // block. An exception with either (kNoRedirect) cancels redirects instead.
        quint16 resource = 0;
        bool redirectOnly = false;
        qint8 priority = 0; // "name:5": the highest wins
    };
    static constexpr quint16 kNoRedirect = 0xffff;

    using Index = std::vector<std::pair<size_t, quint32>>; // (hash, index into patterns), sorted

    // Element hiding rules. Selector i is text[at[i], at[i + 1]).
    struct Cosmetic {
        QByteArray text;
        std::vector<quint32> at;
        Index generic;                       // generic, by the ".class"/"#id" they need
        std::vector<quint32> genericAlways;  // generic that need neither: on every page
        Index specific;                      // site rules, by domain
        std::vector<std::pair<QByteArray, quint32>> entities; // "name." of name.* rules
        std::vector<std::pair<size_t, size_t>> exceptions;   // (domain, selector) #@#, sorted
        std::vector<size_t> genericHide;     // sites without generic rules ($generichide)
        std::vector<size_t> elemHide;        // sites without any ($elemhide)
    };

    struct Rules {
        std::vector<size_t> block;   // ||domain^
        std::vector<size_t> block3p; // ||domain^$third-party
        std::vector<size_t> allow;   // @@||domain^
        std::vector<Pattern> patterns;
        Index byDomain; // patterns that follow ||domain
        Index byToken;  // generic patterns, by keyword
        std::vector<size_t> domains; // see Pattern::domainsAt
        std::vector<Redirect> resources; // see Pattern::resource
        Cosmetic cosmetic;
        std::shared_ptr<const std::string> scriptlets; // packed, see scriptlets()
    };

signals:
    void enabledChanged(bool enabled);
    void rulesChanged();
    void scriptletsChanged(); // see scriptlets()

private:
    AdBlock();
    void loadCached();
    void updateLists();
    void rulesLoaded();

    std::atomic<bool> m_enabled{true};
    bool m_started = false;
    bool m_updating = false; // lists being downloaded
    std::atomic<int> m_scriptletsVersion{0};
    std::atomic<quint64> m_blocked{0};
    std::atomic<std::shared_ptr<const Rules>> m_rules; // replaced whole when the lists change
    std::mutex m_waitingMutex;
    bool m_loaded = false; // the saved lists, once (under m_waitingMutex)
    std::vector<std::function<void()>> m_waiting; // requests, until then
    QNetworkAccessManager *m_network = nullptr;
};
