#include "adblock.h"
#include "engine.h"
#include "scriptlets.h"
#include "settings.h"

#include "include/internal/cef_types.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QRegularExpression>
#include <QSaveFile>
#include <QStandardPaths>
#include <QThreadPool>
#include <QTimer>

#include <algorithm>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>

namespace {

constexpr qint64 kUpdateEverySecs = 4 * 24 * 3600;

struct FilterList {
    const char *name;
    const char *url;
    bool trusted = false; // uBlock's own: its "trusted-" scriptlets may run (as in uBlock)
    qint64 maxAgeSecs = kUpdateEverySecs;
};

constexpr FilterList kLists[] = {
    {"easylist", "https://easylist.to/easylist/easylist.txt"},
    {"easyprivacy", "https://easylist.to/easylist/easyprivacy.txt"},
    {"easylistspanish", "https://easylist-downloads.adblockplus.org/easylistspanish.txt"},
    {"ublock", "https://ublockorigin.github.io/uAssets/filters/filters.txt", true},
    {"ublock-privacy", "https://ublockorigin.github.io/uAssets/filters/privacy.txt", true},
    {"ublock-badware", "https://ublockorigin.github.io/uAssets/filters/badware.txt", true},
    // Exceptions for what the lists would break, and the fixes of the moment (YouTube's
    // ads, for one: they change every few weeks; uBlock has it expire in 8 hours).
    {"ublock-unbreak", "https://ublockorigin.github.io/uAssets/filters/unbreak.txt", true},
    {"ublock-quick-fixes", "https://ublockorigin.github.io/uAssets/filters/quick-fixes.txt", true, 8 * 3600},
    {"peterlowe", "https://pgl.yoyo.org/adservers/serverlist.php?hostformat=adblockplus&showintro=1&mimetype=plaintext"},
    // Consent and cookie notice platforms: without their scripts the notice never shows.
    {"easylist-cookie", "https://secure.fanboy.co.nz/fanboy-cookiemonster.txt"},
    // Ad, tracking and telemetry domains the lists above leave out (TikTok, Yandex,
    // Unity, device makers...): ~220k domains, ~2 MB as hashes.
    {"hagezi-pro", "https://cdn.jsdelivr.net/gh/hagezi/dns-blocklists@latest/adblock/pro.txt"},
};

constexpr int kFirstUpdateDelayMs = 5000; // don't compete with startup
constexpr int kUpdateCheckMs = 3600 * 1000; // which lists are old, while CID runs
constexpr int kMaxRulesWaitMs = 5000; // requests never wait longer for the lists at start-up

using Pattern = AdBlock::Pattern;
using Rules = AdBlock::Rules;
using Index = AdBlock::Index;

QString filtersDir()
{
    return dataPath(QStringLiteral("filters"));
}

QString listPath(const FilterList &list)
{
    return filtersDir() + QLatin1Char('/') + QLatin1String(list.name) + QStringLiteral(".txt");
}

// A list's "!#include file" (uBlock's lists are split into several), saved next to it.
// Empty if the name isn't a plain file name.
QString includePath(const FilterList &list, QByteArrayView file)
{
    if (file.isEmpty() || file.contains("..")
        || !std::all_of(file.begin(), file.end(), [](char c) {
               return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.'
                   || c == '-' || c == '_';
           }))
        return {};
    return filtersDir() + QLatin1Char('/') + QLatin1String(list.name) + QStringLiteral("--")
        + QString::fromLatin1(file);
}

// uBlock's scriptlets (scriptlets.h), as Ghostery publishes them: their latest revision
// (named by its SHA-256) is listed in the metadata.
const char kScriptletsMetadata[] = "https://cdn.ghostery.com/adblocker/resources/ublock-resources-json/metadata.json";
const char kScriptletsRevision[] = "https://cdn.ghostery.com/adblocker/resources/ublock-resources-json/%1/list.txt";
constexpr qint64 kScriptletsMaxAgeSecs = 24 * 3600;

QString scriptletsPath()
{
    return filtersDir() + QStringLiteral("/scriptlets.json");
}

// The library as saved: {"scriptlets": [...], "redirects": [...]}.
QJsonObject readLibrary()
{
    QFile file(scriptletsPath());
    if (!file.open(QIODevice::ReadOnly))
        return {};
    return QJsonDocument::fromJson(file.readAll()).object();
}

std::vector<scriptlets::Scriptlet> readScriptletLibrary(const QJsonObject &json)
{
    std::vector<scriptlets::Scriptlet> library;
    const QJsonArray all = json.value(QStringLiteral("scriptlets")).toArray();
    auto strings = [](const QJsonValue &v) {
        std::vector<std::string> out;
        for (const QJsonValue &s : v.toArray())
            out.push_back(s.toString().toStdString());
        return out;
    };
    for (const QJsonValue &v : all) {
        const QJsonObject o = v.toObject();
        scriptlets::Scriptlet s;
        s.name = o.value(QStringLiteral("name")).toString().toStdString();
        s.aliases = strings(o.value(QStringLiteral("aliases")));
        s.body = o.value(QStringLiteral("body")).toString().toStdString();
        s.dependencies = strings(o.value(QStringLiteral("dependencies")));
        s.requiresTrust = o.value(QStringLiteral("requiresTrust")).toBool();
        if (!s.name.empty() && !s.body.empty())
            library.push_back(std::move(s));
    }
    return library;
}

// uBlock's redirect resources ("noop.js", "1x1.gif"…), into rules.resources; ids: each
// name and alias, as $redirect= gives it, to its Pattern::resource.
void readResources(const QJsonObject &json, AdBlock::Rules &rules, QHash<QByteArray, quint16> &ids)
{
    for (const QJsonValue &v : json.value(QStringLiteral("redirects")).toArray()) {
        const QJsonObject o = v.toObject();
        const QByteArray name = o.value(QStringLiteral("name")).toString().toUtf8();
        // "image/gif;base64": the body is in base64 (the stubs say it twice).
        const QString type = o.value(QStringLiteral("contentType")).toString();
        const QByteArray body = o.value(QStringLiteral("body")).toString().toUtf8();
        AdBlock::Redirect r;
        r.mimeType = type.section(QLatin1Char(';'), 0, 0).trimmed().toLatin1();
        r.body = type.contains(QLatin1String(";base64")) ? QByteArray::fromBase64(body) : body;
        if (name.isEmpty() || r.mimeType.isEmpty() || rules.resources.size() >= AdBlock::kNoRedirect - 1)
            continue;
        rules.resources.push_back(std::move(r));
        const auto id = quint16(rules.resources.size());
        ids.insert(name, id);
        for (const QJsonValue &alias : o.value(QStringLiteral("aliases")).toArray())
            ids.insert(alias.toString().toUtf8(), id);
    }
}

size_t hashOf(QByteArrayView text)
{
    return qHash(text, 0);
}

bool isWordChar(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9');
}

bool isSeparator(char c)
{
    return !((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')
             || c == '_' || c == '-' || c == '.' || c == '%');
}

bool isPlainDomain(QByteArrayView d)
{
    if (d.isEmpty() || !d.contains('.'))
        return false;
    for (char c : d) {
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '-' || c == '_'))
            return false;
    }
    return true;
}

