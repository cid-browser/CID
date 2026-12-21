#pragma once

#include "bubble.h"

#include <QPointer>
#include <QTimer>

class BrowserWindow;
class QUrl;
class WebView;

// An extension's popup (what its toolbar button opens), in a bubble. As in Chrome it
// takes the size its page asks for, from 25 × 25 up to 800 × 600: Chromium lays the page
// out at that size (auto-resize), so the page never sees the bubble's first size as its
// own (Proton Pass would keep it).
//
// Chrome shows popups next to its own toolbar, which CID's Chrome-style tabs don't have,
// so the popup is a page of its own here: an Alloy-style one, which keeps the extension
// APIs but doesn't become the window extensions see as focused. To Chromium each tab is
// a window of its own too: the popup's "current tab" (chrome.tabs.query with
// currentWindow or lastFocusedWindow, chrome.windows.getCurrent) is pointed at the tab
// it was opened from, given by windowId (extcompat.js).
class ExtensionPopup : public Bubble
{
    Q_OBJECT
public:
    ExtensionPopup(BrowserWindow *window, QWidget *anchor, const QUrl &url, int windowId);

private:
    void fit(); // to the size the page asks for, measured: only if auto-resize says nothing
    void resizeTo(QSize size);

    WebView *m_view;
    QTimer m_fit;
    bool m_autoResized = false;
};
