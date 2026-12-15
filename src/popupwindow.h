#pragma once

#include <QWidget>

class BrowserWindow;
class QLabel;
class WebProfile;
class WebView;

// A window a page opens with a size of its own (window.open(url, name, "width=…,height=…")):
// sign-in windows ("Sign in with Google", Apple, Facebook…) and the like. As in other
// browsers it is a small window above the one it came from, not a tab, and it goes away
// when its page closes it (window.close(), once signed in).
//
// It shows the site it is on (a sign-in window must show whose it is), and nothing else:
// links it opens in tabs go to the window it came from.
class PopupWindow : public QWidget
{
    Q_OBJECT
public:
    // requested: the size the page asked for, in CSS pixels (0 for a side it didn't give).
    PopupWindow(BrowserWindow *opener, WebProfile *profile, const QSize &requested);

    WebView *view() const { return m_view; }

private:
    void showSite();

    WebView *m_view;
    QLabel *m_site;
};