// Iterates over the chunks of 'data' separated by 'sep'; fn returns false to stop.
template <typename Fn>
void forEachToken(QByteArrayView data, char sep, Fn &&fn)
{
    qsizetype start = 0;
    while (start <= data.size()) {
        qsizetype end = data.indexOf(sep, start);
        if (end < 0)
            end = data.size();
        if (!fn(data.sliced(start, end - start)))
            return;
        start = end + 1;
    }
}

// A rule's types: one bit per CEF resource type (cef_resource_type_t). WebSocket has one
// of its own that no request carries: CEF doesn't route WebSocket requests through here.
constexpr quint32 kWebSocketBit = 1u << 30;
constexpr quint32 kUnknownTypeBit = 1u << 31; // a type CEF may add

quint32 typeBit(int resourceType)
{
    return resourceType >= 0 && resourceType < 30 ? 1u << resourceType : kUnknownTypeBit;
}

// Rule options we understand. Any other (popup, csp=, match-case…) discards the rule: such
// a block would overblock and such an exception would unblock on every site.
// *redirect: the resource of $redirect= or $redirect-rule= (*redirectRule), with its
// priority (":5") if any; empty if the rule has neither.
bool parseOptions(QByteArrayView options, AdBlock::Pattern &p, std::vector<size_t> &includes,
                  std::vector<size_t> &excludes, QByteArrayView &redirect, bool &redirectRule)
{
    struct TypeOption {
        QByteArrayView name;
        quint32 mask;
    };
    static const quint32 other = typeBit(RT_SUB_RESOURCE) | typeBit(RT_WORKER)
        | typeBit(RT_SHARED_WORKER) | typeBit(RT_PREFETCH)
        | typeBit(RT_SERVICE_WORKER)
        | kUnknownTypeBit;
    static const TypeOption typeOptions[] = {
        {"script", typeBit(RT_SCRIPT)},
        {"image", typeBit(RT_IMAGE) | typeBit(RT_FAVICON)},
        {"stylesheet", typeBit(RT_STYLESHEET)},
        {"css", typeBit(RT_STYLESHEET)},
        {"xmlhttprequest", typeBit(RT_XHR)},
        {"xhr", typeBit(RT_XHR)},
        {"subdocument", typeBit(RT_SUB_FRAME) | typeBit(RT_NAVIGATION_PRELOAD_SUB_FRAME)},
        {"frame", typeBit(RT_SUB_FRAME) | typeBit(RT_NAVIGATION_PRELOAD_SUB_FRAME)},
        {"ping", typeBit(RT_PING) | typeBit(RT_CSP_REPORT)},
        {"beacon", typeBit(RT_PING) | typeBit(RT_CSP_REPORT)},
        {"media", typeBit(RT_MEDIA)},
        {"font", typeBit(RT_FONT_RESOURCE)},
        {"object", typeBit(RT_OBJECT) | typeBit(RT_PLUGIN_RESOURCE)},
        {"websocket", kWebSocketBit},
        {"other", other},
    };

    bool ok = true;
    bool all = false;
    quint32 notTypes = 0;
    forEachToken(options, ',', [&](QByteArrayView opt) {
        if (opt == "third-party" || opt == "3p" || opt == "~first-party" || opt == "~1p") {
            p.thirdParty = true;
        } else if (opt == "first-party" || opt == "1p" || opt == "~third-party" || opt == "~3p") {
            p.firstParty = true;
        } else if (opt == "important") {
            // no effect here
        } else if (opt.startsWith("redirect=") || opt.startsWith("redirect-rule=") || opt == "redirect-rule") {
            redirectRule = opt.startsWith("redirect-rule");
            const qsizetype eq = opt.indexOf('=');
            redirect = eq < 0 ? QByteArrayView() : opt.sliced(eq + 1);
            if (redirect.isEmpty() && !p.exception)
                ok = false;
        } else if (opt == "all" || opt == "document" || opt == "doc") {
            all = true;
        } else if (opt.startsWith("domain=") || opt.startsWith("from=")) {
            // example.com|~sub.example.com. Entities (google.*) aren't supported.
            forEachToken(opt.sliced(opt.indexOf('=') + 1), '|', [&](QByteArrayView d) {
                const bool except = d.startsWith('~');
                if (except)
                    d = d.sliced(1);
                const QByteArray domain = d.toByteArray().toLower();
                ok = isPlainDomain(domain);
                (except ? excludes : includes).push_back(hashOf(domain));
                return ok;
            });
        } else {
            const bool negated = opt.startsWith('~');
            const QByteArrayView name = negated ? opt.sliced(1) : opt;
            const auto it = std::find_if(std::begin(typeOptions), std::end(typeOptions),
                                         [&](const TypeOption &t) { return t.name == name; });
            if (it == std::end(typeOptions))
                ok = false;
            else
                (negated ? notTypes : p.types) |= it->mask;
        }
        return ok;
    });
    if (all)
        p.types = 0;
    if (notTypes) { // ~script: every type but those
        p.types = (p.types ? p.types : ~0u) & ~notTypes;
        if (p.types == 0)
            return false;
    }
    if (p.thirdParty && p.firstParty)
        return false;
    return ok && includes.size() < 0xffff && excludes.size() < 0xffff;
}

