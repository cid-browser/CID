#pragma once

#include "include/cef_request_context_handler.h"

// Sees every request of a profile before it goes out (on CEF's IO thread):
//  - with the VPN on, upgrades unencrypted connections to HTTPS and refuses
//    third-party cookies;
//  - applies the ad blocker, answering some blocked requests with uBlock's neutral
//    resources (AdBlock::Redirect).
class RequestInterceptor : public CefRequestContextHandler
{
public:
    CefRefPtr<CefResourceRequestHandler> GetResourceRequestHandler(
        CefRefPtr<CefBrowser> browser, CefRefPtr<CefFrame> frame, CefRefPtr<CefRequest> request,
        bool isNavigation, bool isDownload, const CefString &requestInitiator,
        bool &disableDefaultHandling) override;

private:
    IMPLEMENT_REFCOUNTING(RequestInterceptor);
};
