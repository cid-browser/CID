#include "interceptor.h"
#include "adblock.h"
#include "qtcef.h"
#include "vpn.h"

#include <QHostAddress>
#include <QUrl>

#include "include/cef_resource_request_handler.h"
#include "include/cef_resource_handler.h"

#include <algorithm>
#include <cstring>


namespace {

// Local network addresses (router, printer, NAS…): no HTTPS there and they don't use the VPN.
bool isLocalHost(const QString &host)
{
    if (host == QLatin1String("localhost") || host.endsWith(QLatin1String(".local"))
        || host.endsWith(QLatin1String(".localhost")) || !host.contains(QLatin1Char('.')))
        return true;
    const QHostAddress address(host);
    return !address.isNull()
        && (address.isLoopback() || address.isPrivateUse() || address.isLinkLocal() || address.isUniqueLocalUnicast());
}

// The answer to a redirected request: uBlock's resource, as from its server. (CEF's
// CefStreamResourceHandler can't give an empty one: it reads from a null stream.)
class ResourceAnswer : public CefResourceHandler
{
public:
    ResourceAnswer(const AdBlock::Redirect &resource, const std::string &initiator)
        : m_resource(resource)
        , m_initiator(initiator)
    {
    }

    bool Open(CefRefPtr<CefRequest>, bool &handleRequest, CefRefPtr<CefCallback>) override
    {
        handleRequest = true;
        return true;
    }

    void GetResponseHeaders(CefRefPtr<CefResponse> response, int64_t &length, CefString &) override
    {
        response->SetStatus(200);
        response->SetStatusText("OK");
        response->SetMimeType(m_resource.mimeType.toStdString());
        CefResponse::HeaderMap headers;
        // Scripts' requests (fetch, XHR) read the answer: allowed for the origin that asked.
        if (!m_initiator.empty() && m_initiator != "null") {
            headers.emplace("Access-Control-Allow-Origin", m_initiator);
            headers.emplace("Access-Control-Allow-Credentials", "true");
        }
        headers.emplace("Cache-Control", "no-store");
        response->SetHeaderMap(headers);
        length = m_resource.body.size();
    }

    bool Read(void *out, int size, int &read, CefRefPtr<CefResourceReadCallback>) override
    {
        const qsizetype left = m_resource.body.size() - m_sent;
        read = int(std::min<qsizetype>(left, size));
        if (read <= 0) {
            read = 0;
            return false; // all sent
        }
        std::memcpy(out, m_resource.body.constData() + m_sent, size_t(read));
        m_sent += read;
        return true;
    }

    void Cancel() override {}

private:
    const AdBlock::Redirect m_resource;
    const std::string m_initiator;
    qsizetype m_sent = 0;
    IMPLEMENT_REFCOUNTING(ResourceAnswer);
};

// One per request.
class Handler : public CefResourceRequestHandler, public CefCookieAccessFilter
{
public:
    // initiator: the origin that makes the request ("https://www.youtube.com"), if any.
    explicit Handler(const CefString &initiator)
        : m_initiator(initiator.ToString())
    {
    }

    CefRefPtr<CefCookieAccessFilter> GetCookieAccessFilter(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame>,
                                                           CefRefPtr<CefRequest>) override
    {
        return this;
    }

    ReturnValue OnBeforeResourceLoad(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame>, CefRefPtr<CefRequest> request,
                                     CefRefPtr<CefCallback> callback) override
    {
        QUrl url = urlFromCef(request->GetURL());

        // With the VPN on, encrypted connections only: on a non-HTTPS page, the Tor exit
        // node (or the VPN server) could read or alter what is shown and sent.
        if (Vpn::isProtecting()) {
            const QString scheme = url.scheme();
            if ((scheme == QLatin1String("http") || scheme == QLatin1String("ws")) && !isLocalHost(url.host())) {
                url.setScheme(scheme == QLatin1String("http") ? QStringLiteral("https") : QStringLiteral("wss"));
                if (url.port() == 80)
                    url.setPort(-1);
                request->SetURL(toCef(url)); // a redirect
                return RV_CONTINUE;
            }
        }

        // The page the user opens is never blocked; what that page loads may be.
        const int type = request->GetResourceType();
        if (type == RT_MAIN_FRAME)
            return RV_CONTINUE;
        const QUrl page = urlFromCef(request->GetFirstPartyForCookies());
        CefRefPtr<Handler> self = this;
        auto decide = [self, url, page, type]() -> ReturnValue {
            if (!AdBlock::instance()->shouldBlock(url, page, type, &self->m_redirect))
                return RV_CONTINUE;
            // Redirected: uBlock's neutral resource answers it (GetResourceHandler).
            return self->m_redirect.mimeType.isEmpty() ? RV_CANCEL : RV_CONTINUE;
        };
        // At start-up, until the lists are loaded (the page itself goes on loading).
        const bool loaded = AdBlock::instance()->whenRulesLoaded([callback, decide] {
            if (decide() == RV_CANCEL)
                callback->Cancel();
            else
                callback->Continue();
        });
        if (!loaded)
            return RV_CONTINUE_ASYNC;
        return decide();
    }

    // A blocked request the lists redirect: uBlock's resource answers it, as from its server.
    CefRefPtr<CefResourceHandler> GetResourceHandler(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame>,
                                                     CefRefPtr<CefRequest>) override
    {
        if (m_redirect.mimeType.isEmpty())
            return nullptr;
        return new ResourceAnswer(m_redirect, m_initiator);
    }

    // With the VPN on, no third-party cookies: trackers can't link what is done over the
    // VPN with what they already knew (each site's own cookies still work).
    bool CanSendCookie(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame>, CefRefPtr<CefRequest> request,
                       const CefCookie &) override
    {
        return allowCookie(request);
    }

    bool CanSaveCookie(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame>, CefRefPtr<CefRequest> request,
                       CefRefPtr<CefResponse>, const CefCookie &) override
    {
        return allowCookie(request);
    }

private:
    static bool allowCookie(CefRefPtr<CefRequest> request)
    {
        return !(Vpn::isProtecting() && thirdParty(request));
    }

    static bool thirdParty(CefRefPtr<CefRequest> request)
    {
        const QUrl page = urlFromCef(request->GetFirstPartyForCookies());
        if (page.isEmpty())
            return false;
        return AdBlock::isThirdParty(urlFromCef(request->GetURL()).host(QUrl::FullyEncoded).toLatin1().toLower(),
                                     page.host(QUrl::FullyEncoded).toLatin1().toLower());
    }

    const std::string m_initiator;
    AdBlock::Redirect m_redirect; // set by OnBeforeResourceLoad if the request is redirected

    IMPLEMENT_REFCOUNTING(Handler);
};

} // namespace

CefRefPtr<CefResourceRequestHandler> RequestInterceptor::GetResourceRequestHandler(
    CefRefPtr<CefBrowser>, CefRefPtr<CefFrame>, CefRefPtr<CefRequest>, bool, bool, const CefString &requestInitiator,
    bool &)
{
    return new Handler(requestInitiator);
}