// Keyword of a generic pattern: the longest alphanumeric chunk (≥ 3) bounded
// by literal separators, so it shows up whole when the URL is tokenized.
bool pickToken(QByteArrayView pattern, bool anchorStart, QByteArrayView &token)
{
    qsizetype best = 0;
    for (qsizetype i = 0, n = pattern.size(); i < n;) {
        if (!isWordChar(pattern[i])) {
            ++i;
            continue;
        }
        qsizetype j = i;
        while (j < n && isWordChar(pattern[j]))
            ++j;
        const bool leftOk = i > 0 ? pattern[i - 1] != '*' : anchorStart;
        const bool rightOk = j < n && pattern[j] != '*';
        if (leftOk && rightOk && j - i >= 3 && j - i > best) {
            best = j - i;
            token = pattern.sliced(i, j - i);
        }
        i = j;
    }
    return best > 0;
}

void addDomainRule(Rules &rules, size_t domain, const Pattern &p)
{
    if (p.text.isEmpty() && p.types == 0 && !p.firstParty && !p.includes && !p.excludes
        && !p.resource) { // whole domain, all types
        if (p.exception)
            rules.allow.push_back(domain);
        else if (p.thirdParty)
            rules.block3p.push_back(domain);
        else
            rules.block.push_back(domain);
        return;
    }
    rules.byDomain.emplace_back(domain, quint32(rules.patterns.size()));
    rules.patterns.push_back(p);
}

void sortUnique(std::vector<size_t> &v); // below

// Element hiding rules while the lists are read; then Cosmetic, compact.
struct CosmeticBuilder {
    std::unordered_map<std::string, quint32> index; // selector -> number
    std::vector<std::string> selectors;
    AdBlock::Cosmetic out;
    std::unordered_set<size_t> globalExceptions; // "#@#selector": no generic rule for it

    quint32 add(QByteArrayView selector)
    {
        auto [it, added] = index.try_emplace(std::string(selector.data(), size_t(selector.size())),
                                             quint32(selectors.size()));
        if (added)
            selectors.push_back(it->first);
        return it->second;
    }

    void finish(AdBlock::Cosmetic &cosmetic)
    {
        const auto excepted = [&](quint32 i) {
            return globalExceptions.count(hashOf(QByteArrayView(selectors[i].data(), qsizetype(selectors[i].size()))));
        };
        std::erase_if(out.generic, [&](const auto &e) { return excepted(e.second); });
        std::erase_if(out.genericAlways, excepted);
        size_t bytes = 0;
        for (const std::string &s : selectors)
            bytes += s.size();
        out.text.reserve(qsizetype(bytes));
        out.at.reserve(selectors.size() + 1);
        for (const std::string &s : selectors) {
            out.at.push_back(quint32(out.text.size()));
            out.text.append(s.data(), qsizetype(s.size()));
        }
        out.at.push_back(quint32(out.text.size()));
        std::sort(out.generic.begin(), out.generic.end());
        std::sort(out.genericAlways.begin(), out.genericAlways.end());
        out.genericAlways.erase(std::unique(out.genericAlways.begin(), out.genericAlways.end()), out.genericAlways.end());
        std::sort(out.specific.begin(), out.specific.end());
        std::sort(out.exceptions.begin(), out.exceptions.end());
        sortUnique(out.genericHide);
        sortUnique(out.elemHide);
        out.generic.shrink_to_fit();
        out.genericAlways.shrink_to_fit();
        out.specific.shrink_to_fit();
        out.exceptions.shrink_to_fit();
        cosmetic = std::move(out);
    }
};

// The selectors of a selector list ("a, b"), split at its top-level commas.
template <typename Fn>
void forEachSelector(QByteArrayView list, Fn &&fn)
{
    int depth = 0;
    char quote = 0;
    qsizetype start = 0;
    for (qsizetype i = 0; i <= list.size(); ++i) {
        const char c = i < list.size() ? list[i] : ',';
        if (quote) {
            if (c == '\\')
                ++i;
            else if (c == quote)
                quote = 0;
        } else if (c == '"' || c == '\'') {
            quote = c;
        } else if (c == '(' || c == '[') {
            ++depth;
        } else if (c == ')' || c == ']') {
            --depth;
        } else if (c == ',' && depth == 0) {
            const QByteArrayView s = list.sliced(start, i - start).trimmed();
            if (!s.isEmpty())
                fn(s);
            start = i + 1;
        }
    }
}

// The class or id an element must have for the selector to match anything: its first
// compound's ".name" or "#name" (with the dot or hash), or empty if it has none.
QByteArrayView selectorKey(QByteArrayView s)
{
    qsizetype i = 0;
    while (i < s.size() && ((s[i] >= 'a' && s[i] <= 'z') || (s[i] >= 'A' && s[i] <= 'Z') || (s[i] >= '0' && s[i] <= '9')))
        ++i; // a tag name
    if (i >= s.size() || (s[i] != '.' && s[i] != '#'))
        return {};
    const qsizetype start = i++;
    while (i < s.size() && ((s[i] >= 'a' && s[i] <= 'z') || (s[i] >= 'A' && s[i] <= 'Z') || (s[i] >= '0' && s[i] <= '9')
                            || s[i] == '-' || s[i] == '_' || uchar(s[i]) >= 0x80))
        ++i;
    if (i == start + 1 || (i < s.size() && s[i] == '\\'))
        return {}; // empty or escaped: not worth it
    return s.sliced(start, i - start);
}

// "domains##selector" (hide) or "domains#@#selector" (don't). Only plain CSS: uBlock's
// procedural selectors, scriptlets and HTML filters are left out.
void parseCosmetic(QByteArrayView line, qsizetype sep, bool exception, CosmeticBuilder &b)
{
    const QByteArrayView list = line.sliced(sep + (exception ? 3 : 2)).trimmed();
    if (list.isEmpty() || list.size() > 2000 || list.startsWith('+') || list.startsWith('^'))
        return;
    // No way out of the selector (they become "selector { display: none }").
    if (list.contains('{') || list.contains('}') || list.contains("/*"))
        return;
    static const QByteArrayView procedural[] = {
        ":-abp-", ":has-text(", ":upward(", ":xpath(", ":matches-", ":remove", ":style(", ":watch-attr(",
        ":min-text-length(", ":others(", ":if(", ":if-not(", ":nth-ancestor(", ":contains(", ":-ext-",
    };
    for (QByteArrayView p : procedural) {
        if (list.contains(p))
            return;
    }
    std::vector<QByteArray> includes, excludes;
    forEachToken(line.first(sep), ',', [&](QByteArrayView d) {
        d = d.trimmed();
        if (d.startsWith('~'))
            excludes.push_back(d.sliced(1).toByteArray().toLower());
        else if (!d.isEmpty())
            includes.push_back(d.toByteArray().toLower());
        return true;
    });
    forEachSelector(list, [&](QByteArrayView selector) {
        const size_t selectorHash = hashOf(selector);
        if (exception) {
            if (includes.empty())
                b.globalExceptions.insert(selectorHash);
            for (const QByteArray &d : includes)
                b.out.exceptions.emplace_back(hashOf(d), selectorHash);
            return;
        }
        const quint32 n = b.add(selector);
        for (const QByteArray &d : excludes)
            b.out.exceptions.emplace_back(hashOf(d), selectorHash);
        if (includes.empty()) {
            const QByteArrayView key = selectorKey(selector);
            if (key.isEmpty())
                b.out.genericAlways.push_back(n);
            else
                b.out.generic.emplace_back(hashOf(key), n);
            return;
        }
        for (const QByteArray &d : includes) {
            if (d.endsWith(".*"))
                b.out.entities.emplace_back(d.chopped(1), n); // "name."
            else
                b.out.specific.emplace_back(hashOf(d), n);
        }
    });
}

