#include "streaming/X11Window.h"

#include "core/Log.h"

#if defined(WIZ_HAVE_X11)
#include <X11/Xlib.h>
#include <X11/Xatom.h>
#include <X11/Xutil.h>
#if defined(WIZ_HAVE_XRANDR)
#include <X11/extensions/Xrandr.h>
#endif
#endif

#include <algorithm>
#include <cstring>
#include <mutex>

namespace wizengine::x11 {

#if defined(WIZ_HAVE_X11)

namespace {

Display* asDisplay(void* p) { return static_cast<Display*>(p); }

// Xlib の既定のエラー処理はプロセスを終わらせる。窓は相手（シンク）が持っていて、閉じた
// 直後に触れば BadWindow になるので、黙って捨てる（返り値の Status で失敗は分かる）。
// エラー処理はプロセス全体で 1 つなので、最初の open() で一度だけ入れる。
int ignoreXErrors(Display*, XErrorEvent* e) {
    LOGD("x11", "ignored X error %d (request %d)", int(e->error_code), int(e->request_code));
    return 0;
}

// 窓の文字列（_NET_WM_NAME = UTF-8、無ければ WM_NAME）。
std::string windowName(Display* d, Window w, Atom netName, Atom utf8) {
    std::string out;
    Atom type = 0;
    int format = 0;
    unsigned long count = 0, after = 0;
    unsigned char* data = nullptr;
    if (XGetWindowProperty(d, w, netName, 0, 1024, False, utf8, &type, &format, &count, &after,
                           &data) == Success) {
        if (data && type == utf8 && format == 8) {
            out.assign(reinterpret_cast<const char*>(data), count);
        }
        if (data) XFree(data);
    }
    if (!out.empty()) return out;
    char* name = nullptr;
    if (XFetchName(d, w, &name) && name) {
        out = name;
        XFree(name);
    }
    return out;
}

// 根から子をたどって探す。ウィンドウマネージャは窓を枠の中へ入れ直す（reparent）ので
// 何段か下りる。
Window searchTitle(Display* d, Window w, const std::string& want, Atom netName, Atom utf8,
                   int depth) {
    const std::string name = windowName(d, w, netName, utf8);
    if (!name.empty() && (name == want || name.rfind(want + " : ", 0) == 0)) return w;
    if (depth >= 4) return 0;
    Window root = 0, parent = 0, *kids = nullptr;
    unsigned int n = 0;
    if (!XQueryTree(d, w, &root, &parent, &kids, &n)) return 0;
    Window found = 0;
    for (unsigned int i = 0; i < n && !found; ++i) {
        found = searchTitle(d, kids[i], want, netName, utf8, depth + 1);
    }
    if (kids) XFree(kids);
    return found;
}

}  // namespace

Connection::Connection() = default;

Connection::~Connection() {
    if (dpy_) XCloseDisplay(asDisplay(dpy_));
}

bool Connection::open() {
    if (dpy_) return true;
    static std::once_flag once;
    std::call_once(once, [] { XSetErrorHandler(&ignoreXErrors); });
    dpy_ = XOpenDisplay(nullptr);
    return dpy_ != nullptr;
}

std::vector<MonitorInfo> Connection::monitors() {
    std::vector<MonitorInfo> out;
    if (!dpy_) return out;
    Display* d = asDisplay(dpy_);
    const Window root = DefaultRootWindow(d);
#if defined(WIZ_HAVE_XRANDR)
    int evBase = 0, errBase = 0, major = 0, minor = 0;
    if (XRRQueryExtension(d, &evBase, &errBase) && XRRQueryVersion(d, &major, &minor) &&
        (major > 1 || (major == 1 && minor >= 5))) {
        int n = 0;
        XRRMonitorInfo* mons = XRRGetMonitors(d, root, True, &n);
        for (int i = 0; mons && i < n; ++i) {
            MonitorInfo m;
            m.x = mons[i].x;
            m.y = mons[i].y;
            m.width = mons[i].width;
            m.height = mons[i].height;
            m.primary = mons[i].primary != 0;
            if (char* nm = XGetAtomName(d, mons[i].name)) {
                m.name = nm;
                XFree(nm);
            }
            out.push_back(m);
        }
        if (mons) XRRFreeMonitors(mons);
    }
#endif
    if (out.empty()) {
        // XRandR が無い（古いサーバー・ビルドに無い）: 画面全体を 1 台として扱う。
        MonitorInfo m;
        m.width = DisplayWidth(d, DefaultScreen(d));
        m.height = DisplayHeight(d, DefaultScreen(d));
        m.primary = true;
        m.name = "screen";
        out.push_back(m);
    }
    // 作業領域: _NET_WORKAREA（デスクトップ全体からパネルを除いた矩形）とモニターの重なり。
    // 複数モニターでは近似（パネルの無いモニターの端も削ることがある）。
    long wa[4] = {0, 0, 0, 0};
    bool hasWa = false;
    {
        const Atom workArea = XInternAtom(d, "_NET_WORKAREA", False);
        Atom type = 0;
        int format = 0;
        unsigned long count = 0, after = 0;
        unsigned char* data = nullptr;
        if (XGetWindowProperty(d, root, workArea, 0, 4, False, XA_CARDINAL, &type, &format,
                               &count, &after, &data) == Success) {
            // format 32 の値は long の配列で返る（64 bit 環境でも long）。
            if (data && type == XA_CARDINAL && format == 32 && count >= 4) {
                const long* v = reinterpret_cast<const long*>(data);
                for (int i = 0; i < 4; ++i) wa[i] = v[i];
                hasWa = true;
            }
            if (data) XFree(data);
        }
    }
    for (auto& m : out) {
        int x0 = m.x, y0 = m.y, x1 = m.x + m.width, y1 = m.y + m.height;
        if (hasWa) {
            x0 = std::max(x0, int(wa[0]));
            y0 = std::max(y0, int(wa[1]));
            x1 = std::min(x1, int(wa[0] + wa[2]));
            y1 = std::min(y1, int(wa[1] + wa[3]));
        }
        if (x1 - x0 < 64 || y1 - y0 < 64) {  // 重ならない = モニター全体を使う
            x0 = m.x;
            y0 = m.y;
            x1 = m.x + m.width;
            y1 = m.y + m.height;
        }
        m.workX = x0;
        m.workY = y0;
        m.workW = x1 - x0;
        m.workH = y1 - y0;
    }
    return out;
}

unsigned long Connection::findByTitle(const std::string& title) {
    if (!dpy_ || title.empty()) return 0;
    Display* d = asDisplay(dpy_);
    const Atom netName = XInternAtom(d, "_NET_WM_NAME", False);
    const Atom utf8 = XInternAtom(d, "UTF8_STRING", False);
    return searchTitle(d, DefaultRootWindow(d), title, netName, utf8, 0);
}

bool Connection::exists(unsigned long win) {
    if (!dpy_ || !win) return false;
    XWindowAttributes a;
    return XGetWindowAttributes(asDisplay(dpy_), Window(win), &a) != 0;
}

bool Connection::focused(unsigned long win) {
    if (!dpy_ || !win) return false;
    Window focus;
    int revert;
    XGetInputFocus(asDisplay(dpy_), &focus, &revert);
    return focus == Window(win);
}

bool Connection::viewable(unsigned long win) {
    if (!dpy_ || !win) return false;
    XWindowAttributes a;
    if (!XGetWindowAttributes(asDisplay(dpy_), Window(win), &a)) return false;
    return a.map_state == IsViewable;
}

bool Connection::isOn(unsigned long win, const MonitorInfo& m) {
    if (!dpy_ || !win) return false;
    Display* d = asDisplay(dpy_);
    XWindowAttributes a;
    if (!XGetWindowAttributes(d, Window(win), &a)) return false;
    int rx = 0, ry = 0;
    Window child = 0;
    if (!XTranslateCoordinates(d, Window(win), a.root, 0, 0, &rx, &ry, &child)) return false;
    const int cx = rx + a.width / 2, cy = ry + a.height / 2;
    return cx >= m.x && cx < m.x + m.width && cy >= m.y && cy < m.y + m.height;
}

bool Connection::isSized(unsigned long win, const MonitorInfo& m, int width, int height) {
    if (width <= 0 || height <= 0) return true;
    XWindowAttributes a;
    if (!dpy_ || !win || !XGetWindowAttributes(asDisplay(dpy_), Window(win), &a)) return false;
    return a.width == std::max(1, std::min(width, m.workW)) &&
           a.height == std::max(1, std::min(height, m.workH));
}

void Connection::moveToCenter(unsigned long win, const MonitorInfo& m, int width, int height) {
    if (!dpy_ || !win) return;
    Display* d = asDisplay(dpy_);
    XWindowAttributes a;
    if (!XGetWindowAttributes(d, Window(win), &a)) return;
    const int w = std::max(1, std::min(width > 0 ? width : a.width, m.workW));
    const int h = std::max(1, std::min(height > 0 ? height : a.height, m.workH));
    const int x = m.workX + (m.workW - w) / 2;
    const int y = m.workY + (m.workH - h) / 2;
    // 位置と大きさを「ユーザーが決めた」ものとして渡す（USPosition が無いと、ウィンドウ
    // マネージャはプログラムの頼んだ位置を無視して自分で置くことがある）。
    if (XSizeHints* hints = XAllocSizeHints()) {
        long supplied = 0;
        XGetWMNormalHints(d, Window(win), hints, &supplied);
        hints->flags |= USPosition | USSize;
        hints->x = x;
        hints->y = y;
        hints->width = w;
        hints->height = h;
        XSetWMNormalHints(d, Window(win), hints);
        XFree(hints);
    }
    XMoveResizeWindow(d, Window(win), x, y, unsigned(w), unsigned(h));
    XFlush(d);
}

void Connection::setFullscreen(unsigned long win, int action) {
    if (!dpy_ || !win) return;
    Display* d = asDisplay(dpy_);
    // EWMH: 根の窓へ _NET_WM_STATE の頼みを送る（data: 動作・状態・0・送り手 = 1 アプリ）。
    // ウィンドウマネージャが窓のいるモニターいっぱいに広げる。
    XEvent ev;
    std::memset(&ev, 0, sizeof(ev));
    ev.xclient.type = ClientMessage;
    ev.xclient.window = Window(win);
    ev.xclient.message_type = XInternAtom(d, "_NET_WM_STATE", False);
    ev.xclient.format = 32;
    ev.xclient.data.l[0] = action;
    ev.xclient.data.l[1] = long(XInternAtom(d, "_NET_WM_STATE_FULLSCREEN", False));
    ev.xclient.data.l[2] = 0;
    ev.xclient.data.l[3] = 1;
    XSendEvent(d, DefaultRootWindow(d), False, SubstructureRedirectMask | SubstructureNotifyMask,
               &ev);
    XFlush(d);
}

bool Connection::isFullscreen(unsigned long win) {
    if (!dpy_ || !win) return false;
    Display* d = asDisplay(dpy_);
    const Atom full = XInternAtom(d, "_NET_WM_STATE_FULLSCREEN", False);
    Atom type = 0;
    int format = 0;
    unsigned long count = 0, after = 0;
    unsigned char* data = nullptr;
    bool found = false;
    if (XGetWindowProperty(d, Window(win), XInternAtom(d, "_NET_WM_STATE", False), 0, 64, False,
                           XA_ATOM, &type, &format, &count, &after, &data) == Success) {
        if (data && type == XA_ATOM && format == 32) {
            const Atom* a = reinterpret_cast<const Atom*>(data);
            for (unsigned long i = 0; i < count; ++i) found = found || a[i] == full;
        }
        if (data) XFree(data);
    }
    return found;
}

bool Connection::pointer(unsigned long win, int& x, int& y) {
    if (!dpy_ || !win) return false;
    Window root = 0, child = 0;
    int wx = 0, wy = 0;
    unsigned int mask = 0;
    return XQueryPointer(asDisplay(dpy_), Window(win), &root, &child, &x, &y, &wx, &wy,
                         &mask) != 0;
}

void Connection::setCursorHidden(unsigned long win, bool hidden) {
    if (!dpy_ || !win) return;
    Display* d = asDisplay(dpy_);
    if (!hidden) {
        XUndefineCursor(d, Window(win));
        XFlush(d);
        return;
    }
    // 全部の点が透明な 1 x 1 の形。窓に付けた後は手放してよい（サーバーが持つ）。
    const char empty = 0;
    const Pixmap bits = XCreateBitmapFromData(d, Window(win), &empty, 1, 1);
    if (!bits) return;
    XColor black;
    std::memset(&black, 0, sizeof(black));
    const Cursor blank = XCreatePixmapCursor(d, bits, bits, &black, &black, 0, 0);
    XDefineCursor(d, Window(win), blank);
    XFreeCursor(d, blank);
    XFreePixmap(d, bits);
    XFlush(d);
}

#else  // WIZ_HAVE_X11 の無いビルド: 何もしない。

Connection::Connection() = default;
Connection::~Connection() = default;
bool Connection::open() { return false; }
std::vector<MonitorInfo> Connection::monitors() { return {}; }
unsigned long Connection::findByTitle(const std::string&) { return 0; }
bool Connection::exists(unsigned long) { return false; }
bool Connection::viewable(unsigned long) { return false; }
bool Connection::focused(unsigned long) { return false; }
bool Connection::isOn(unsigned long, const MonitorInfo&) { return false; }
bool Connection::isSized(unsigned long, const MonitorInfo&, int, int) { return true; }
void Connection::moveToCenter(unsigned long, const MonitorInfo&, int, int) {}
void Connection::setFullscreen(unsigned long, int) {}
bool Connection::isFullscreen(unsigned long) { return false; }
bool Connection::pointer(unsigned long, int&, int&) { return false; }
void Connection::setCursorHidden(unsigned long, bool) {}

#endif

}  // namespace wizengine::x11
