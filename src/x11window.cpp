#include "x11window.h"

#include <QGuiApplication>
#include <QtGui/qguiapplication_platform.h>

#include <X11/Xatom.h>
#include <X11/Xlib.h>

namespace X11Window {

namespace {

Display *display()
{
    auto *x11 = qGuiApp ? qGuiApp->nativeInterface<QNativeInterface::QX11Application>() : nullptr;
    return x11 ? x11->display() : nullptr;
}

} // namespace

bool available()
{
    return display() != nullptr;
}

unsigned long firstChild(unsigned long window)
{
    Display *d = display();
    if (!d || !window)
        return 0;
    ::Window root = 0, parent = 0, *children = nullptr;
    unsigned int count = 0;
    if (!XQueryTree(d, window, &root, &parent, &children, &count))
        return 0;
    const unsigned long child = count ? children[0] : 0;
    if (children)
        XFree(children);
    return child;
}

void fit(unsigned long window, QSize size)
{
    Display *d = display();
    if (!d || !window || size.isEmpty())
        return;
    XMoveResizeWindow(d, window, 0, 0, unsigned(size.width()), unsigned(size.height()));
    XFlush(d);
}

void setVisible(unsigned long window, bool visible)
{
    Display *d = display();
    if (!d || !window)
        return;
    // Chromium doesn't follow its window being mapped or unmapped: CEF's window tells it
    // the page is hidden or shown when its _NET_WM_STATE gains or loses
    // _NET_WM_STATE_HIDDEN (as CEF's own sample browser does). Freezing a page also marks
    // it hidden, and waking it doesn't undo that: this does.
    const Atom state = XInternAtom(d, "_NET_WM_STATE", False);
    const Atom hidden = XInternAtom(d, "_NET_WM_STATE_HIDDEN", False);
    if (visible) {
        XChangeProperty(d, window, state, XA_ATOM, 32, PropModeReplace, nullptr, 0);
        XMapWindow(d, window);
    } else {
        XUnmapWindow(d, window);
        XChangeProperty(d, window, state, XA_ATOM, 32, PropModeReplace,
                        reinterpret_cast<const unsigned char *>(&hidden), 1);
    }
    XFlush(d);
}

void reparent(unsigned long window, unsigned long parent)
{
    Display *d = display();
    if (!d || !window || !parent)
        return;
    XReparentWindow(d, window, parent, 0, 0);
    XFlush(d);
}

bool mouseButtonDown()
{
    Display *d = display();
    if (!d)
        return false;
    Window root, child;
    int rootX, rootY, x, y;
    unsigned int mask = 0;
    if (!XQueryPointer(d, DefaultRootWindow(d), &root, &child, &rootX, &rootY, &x, &y, &mask))
        return false;
    return mask & (Button1Mask | Button2Mask | Button3Mask);
}

void focus(unsigned long window)
{
    Display *d = display();
    if (!d || !window)
        return;
    XSetInputFocus(d, window, RevertToParent, CurrentTime);
    XFlush(d);
}

} // namespace X11Window