// A rule without its "badfilter" option, as the rule it cancels is written; empty if it
// has none ("||ads.example.com^$badfilter" gives "||ads.example.com^").
QByteArray badFiltered(QByteArrayView line)
{
    const qsizetype dollar = line.lastIndexOf('$');
    if (dollar < 0 || !line.sliced(dollar).contains("badfilter"))
        return {};
    QByteArray options;
    bool found = false;
    forEachToken(line.sliced(dollar + 1), ',', [&](QByteArrayView opt) {
        if (opt == "badfilter") {
            found = true;
        } else {
            if (!options.isEmpty())
                options += ',';
            options += opt;
        }
        return true;
    });
    if (!found)
        return {};
    QByteArray rule = line.first(dollar).toByteArray();
    if (!options.isEmpty())
        rule += '$' + options;
    return rule;
}

// What parseRule needs from the other lists: uBlock's redirect resources by name, and the
// rules some list cancels with $badfilter (as hashes, see badFiltered).
struct RuleContext {
    QHash<QByteArray, quint16> resources;
    std::unordered_set<size_t> badFilters;
};

void parseRule(QByteArrayView line, Rules &rules, CosmeticBuilder &cosmetic, const RuleContext &context)
{
    if (line.size() < 4 || line.front() == '!' || line.front() == '[')
        return;
    if (!context.badFilters.empty() && context.badFilters.count(hashOf(line)))
        return; // cancelled by a list, as in uBlock
    if (line.contains("#?#") || line.contains("#$#") || line.contains("#%#"))
        return; // procedural, CSS injection, scriptlets: unsupported
    if (const qsizetype at = line.indexOf("#@#"); at >= 0) {
        parseCosmetic(line, at, true, cosmetic);
        return;
    }
    if (const qsizetype at = line.indexOf("##"); at >= 0) {
        parseCosmetic(line, at, false, cosmetic);
        return;
    }
    Pattern p;
    p.exception = line.startsWith("@@");
    if (p.exception)
        line = line.sliced(2);
    // "@@||site^$generichide" / "$elemhide": no element hiding there (generic / any).
    if (p.exception && line.startsWith("||")) {
        if (const qsizetype dollar = line.lastIndexOf('$'); dollar >= 0) {
            const QByteArrayView options = line.sliced(dollar + 1);
            const bool generic = options.contains("generichide") || options.contains("ghide");
            const bool all = options.contains("elemhide") || options.contains("ehide");
            if (generic || all) {
                QByteArrayView domain = line.sliced(2, dollar - 2);
                if (domain.endsWith('^'))
                    domain.chop(1);
                const QByteArray d = domain.toByteArray().toLower();
                if (isPlainDomain(d))
                    (all ? cosmetic.out.elemHide : cosmetic.out.genericHide).push_back(hashOf(d));
                return;
            }
        }
    }

    std::vector<size_t> includes, excludes;
    if (const qsizetype dollar = line.lastIndexOf('$'); dollar >= 0) {
        QByteArrayView redirect;
        bool redirectRule = false;
        bool hasRedirect = false;
        if (!parseOptions(line.sliced(dollar + 1), p, includes, excludes, redirect, redirectRule))
            return;
        hasRedirect = redirectRule || !redirect.isEmpty();
        if (hasRedirect && p.exception) {
            // @@…$redirect-rule: no redirect there (the request stays blocked).
            p.exception = false;
            p.resource = AdBlock::kNoRedirect;
            p.redirectOnly = true;
        } else if (hasRedirect) {
            // "name" or "name:priority". An unknown resource drops the rule, as in uBlock.
            if (const qsizetype colon = redirect.lastIndexOf(':'); colon > 0) {
                bool ok = false;
                const int priority = redirect.sliced(colon + 1).toInt(&ok);
                if (ok) {
                    p.priority = qint8(std::clamp(priority, -100, 100));
                    redirect = redirect.first(colon);
                }
            }
            if (redirect == "none")
                return;
            const quint16 id = context.resources.value(redirect.toByteArray());
            if (!id)
                return;
            p.resource = id;
            p.redirectOnly = redirectRule;
        }
        line = line.first(dollar);
    }
    if (line.isEmpty())
        return;
    // Only once the rule is known to be kept (each return below drops it).
    auto attachDomains = [&] {
        p.domainsAt = quint32(rules.domains.size());
        p.includes = quint16(includes.size());
        p.excludes = quint16(excludes.size());
        rules.domains.insert(rules.domains.end(), includes.begin(), includes.end());
        rules.domains.insert(rules.domains.end(), excludes.begin(), excludes.end());
    };

    if (line.startsWith("||")) {
        // ||domain[rest]: the rest is matched against what follows the host.
        line = line.sliced(2);
        qsizetype end = 0;
        while (end < line.size() && !QByteArrayView("^/*:|?").contains(line[end]))
            ++end;
        const QByteArray domain = line.first(end).toByteArray().toLower();
        if (!isPlainDomain(domain))
            return;
        QByteArrayView rest = line.sliced(end);
        if (rest == "^" || rest == "^|" || rest == "|")
            rest = {};
        p.text = rest.toByteArray().toLower();
        attachDomains();
        addDomainRule(rules, hashOf(domain), p);
        return;
    }

    // Generic: matched against the whole URL.
    if (line.size() > 2 && line.front() == '/' && line.back() == '/')
        return; // regular expression: unsupported
    p.anchorStart = line.startsWith('|');
    if (p.anchorStart)
        line = line.sliced(1);
    p.text = line.toByteArray().toLower();
    QByteArrayView token;
    if (!pickToken(p.text, p.anchorStart, token))
        return; // without a keyword it would have to be tested on every request: discarded
    attachDomains();
    rules.byToken.emplace_back(hashOf(token), quint32(rules.patterns.size()));
    rules.patterns.push_back(p);
}

// A site of a scriptlet rule: "a.com", "name.*".
bool isSite(QByteArrayView site)
{
    if (site.endsWith(".*"))
        site.chop(2);
    return !site.isEmpty() && std::all_of(site.begin(), site.end(), [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '-' || c == '_';
    });
}

// "sites##+js(name, args…)" (run that scriptlet there) and "sites#@#+js(…)" (don't).
// False if the line isn't one.
bool parseScriptlet(QByteArrayView line, std::vector<scriptlets::Rule> &out, bool trusted)
{
    const qsizetype js = line.indexOf("#+js(");
    if (js < 1 || line.front() == '!')
        return false;
    scriptlets::Rule rule;
    rule.trusted = trusted;
    qsizetype sitesEnd = js - 1;
    if (line[js - 1] == '@' && js >= 2 && line[js - 2] == '#') {
        rule.exception = true;
        sitesEnd = js - 2;
    } else if (line[js - 1] != '#') {
        return false;
    }
    QByteArrayView inner = line.sliced(js + 5).trimmed();
    if (!inner.endsWith(')'))
        return true;
    inner.chop(1);
    rule.call = scriptlets::parseCall(std::string_view(inner.data(), size_t(inner.size())));
    if (rule.call.empty() && !rule.exception)
        return true;
    bool hadSites = false;
    forEachToken(line.first(sitesEnd), ',', [&](QByteArrayView d) {
        d = d.trimmed();
        const bool except = d.startsWith('~');
        if (except)
            d = d.sliced(1);
        if (d.isEmpty())
            return true;
        hadSites = hadSites || !except;
        const QByteArray site = d.toByteArray().toLower();
        if (isSite(site)) // others (regular expressions…) are left out
            (except ? rule.excludes : rule.includes).push_back(site.toStdString());
        return true;
    });
    if (hadSites && rule.includes.empty())
        return true; // none of its sites could be read: it must not apply to all of them
    out.push_back(std::move(rule));
    return true;
}

// uBlock's "!#if condition": the conditions as uBlock on Chromium (desktop) has them.
class Condition
{
public:
    static bool holds(QByteArrayView text)
    {
        Condition c(text);
        return c.either();
    }

private:
    explicit Condition(QByteArrayView text)
        : m_text(text)
    {
    }
    void skipSpaces()
    {
        while (m_at < m_text.size() && (m_text[m_at] == ' ' || m_text[m_at] == '\t'))
            ++m_at;
    }
    bool next(QByteArrayView token)
    {
        skipSpaces();
        if (!m_text.sliced(m_at).startsWith(token))
            return false;
        m_at += token.size();
        return true;
    }
    bool either() // a || b
    {
        bool value = both();
        while (next("||"))
            value = both() || value;
        return value;
    }
    bool both() // a && b
    {
        bool value = single();
        while (next("&&"))
            value = single() && value;
        return value;
    }
    bool single() // !a, (a), a
    {
        if (next("!"))
            return !single();
        if (next("(")) {
            const bool value = either();
            next(")");
            return value;
        }
        skipSpaces();
        const qsizetype start = m_at;
        while (m_at < m_text.size() && (isWordChar(m_text[m_at]) || m_text[m_at] == '_'))
            ++m_at;
        static const QByteArrayView yes[] = {"env_chromium", "ext_ublock", "cap_user_stylesheet"};
        const QByteArrayView name = m_text.sliced(start, m_at - start);
        return std::find(std::begin(yes), std::end(yes), name) != std::end(yes);
    }

    QByteArrayView m_text;
    qsizetype m_at = 0;
};

// The lines of a list that apply here: those of "!#if" blocks whose condition doesn't
// hold (or of their "!#else") are left out.
template <typename Fn>
void forEachActiveLine(const QByteArray &data, Fn &&fn)
{
    std::vector<std::pair<bool, bool>> blocks; // (the block around applies, its condition)
    auto active = [&] { return blocks.empty() || (blocks.back().first && blocks.back().second); };
    forEachToken(data, '\n', [&](QByteArrayView line) {
        line = line.trimmed();
        if (line.startsWith("!#if")) {
            blocks.emplace_back(active(), Condition::holds(line.sliced(4)));
        } else if (line.startsWith("!#else")) {
            if (!blocks.empty())
                blocks.back().second = !blocks.back().second;
        } else if (line.startsWith("!#endif")) {
            if (!blocks.empty())
                blocks.pop_back();
        } else if (active()) {
            fn(line);
        }
        return true;
    });
}

// The files a list includes ("!#include file"), those that apply.
QList<QByteArray> includesOf(const QByteArray &data)
{
    QList<QByteArray> files;
    forEachActiveLine(data, [&](QByteArrayView line) {
        if (line.startsWith("!#include "))
            files << line.sliced(10).trimmed().toByteArray();
    });
    return files;
}

// What the lists are read into.
struct Builder {
    Rules &rules;
    CosmeticBuilder &cosmetic;
    std::vector<scriptlets::Rule> scriptlets;
    RuleContext context;
};

void parseList(const QByteArray &data, const FilterList &list, Builder &b, bool included = false)
{
    forEachActiveLine(data, [&](QByteArrayView line) {
        if (line.startsWith("!#include ")) {
            QFile file(includePath(list, line.sliced(10).trimmed()));
            if (!included && file.open(QIODevice::ReadOnly)) // one level, as in uBlock
                parseList(file.readAll(), list, b, true);
        } else if (!parseScriptlet(line, b.scriptlets, list.trusted)) {
            parseRule(line, b.rules, b.cosmetic, b.context);
        }
    });
}

// The rules a list cancels ($badfilter), before any list is read: the cancelled rule may
// come from an earlier list.
void collectBadFilters(const QByteArray &data, const FilterList &list, std::unordered_set<size_t> &out,
                       bool included = false)
{
    forEachActiveLine(data, [&](QByteArrayView line) {
        if (line.startsWith("!#include ")) {
            QFile file(includePath(list, line.sliced(10).trimmed()));
            if (!included && file.open(QIODevice::ReadOnly))
                collectBadFilters(file.readAll(), list, out, true);
        } else if (line.contains("badfilter") && !line.startsWith('!')) {
            if (const QByteArray rule = badFiltered(line); !rule.isEmpty())
                out.insert(hashOf(rule));
        }
    });
}

void sortUnique(std::vector<size_t> &v)
{
    std::sort(v.begin(), v.end());
    v.erase(std::unique(v.begin(), v.end()), v.end());
    v.shrink_to_fit();
}

bool contains(const std::vector<size_t> &v, size_t h)
{
    return std::binary_search(v.begin(), v.end(), h);
}

// Does 'text' start with something matching 'pattern'? (ABP syntax)
bool matchAt(const char *p, const char *pe, const char *t, const char *te)
{
    while (p < pe) {
        const char c = *p;
        if (c == '*') {
            ++p;
            if (p == pe)
                return true;
            for (const char *s = t; s <= te; ++s) {
                if (matchAt(p, pe, s, te))
                    return true;
            }
            return false;
        }
        if (c == '|' && p + 1 == pe)
            return t == te;
        if (c == '^') {
            if (t != te) {
                if (!isSeparator(*t))
                    return false;
                ++t;
            }
            ++p; // ^ also matches the end of the URL
            continue;
        }
        if (t == te || *t != c)
            return false;
        ++p;
        ++t;
    }
    return true;
}

bool matchPrefix(const QByteArray &pattern, QByteArrayView text)
{
    return matchAt(pattern.constData(), pattern.constData() + pattern.size(), text.data(),
                   text.data() + text.size());
}

bool matchAnywhere(const QByteArray &pattern, QByteArrayView text)
{
    for (qsizetype s = 0; s < text.size(); ++s) {
        if (matchPrefix(pattern, text.sliced(s)))
            return true;
    }
    return false;
}

template <typename Fn>
void forEachIndexed(const Index &index, size_t key, Fn &&fn)
{
    auto it = std::lower_bound(index.begin(), index.end(), key,
                               [](const std::pair<size_t, quint32> &e, size_t k) { return e.first < k; });
    for (; it != index.end() && it->first == key; ++it)
        fn(it->second);
}

void sortIndex(Index &index)
{
    std::sort(index.begin(), index.end());
    index.shrink_to_fit();
}

// Approximate "registrable" domain: last two labels, or three if the second-to-last is
// a generic second level (bbc.co.uk, algo.com.es…).
QByteArrayView baseDomain(QByteArrayView host)
{
    const qsizetype last = host.lastIndexOf('.');
    if (last <= 0)
        return host;
    const qsizetype second = host.lastIndexOf(QByteArrayView("."), last - 1);
    if (second < 0)
        return host;
    const QByteArrayView sld = host.sliced(second + 1, last - second - 1);
    static const QByteArrayView generic[] = {"co", "com", "org", "net", "gov", "gob", "edu", "ac", "nom"};
    if (std::find(std::begin(generic), std::end(generic), sld) != std::end(generic)) {
        const qsizetype third = host.lastIndexOf(QByteArrayView("."), second - 1);
        return third < 0 ? host : host.sliced(third + 1);
    }
    return host.sliced(second + 1);
}

} // namespace

AdBlock *AdBlock::instance()
{
    static AdBlock *adblock = new AdBlock; // lives as long as the application
    return adblock;
}

AdBlock::AdBlock()
    : m_rules(std::make_shared<Rules>())
{
    m_enabled = appSettings().value(QStringLiteral("adblock/enabled"), true).toBool();
}

void AdBlock::start()
{
    if (m_started)
        return;
    m_started = true;
    loadCached();
    QTimer::singleShot(kMaxRulesWaitMs, this, &AdBlock::rulesLoaded);
    QTimer::singleShot(kFirstUpdateDelayMs, this, &AdBlock::updateLists);
    auto *timer = new QTimer(this);
    connect(timer, &QTimer::timeout, this, &AdBlock::updateLists);
    timer->start(kUpdateCheckMs);
}

void AdBlock::setEnabled(bool enabled)
{
    if (enabled == m_enabled)
        return;
    m_enabled = enabled;
    appSettings().setValue(QStringLiteral("adblock/enabled"), enabled);
    emit enabledChanged(enabled);
    ++m_scriptletsVersion;
    emit scriptletsChanged();
}

std::pair<int, std::shared_ptr<const std::string>> AdBlock::scriptlets() const
{
    const int version = m_scriptletsVersion.load();
    if (!m_enabled)
        return {version, nullptr};
    return {version, m_rules.load()->scriptlets};
}

bool AdBlock::isThirdParty(const QByteArray &host, const QByteArray &pageHost)
{
    return baseDomain(host) != baseDomain(pageHost);
}

bool AdBlock::whenRulesLoaded(std::function<void()> run)
{
    if (!m_enabled)
        return true;
    std::lock_guard lock(m_waitingMutex);
    if (m_loaded)
        return true;
    m_waiting.push_back(std::move(run));
    return false;
}

void AdBlock::rulesLoaded()
{
    std::vector<std::function<void()>> waiting;
    {
        std::lock_guard lock(m_waitingMutex);
        if (m_loaded)
            return;
        m_loaded = true;
        waiting.swap(m_waiting);
    }
    for (const auto &run : waiting)
        run();
}

namespace {

// The host and the domains it is under ("a.b.com", "b.com"), as hashes.
std::vector<size_t> domainLevels(const QByteArray &host)
{
    std::vector<size_t> levels;
    for (qsizetype at = 0; at >= 0;) {
        const QByteArrayView rest = QByteArrayView(host).sliced(at);
        if (!rest.contains('.'))
            break;
        levels.push_back(hashOf(rest));
        const qsizetype dot = host.indexOf('.', at);
        at = dot < 0 ? -1 : dot + 1;
    }
    return levels;
}

bool listed(const std::vector<size_t> &sorted, const std::vector<size_t> &levels)
{
    return std::any_of(levels.begin(), levels.end(), [&](size_t l) { return contains(sorted, l); });
}

class CosmeticCss
{
public:
    CosmeticCss(const AdBlock::Cosmetic &c, const QByteArray &host)
        : m_c(c), m_levels(domainLevels(host))
    {
    }
    // No element hiding at all, or no generic rules, on this site.
    bool none() const { return listed(m_c.elemHide, m_levels); }
    bool noGeneric() const { return listed(m_c.genericHide, m_levels); }

    void add(quint32 n)
    {
        const QByteArrayView selector = QByteArrayView(m_c.text).sliced(m_c.at[n], m_c.at[n + 1] - m_c.at[n]);
        const size_t h = hashOf(selector);
        if (!m_added.insert(h).second)
            return; // the same rule from another list, or for another of the site's names
        for (size_t level : m_levels) {
            if (std::binary_search(m_c.exceptions.begin(), m_c.exceptions.end(), std::make_pair(level, h)))
                return;
        }
        // One rule each: a selector the engine doesn't know only drops its own rule.
        m_css.append(selector).append("{display:none!important}\n");
    }
    const std::vector<size_t> &levels() const { return m_levels; }
    QByteArray css() const { return m_css; }

private:
    const AdBlock::Cosmetic &m_c;
    std::vector<size_t> m_levels;
    std::unordered_set<size_t> m_added;
    QByteArray m_css;
};

} // namespace

QByteArray AdBlock::cosmeticForPage(const QByteArray &host, bool *none) const
{
    if (!m_enabled || host.isEmpty())
        return {};
    const std::shared_ptr<const Rules> rules = m_rules.load();
    const Cosmetic &c = rules->cosmetic;
    CosmeticCss css(c, host);
    const bool off = css.none();
    if (none)
        *none = off;
    if (off)
        return {};
    for (size_t level : css.levels())
        forEachIndexed(c.specific, level, [&](quint32 n) { css.add(n); });
    for (const auto &[prefix, n] : c.entities) {
        if (host.startsWith(prefix) || host.contains('.' + prefix))
            css.add(n);
    }
    if (!css.noGeneric()) {
        for (quint32 n : c.genericAlways)
            css.add(n);
    }
    return css.css();
}

QByteArray AdBlock::cosmeticForTokens(const QByteArray &host, const QList<QByteArray> &tokens) const
{
    if (!m_enabled || host.isEmpty())
        return {};
    const std::shared_ptr<const Rules> rules = m_rules.load();
    const Cosmetic &c = rules->cosmetic;
    CosmeticCss css(c, host);
    if (css.none() || css.noGeneric())
        return {};
    for (const QByteArray &token : tokens)
        forEachIndexed(c.generic, hashOf(token), [&](quint32 n) { css.add(n); });
    return css.css();
}

bool AdBlock::shouldBlock(const QUrl &url, const QUrl &firstParty, int resourceType, Redirect *redirect)
{
    if (!m_enabled)
        return false;
    const std::shared_ptr<const Rules> current = m_rules.load();
    const Rules &rules = *current;
    if (rules.block.empty() && rules.block3p.empty() && rules.patterns.empty())
        return false;

    const QByteArray host = url.host(QUrl::FullyEncoded).toLatin1().toLower();
    if (host.isEmpty())
        return false;
    const QByteArray pageHost = firstParty.host(QUrl::FullyEncoded).toLatin1().toLower();
    const bool thirdParty = isThirdParty(host, pageHost);
    const quint32 type = typeBit(resourceType);
    const QByteArray full = url.toEncoded().toLower();
    // What follows the host (":port/path?query"), for ||domain/path rules.
    const qsizetype hostAt = full.indexOf(host);
    const QByteArrayView tail = hostAt < 0 ? QByteArrayView(full) : QByteArrayView(full).sliced(hostAt + host.size());

    // The page's domain and its parents, for $domain= (computed only if needed).
    std::optional<std::vector<size_t>> pageDomains;
    auto onPage = [&](quint32 at, quint16 count) {
        if (!pageDomains)
            pageDomains = domainLevels(pageHost);
        const auto begin = rules.domains.begin() + at;
        return std::any_of(begin, begin + count, [&](size_t h) {
            return std::find(pageDomains->begin(), pageDomains->end(), h) != pageDomains->end();
        });
    };
    auto applies = [&](const Pattern &p) {
        return (p.types == 0 || (p.types & type)) && (!p.thirdParty || thirdParty) && (!p.firstParty || !thirdParty)
            && (!p.includes || onPage(p.domainsAt, p.includes))
            && (!p.excludes || !onPage(p.domainsAt + p.includes, p.excludes));
    };

    bool blocked = false;
    bool allowed = false;
    quint16 resource = 0; // the redirect, if the request ends up blocked
    int priority = 0;
    bool noRedirect = false;
    auto consider = [&](const Pattern &p, bool matched) {
        if (!matched)
            return;
        if (p.resource == kNoRedirect) {
            noRedirect = true;
            return;
        }
        if (p.resource && (!resource || p.priority > priority)) {
            resource = p.resource;
            priority = p.priority;
        }
        if (p.redirectOnly)
            return;
        if (p.exception)
            allowed = true;
        else
            blocked = true;
    };

    // Domain rules: the host and each parent domain (ads.example.com, example.com).
    for (const size_t key : domainLevels(host)) {
        if (allowed)
            break;
        if (contains(rules.allow, key))
            allowed = true;
        if (contains(rules.block, key) || (thirdParty && contains(rules.block3p, key)))
            blocked = true;
        forEachIndexed(rules.byDomain, key, [&](quint32 i) {
            const Pattern &p = rules.patterns[i];
            if (applies(p))
                consider(p, p.text.isEmpty() || matchPrefix(p.text, tail));
        });
    }

    // Generic rules: only those for words that appear in the URL.
    for (qsizetype i = 0, n = full.size(); i < n && !allowed;) {
        if (!isWordChar(full[i])) {
            ++i;
            continue;
        }
        qsizetype j = i;
        while (j < n && isWordChar(full[j]))
            ++j;
        if (j - i >= 3) {
            forEachIndexed(rules.byToken, hashOf(QByteArrayView(full).sliced(i, j - i)), [&](quint32 k) {
                const Pattern &p = rules.patterns[k];
                if (applies(p) && (blocked ? p.exception || p.resource : true))
                    consider(p, p.anchorStart ? matchPrefix(p.text, full) : matchAnywhere(p.text, full));
            });
        }
        i = j;
    }

    if (allowed || !blocked)
        return false;
    m_blocked.fetch_add(1, std::memory_order_relaxed);
    if (redirect && resource && !noRedirect && resource <= rules.resources.size())
        *redirect = rules.resources[resource - 1];
    return true;
}

void AdBlock::loadCached()
{
    QThreadPool::globalInstance()->start([this] {
        Engine::trace("adblock rules loading");
        auto rules = std::make_shared<Rules>();
        CosmeticBuilder cosmetic;
        Builder builder{*rules, cosmetic, {}, {}};
        const QJsonObject library = readLibrary();
        readResources(library, *rules, builder.context.resources);
        std::vector<QByteArray> lists;
        for (const FilterList &list : kLists) {
            QFile file(listPath(list));
            lists.push_back(file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray());
            collectBadFilters(lists.back(), list, builder.context.badFilters);
        }
        for (size_t i = 0; i < lists.size(); ++i) {
            parseList(lists[i], kLists[i], builder);
            lists[i] = QByteArray(); // freed as it goes
        }
        cosmetic.finish(rules->cosmetic);
        rules->scriptlets = std::make_shared<const std::string>(
            scriptlets::pack(readScriptletLibrary(library), builder.scriptlets));
        sortUnique(rules->block);
        sortUnique(rules->block3p);
        sortUnique(rules->allow);
        sortIndex(rules->byDomain);
        sortIndex(rules->byToken);
        rules->patterns.shrink_to_fit();
        rules->domains.shrink_to_fit();
        Engine::trace("adblock rules loaded");
        QMetaObject::invokeMethod(this, [this, rules] {
            m_rules.store(rules);
            rulesLoaded();
            emit rulesChanged();
            ++m_scriptletsVersion;
            emit scriptletsChanged();
        }, Qt::QueuedConnection);
    });
}

void AdBlock::updateLists()
{
    if (m_updating)
        return;
    QDir().mkpath(filtersDir());
    if (!m_network)
        m_network = new QNetworkAccessManager(this);

    // Downloads still under way, and whether any file changed: the lists are read again
    // once all are done.
    struct Round {
        int pending = 0;
        bool updated = false;
    };
    auto round = std::make_shared<Round>();
    const QDateTime now = QDateTime::currentDateTime();
    auto finished = [this, round] {
        if (--round->pending > 0)
            return;
        m_updating = false;
        if (round->updated)
            loadCached();
    };
    // Downloads 'url'; what passes 'valid' is saved at 'path' and given to 'saved'.
    std::function<void(const QUrl &, const QString &, std::function<bool(const QByteArray &)>,
                       std::function<void(const QByteArray &)>)>
        fetch = [this, round, finished](const QUrl &url, const QString &path,
                                        std::function<bool(const QByteArray &)> valid,
                                        std::function<void(const QByteArray &)> saved) {
            ++round->pending;
            QNetworkRequest request(url);
            request.setTransferTimeout(30000);
            QNetworkReply *reply = m_network->get(request);
            connect(reply, &QNetworkReply::finished, this, [reply, path, valid, saved, round, finished] {
                reply->deleteLater();
                const QByteArray data = reply->readAll();
                if (reply->error() == QNetworkReply::NoError && valid(data)) {
                    QSaveFile file(path);
                    if (file.open(QIODevice::WriteOnly) && file.write(data) == data.size() && file.commit()) {
                        round->updated = true;
                        if (saved)
                            saved(data);
                    }
                }
                finished();
            });
        };
    // A valid list is large and starts with its header ("[Adblock Plus …]" or "!"); an
    // included part may be small.
    auto isList = [](qsizetype min) {
        return [min](const QByteArray &data) {
            return data.size() > min && (data.startsWith('[') || data.startsWith('!'));
        };
    };
    // The files a list includes: those it has no copy of yet, or (refresh) all of them.
    auto fetchIncludes = [fetch, isList](const FilterList &list, const QByteArray &data, bool refresh) {
        const QUrl base(QString::fromLatin1(list.url));
        for (const QByteArray &file : includesOf(data)) {
            const QString path = includePath(list, file);
            if (!path.isEmpty() && (refresh || !QFileInfo::exists(path)))
                fetch(base.resolved(QUrl(QString::fromLatin1(file))), path, isList(16), nullptr);
        }
    };

    ++round->pending; // until all are asked for
    m_updating = true;
    for (const FilterList &list : kLists) {
        const QFileInfo info(listPath(list));
        if (info.exists() && info.lastModified().secsTo(now) < list.maxAgeSecs) {
            QFile file(info.filePath());
            if (file.open(QIODevice::ReadOnly))
                fetchIncludes(list, file.readAll(), false);
            continue;
        }
        fetch(QUrl(QString::fromLatin1(list.url)), info.filePath(), isList(1024),
              [fetchIncludes, list](const QByteArray &data) { fetchIncludes(list, data, true); });
    }

    // The scriptlets: the latest revision, unless it is the one there already (then it
    // is only marked as checked). Its name is its SHA-256: what doesn't match is dropped.
    const QFileInfo scriptlets(scriptletsPath());
    if (!scriptlets.exists() || scriptlets.lastModified().secsTo(now) >= kScriptletsMaxAgeSecs) {
        ++round->pending;
        QNetworkRequest request(QUrl(QString::fromLatin1(kScriptletsMetadata)));
        request.setTransferTimeout(30000);
        QNetworkReply *reply = m_network->get(request);
        connect(reply, &QNetworkReply::finished, this, [reply, fetch, finished] {
            reply->deleteLater();
            const QJsonArray revisions = QJsonDocument::fromJson(reply->readAll())
                                             .object().value(QStringLiteral("revisions")).toArray();
            const QString revision = revisions.isEmpty() ? QString() : revisions.last().toString();
            static const QRegularExpression sha256(QStringLiteral("^[0-9a-f]{64}$"));
            if (reply->error() == QNetworkReply::NoError && sha256.match(revision).hasMatch()) {
                QFile current(scriptletsPath());
                if (current.open(QIODevice::ReadWrite | QIODevice::ExistingOnly)
                    && QCryptographicHash::hash(current.readAll(), QCryptographicHash::Sha256).toHex() == revision.toLatin1()) {
                    current.setFileTime(QDateTime::currentDateTime(), QFileDevice::FileModificationTime);
                } else {
                    fetch(QUrl(QString::fromLatin1(kScriptletsRevision).arg(revision)), scriptletsPath(),
                          [revision](const QByteArray &data) {
                              return QCryptographicHash::hash(data, QCryptographicHash::Sha256).toHex() == revision.toLatin1()
                                  && QJsonDocument::fromJson(data).object().value(QStringLiteral("scriptlets")).isArray();
                          },
                          nullptr);
                }
            }
            finished();
        });
    }
    finished();
}
