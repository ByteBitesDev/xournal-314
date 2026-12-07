#include "WebViewHost.h"

#include <algorithm>  // for clamp
#include <cctype>     // for isspace
#include <cmath>      // for abs, lround

#include <cairo.h>
#include <config-features.h>
#include <glib.h>

#include "util/i18n.h"

#ifdef ENABLE_WEBVIEW
#include <atomic>
#include <fstream>      // for ifstream, ofstream
#include <iterator>     // for istreambuf_iterator
#include <string_view>  // for string_view
#include <vector>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>  // must come before the WebView2 and GDK Win32 headers

#include <gdk/gdkwin32.h>
#include <objidl.h>

#include "util/PathUtil.h"  // for getCacheSubfolder
#include "util/Util.h"      // for execInUiThread

#include "WebView2.h"
#endif

namespace xoj::web {

std::string normalizeUrl(std::string url) {
    auto notSpace = [](unsigned char c) { return !std::isspace(c); };
    url.erase(url.begin(), std::find_if(url.begin(), url.end(), notSpace));
    url.erase(std::find_if(url.rbegin(), url.rend(), notSpace).base(), url.end());
    if (url.empty()) {
        return url;
    }
    for (const char* scheme: {"about:", "data:", "file:", "mailto:"}) {
        if (url.rfind(scheme, 0) == 0) {
            return url;
        }
    }
    if (url.find("://") == std::string::npos) {
        url.insert(0, "https://");
    }
    return url;
}

std::string placeholderPng(const std::string& url, int width, int height) {
    cairo_surface_t* surface = cairo_image_surface_create(CAIRO_FORMAT_RGB24, width, height);
    cairo_t* cr = cairo_create(surface);
    // Fresh palette: pale lime card, deep teal drawing
    cairo_set_source_rgb(cr, 0.957, 0.973, 0.925);
    cairo_paint(cr);
    const double cx = width / 2.0;
    const double cy = height / 2.0 - height * 0.06;
    const double r = std::min(width, height) * 0.12;
    cairo_set_source_rgb(cr, 0.043, 0.29, 0.29);
    cairo_set_line_width(cr, r * 0.09);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    cairo_arc(cr, cx, cy, r, 0, 2 * M_PI);
    cairo_stroke(cr);
    cairo_move_to(cr, cx - r, cy);
    cairo_line_to(cr, cx + r, cy);
    cairo_stroke(cr);
    cairo_save(cr);
    cairo_translate(cr, cx, cy);
    cairo_scale(cr, 0.45, 1.0);
    cairo_arc(cr, 0, 0, r, 0, 2 * M_PI);
    cairo_restore(cr);
    cairo_stroke(cr);

    std::string text = url;
    if (g_utf8_strlen(text.c_str(), -1) > 70) {
        const char* end = g_utf8_offset_to_pointer(text.c_str(), 69);
        text = std::string(text.c_str(), end) + "…";
    }
    cairo_select_font_face(cr, "Sans", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_NORMAL);
    cairo_set_font_size(cr, std::max(12.0, width / 40.0));
    cairo_text_extents_t ext;
    cairo_text_extents(cr, text.c_str(), &ext);
    if (ext.width > width * 0.9) {
        cairo_set_font_size(cr, std::max(8.0, width / 40.0 * width * 0.9 / ext.width));
        cairo_text_extents(cr, text.c_str(), &ext);
    }
    cairo_move_to(cr, cx - ext.width / 2 - ext.x_bearing, cy + r * 1.7 - ext.y_bearing);
    cairo_show_text(cr, text.c_str());
    cairo_destroy(cr);

    std::string png;
    cairo_surface_write_to_png_stream(
            surface,
            [](void* closure, const unsigned char* data, unsigned int length) -> cairo_status_t {
                static_cast<std::string*>(closure)->append(reinterpret_cast<const char*>(data), length);
                return CAIRO_STATUS_SUCCESS;
            },
            &png);
    cairo_surface_destroy(surface);
    return png;
}

std::string shrinkPng(std::string png, int maxWidth) {
    struct Reader {
        const std::string& data;
        size_t pos = 0;
    } reader{png};
    cairo_surface_t* src = cairo_image_surface_create_from_png_stream(
            [](void* closure, unsigned char* out, unsigned int length) -> cairo_status_t {
                auto* r = static_cast<Reader*>(closure);
                if (r->pos + length > r->data.size()) {
                    return CAIRO_STATUS_READ_ERROR;
                }
                std::copy_n(r->data.data() + r->pos, length, out);
                r->pos += length;
                return CAIRO_STATUS_SUCCESS;
            },
            &reader);
    const int w = cairo_image_surface_get_width(src);
    const int h = cairo_image_surface_get_height(src);
    if (cairo_surface_status(src) != CAIRO_STATUS_SUCCESS || w <= maxWidth || h <= 0) {
        cairo_surface_destroy(src);
        return png;
    }
    const double s = static_cast<double>(maxWidth) / w;
    const int dh = std::max(1, static_cast<int>(std::lround(h * s)));
    cairo_surface_t* dst = cairo_image_surface_create(CAIRO_FORMAT_RGB24, maxWidth, dh);
    cairo_t* cr = cairo_create(dst);
    cairo_scale(cr, s, s);
    cairo_set_source_surface(cr, src, 0, 0);
    cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_BEST);
    cairo_paint(cr);
    cairo_destroy(cr);
    std::string out;
    cairo_surface_write_to_png_stream(
            dst,
            [](void* closure, const unsigned char* data, unsigned int length) -> cairo_status_t {
                static_cast<std::string*>(closure)->append(reinterpret_cast<const char*>(data), length);
                return CAIRO_STATUS_SUCCESS;
            },
            &out);
    cairo_surface_destroy(dst);
    cairo_surface_destroy(src);
    return out.empty() ? png : out;
}

std::string collectStateScript() {
    return R"JS((() => {
  const s = {v: 1};
  if (window.scrollX || window.scrollY) s.scroll = [window.scrollX, window.scrollY];
  try {
    const c = window.Calc || window.calculator;
    if (c && typeof c.getState === 'function') s.desmos = c.getState();
  } catch (e) {}
  try {
    if (window.xournal && typeof window.xournal.getState === 'function') {
      const c = window.xournal.getState();
      if (c !== undefined) s.custom = c;
    }
  } catch (e) {}
  const m = [...document.querySelectorAll('video,audio')].find(x => x.currentTime > 0 || !x.paused);
  if (m) s.media = {t: m.currentTime, paused: m.paused, rate: m.playbackRate};
  const fields = [];
  const skip = ['password', 'hidden', 'file', 'submit', 'button', 'reset', 'image'];
  document.querySelectorAll('input,textarea,select').forEach((el, i) => {
    const type = (el.type || '').toLowerCase();
    if (skip.includes(type)) return;
    let k = null;
    try {
      if (el.id) k = '#' + CSS.escape(el.id);
      else if (el.name) k = el.tagName.toLowerCase() + '[name="' + CSS.escape(el.name) + '"]';
      if (k && document.querySelectorAll(k).length !== 1) k = null;
    } catch (e) { k = null; }
    if (type === 'checkbox' || type === 'radio') {
      if (el.checked !== el.defaultChecked) fields.push({k, i, c: el.checked});
    } else if (el.tagName === 'SELECT') {
      const changed = [...el.options].some(o => o.selected !== o.defaultSelected);
      if (changed) fields.push({k, i, s: el.selectedIndex});
    } else if (el.value !== el.defaultValue && el.value.length < 100000) {
      fields.push({k, i, v: el.value});
    }
  });
  if (fields.length) s.fields = fields.slice(0, 500);
  return Object.keys(s).length > 1 ? s : null;
})())JS";
}

std::string restoreStateScript(const std::string& stateJson) {
    return R"JS(((s) => {
  if (!s || typeof s !== 'object') return;
  const until = (ready, apply, ms = 20000) => {
    const t0 = Date.now();
    const tick = () => {
      let ok = false;
      try { ok = !!ready(); } catch (e) {}
      if (ok) { try { apply(); } catch (e) { console.warn('xournal: restore', e); } }
      else if (Date.now() - t0 < ms) setTimeout(tick, 200);
    };
    tick();
  };
  const calc = () => window.Calc || window.calculator;
  if (s.desmos) until(() => calc() && calc().setState, () => calc().setState(s.desmos, {allowUndo: true}));
  if (s.custom !== undefined)
    until(() => window.xournal && window.xournal.setState, () => window.xournal.setState(s.custom));
  if (s.fields && !s.desmos && s.custom === undefined) {
    until(() => document.readyState !== 'loading', () => {
      const all = document.querySelectorAll('input,textarea,select');
      for (const f of s.fields) {
        const el = (f.k && document.querySelector(f.k)) || all[f.i];
        if (!el) continue;
        if (f.c !== undefined) el.checked = f.c;
        else if (f.s !== undefined) el.selectedIndex = f.s;
        else if (f.v !== undefined) el.value = f.v;
        el.dispatchEvent(new Event('input', {bubbles: true}));
        el.dispatchEvent(new Event('change', {bubbles: true}));
      }
    });
  }
  if (s.media) {
    const media = () => document.querySelector('video,audio');
    until(() => media() && media().readyState >= 1, () => {
      const m = media();
      m.currentTime = s.media.t;
      if (s.media.rate) m.playbackRate = s.media.rate;
      if (s.media.paused) m.pause();
    });
  }
  if (s.scroll) {
    const [x, y] = s.scroll;
    const el = () => document.scrollingElement || document.documentElement;
    until(() => document.readyState === 'complete' && el().scrollHeight >= y + window.innerHeight * 0.5,
          () => window.scrollTo(x, y), 10000);
  }
})()JS" + stateJson + ")";
}

#ifndef ENABLE_WEBVIEW

bool available() { return false; }
std::string unavailableReason() { return _("This build has no live web view support (WebView2, Windows only)."); }

struct WebView::Impl {};
WebView::WebView(GtkWidget*) {}
WebView::WebView(GtkWidget*, int, int) {}
void WebView::evaluate(const std::string&, std::function<void(std::string)>) {}
WebView::~WebView() = default;
void WebView::navigate(const std::string&) {}
void WebView::setGeometry(const GdkRectangle&, const GdkRectangle&, int) {}
void WebView::goBack() {}
void WebView::goForward() {}
void WebView::reload() {}
void WebView::focus() {}
bool WebView::isReady() const { return false; }
bool WebView::canGoBack() const { return false; }
bool WebView::canGoForward() const { return false; }
bool WebView::isLoading() const { return false; }
std::string WebView::currentUrl() const { return {}; }
std::string WebView::title() const { return {}; }
void WebView::capture(std::function<void(std::string)>) {}

#else

namespace {

/// Minimal owning COM pointer (MinGW has no WRL)
template <typename T>
class ComPtr {
public:
    ComPtr() = default;
    ComPtr(T* p, bool addRef): p(p) {
        if (p && addRef) {
            p->AddRef();
        }
    }
    ComPtr(const ComPtr& o): p(o.p) {
        if (p) {
            p->AddRef();
        }
    }
    ComPtr(ComPtr&& o) noexcept: p(o.p) { o.p = nullptr; }
    ComPtr& operator=(ComPtr o) noexcept {
        std::swap(p, o.p);
        return *this;
    }
    ~ComPtr() { reset(); }
    void reset() {
        if (p) {
            p->Release();
            p = nullptr;
        }
    }
    T* get() const { return p; }
    T* operator->() const { return p; }
    explicit operator bool() const { return p != nullptr; }
    /// For out parameters: releases the current pointer
    T** put() {
        reset();
        return &p;
    }

private:
    T* p = nullptr;
};

/// COM callback object implementing one WebView2 handler interface with a std::function
template <typename I, typename... Args>
class Handler final: public I {
public:
    using Fn = std::function<HRESULT(Args...)>;
    Handler(const IID& iid, Fn fn): iid(iid), fn(std::move(fn)) {}

    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs; }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG r = --refs;
        if (r == 0) {
            delete this;
        }
        return r;
    }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override {
        if (!out) {
            return E_POINTER;
        }
        if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, iid)) {
            *out = static_cast<I*>(this);
            AddRef();
            return S_OK;
        }
        *out = nullptr;
        return E_NOINTERFACE;
    }
    HRESULT STDMETHODCALLTYPE Invoke(Args... args) override { return fn ? fn(args...) : S_OK; }

private:
    std::atomic<ULONG> refs{1};
    const IID& iid;
    Fn fn;
};

/// Creates a handler owned by the returned pointer (the API adds its own reference)
template <typename I, typename... Args, typename F>
ComPtr<I> makeHandler(const IID& iid, F&& fn) {
    return ComPtr<I>(new Handler<I, Args...>(iid, std::function<HRESULT(Args...)>(std::forward<F>(fn))), false);
}

std::wstring widen(const std::string& s) {
    if (s.empty()) {
        return {};
    }
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

std::string narrow(const wchar_t* w) {
    if (!w || !*w) {
        return {};
    }
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
    std::string s(static_cast<size_t>(std::max(n - 1, 0)), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w, -1, s.data(), n, nullptr, nullptr);
    return s;
}

/// Converts a string allocated by WebView2 and frees it
std::string takeString(LPWSTR s) {
    std::string r = narrow(s);
    CoTaskMemFree(s);
    return r;
}

/*
 * YouTube's player only plays when it is embedded in a page that sends a referrer ("Error 153: video player
 * configuration error" otherwise). A box whose URL is a YouTube embed URL therefore loads it in an <iframe> of a small
 * local page, served from a virtual https host. The box (and currentUrl()) keep the plain embed URL.
 */
constexpr const wchar_t* EMBED_HOST = L"xournalpp-embed.example";
constexpr std::string_view EMBED_PAGE = "https://xournalpp-embed.example/youtube.html#";

constexpr std::string_view EMBED_HTML = R"(<!doctype html>
<html><head><meta charset="utf-8"><meta name="referrer" content="strict-origin-when-cross-origin">
<style>html,body{margin:0;height:100%;background:#000;overflow:hidden}iframe{display:block;border:0;width:100%;height:100%}</style>
</head><body>
<iframe id="v" allow="accelerometer; autoplay; clipboard-write; encrypted-media; gyroscope; picture-in-picture; web-share; fullscreen" allowfullscreen referrerpolicy="strict-origin-when-cross-origin"></iframe>
<script>
var u = decodeURIComponent(location.hash.slice(1));
if (/^https:\/\/(www\.)?youtube(-nocookie)?\.com\/embed\//i.test(u)) document.getElementById("v").src = u;
</script>
</body></html>
)";

bool isYouTubeEmbed(const std::string& url) {
    std::string u = url;
    std::transform(u.begin(), u.end(), u.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return (u.rfind("https://www.youtube.com/embed/", 0) == 0 || u.rfind("https://youtube.com/embed/", 0) == 0 ||
            u.rfind("https://www.youtube-nocookie.com/embed/", 0) == 0);
}

std::string embedPageUrl(const std::string& url) {
    static constexpr char hex[] = "0123456789ABCDEF";
    std::string r(EMBED_PAGE);
    for (unsigned char c: url) {
        if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
            r += static_cast<char>(c);
        } else {
            r += '%';
            r += hex[c >> 4];
            r += hex[c & 15];
        }
    }
    return r;
}

/// The embed URL shown by an embed page URL, or url itself
std::string unwrapEmbedUrl(const std::string& url) {
    if (url.rfind(EMBED_PAGE, 0) != 0) {
        return url;
    }
    std::string r;
    for (size_t i = EMBED_PAGE.size(); i < url.size(); i++) {
        if (url[i] == '%' && i + 2 < url.size() && std::isxdigit(static_cast<unsigned char>(url[i + 1])) &&
            std::isxdigit(static_cast<unsigned char>(url[i + 2]))) {
            r += static_cast<char>(std::stoi(url.substr(i + 1, 2), nullptr, 16));
            i += 2;
        } else {
            r += url[i];
        }
    }
    return r;
}

/// The folder holding the embed page (written on first use). Empty on failure.
fs::path embedFolder() {
    try {
        fs::path dir = Util::getCacheSubfolder("web-embed");
        fs::path file = dir / "youtube.html";
        std::string current;
        if (std::ifstream in(file, std::ios::binary); in) {
            current.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
        }
        if (current != EMBED_HTML) {
            std::ofstream out(file, std::ios::binary | std::ios::trunc);
            out << EMBED_HTML;
            if (!out) {
                return {};
            }
        }
        return dir;
    } catch (const std::exception& e) {
        g_warning("Web box: could not write the YouTube embed page: %s", e.what());
        return {};
    }
}

using CreateEnvFn = HRESULT(STDAPICALLTYPE*)(PCWSTR, PCWSTR, ICoreWebView2EnvironmentOptions*,
                                             ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler*);
using VersionFn = HRESULT(STDAPICALLTYPE*)(PCWSTR, LPWSTR*);

/// The shared WebView2 environment (one browser process group, profile in the cache folder)
struct Environment {
    CreateEnvFn create = nullptr;
    std::string error;
    ComPtr<ICoreWebView2Environment> env;
    bool creating = false;
    std::vector<std::function<void(ICoreWebView2Environment*, const std::string&)>> waiting;

    Environment() {
        HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        if (hr == RPC_E_CHANGED_MODE) {
            error = _("COM is initialised in multithreaded mode, WebView2 cannot be used.");
            return;
        }
        // Next to the executable first, then the default DLL search path
        wchar_t exe[MAX_PATH];
        HMODULE loader = nullptr;
        if (DWORD n = GetModuleFileNameW(nullptr, exe, MAX_PATH); n > 0 && n < MAX_PATH) {
            std::wstring dll(exe, n);
            dll.erase(dll.find_last_of(L"\\/") + 1);
            dll += L"WebView2Loader.dll";
            loader = LoadLibraryW(dll.c_str());
        }
        if (!loader) {
            loader = LoadLibraryW(L"WebView2Loader.dll");
        }
        if (!loader) {
            error = _("WebView2Loader.dll was not found next to xournalpp.exe.");
            return;
        }
        create = reinterpret_cast<CreateEnvFn>(
                reinterpret_cast<void*>(GetProcAddress(loader, "CreateCoreWebView2EnvironmentWithOptions")));
        auto version = reinterpret_cast<VersionFn>(
                reinterpret_cast<void*>(GetProcAddress(loader, "GetAvailableCoreWebView2BrowserVersionString")));
        if (!create || !version) {
            create = nullptr;
            error = _("WebView2Loader.dll is not usable.");
            return;
        }
        LPWSTR v = nullptr;
        if (FAILED(version(nullptr, &v)) || !v) {
            create = nullptr;
            error = _("The Microsoft Edge WebView2 Runtime is not installed.");
            return;
        }
        g_message("WebView2 runtime %s", takeString(v).c_str());
    }

    void finish(ICoreWebView2Environment* e, const std::string& err) {
        creating = false;
        if (e) {
            env = ComPtr<ICoreWebView2Environment>(e, true);
        } else {
            error = err;
        }
        auto w = std::move(waiting);
        waiting.clear();
        for (auto& f: w) {
            f(env.get(), error);
        }
    }

    void whenReady(std::function<void(ICoreWebView2Environment*, const std::string&)> f) {
        if (env || !error.empty()) {
            f(env.get(), error);
            return;
        }
        waiting.emplace_back(std::move(f));
        if (creating) {
            return;
        }
        creating = true;
        std::wstring dataDir = Util::getCacheSubfolder("webview2").wstring();
        auto h = makeHandler<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler, HRESULT,
                             ICoreWebView2Environment*>(
                IID_ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler,
                [this](HRESULT hr, ICoreWebView2Environment* e) -> HRESULT {
                    finish(SUCCEEDED(hr) ? e : nullptr,
                           FS(_F("Could not start WebView2 (error 0x{1})") % hexCode(hr)));
                    return S_OK;
                });
        if (HRESULT hr = create(nullptr, dataDir.c_str(), nullptr, h.get()); FAILED(hr)) {
            finish(nullptr, FS(_F("Could not start WebView2 (error 0x{1})") % hexCode(hr)));
        }
    }

    static std::string hexCode(HRESULT hr) {
        char buf[16];
        std::snprintf(buf, sizeof(buf), "%08lx", static_cast<unsigned long>(hr));
        return buf;
    }
};

Environment& environment() {
    static Environment e;
    return e;
}

const wchar_t* clipWindowClass() {
    static const wchar_t* name = [] {
        WNDCLASSW wc{};
        wc.lpfnWndProc = DefWindowProcW;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpszClassName = L"XournalppWebClip";
        wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
        RegisterClassW(&wc);
        return L"XournalppWebClip";
    }();
    return name;
}

bool sameRect(const RECT& a, const RECT& b) {
    return a.left == b.left && a.top == b.top && a.right == b.right && a.bottom == b.bottom;
}

}  // namespace

bool available() { return environment().create != nullptr; }

std::string unavailableReason() { return environment().error; }

struct WebView::Impl: std::enable_shared_from_this<Impl> {
    WebView* owner = nullptr;
    GtkWidget* canvas = nullptr;
    HWND parent = nullptr;
    HWND clip = nullptr;
    ComPtr<ICoreWebView2Controller> controller;
    ComPtr<ICoreWebView2> view;

    std::string pendingUrl;
    bool hasGeometry = false;
    GdkRectangle box{};
    GdkRectangle clipRect{};
    int cssWidth = 1024;

    /// Hidden web view for screenshots: placed outside the main window, with an offW × offH viewport (CSS px)
    bool offscreen = false;
    int offW = 0;
    int offH = 0;
    int offPxW = 0;
    int offPxH = 0;

    RECT lastClip{-1, -1, -1, -1};
    RECT lastBounds{-1, -1, -1, -1};
    double lastZoom = 0;
    bool loading = false;
    bool closed = false;

    /// Runs `f(owner)` later from the main loop, if the WebView still exists then
    void post(std::function<void(WebView*)> f) {
        Util::execInUiThread([weak = weak_from_this(), f = std::move(f)]() {
            if (auto self = weak.lock(); self && self->owner && !self->closed) {
                f(self->owner);
            }
        });
    }

    void fail(const std::string& msg) {
        post([msg](WebView* w) {
            if (w->onError) {
                w->onError(msg);
            }
        });
    }

    void stateChanged() {
        post([](WebView* w) {
            if (w->onStateChanged) {
                w->onStateChanged();
            }
        });
    }

    void create() {
        GtkWidget* top = gtk_widget_get_toplevel(canvas);
        GdkWindow* gw = top ? gtk_widget_get_window(top) : nullptr;
        if (!gw || !GDK_IS_WIN32_WINDOW(gw)) {
            fail(_("The main window has no native handle."));
            return;
        }
        parent = static_cast<HWND>(gdk_win32_window_get_handle(gw));
        clip = CreateWindowExW(0, clipWindowClass(), L"", WS_CHILD | WS_CLIPCHILDREN | WS_CLIPSIBLINGS, 0, 0, 1, 1,
                               parent, nullptr, GetModuleHandleW(nullptr), nullptr);
        if (!clip) {
            fail(_("Could not create the web view window."));
            return;
        }
        if (offscreen) {
            // Physical pixels at the screen's resolution (the zoom makes the viewport offW CSS px wide anyway)
            double dpi = 96;
            if (HDC dc = GetDC(parent)) {
                dpi = std::max(96, GetDeviceCaps(dc, LOGPIXELSX));
                ReleaseDC(parent, dc);
            }
            offPxW = std::max(1, static_cast<int>(std::lround(offW * dpi / 96.0)));
            offPxH = std::max(1, static_cast<int>(std::lround(offH * dpi / 96.0)));
            // Outside the main window's client area: never seen, but shown, so the page is rendered
            SetWindowPos(clip, HWND_BOTTOM, -offPxW - 4000, -offPxH - 4000, offPxW, offPxH,
                         SWP_NOACTIVATE | SWP_SHOWWINDOW);
        }
        environment().whenReady([weak = weak_from_this()](ICoreWebView2Environment* env, const std::string& err) {
            auto self = weak.lock();
            if (!self || self->closed) {
                return;
            }
            if (!env) {
                self->fail(err);
                return;
            }
            self->createController(env);
        });
    }

    void createController(ICoreWebView2Environment* env) {
        auto h = makeHandler<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler, HRESULT,
                             ICoreWebView2Controller*>(
                IID_ICoreWebView2CreateCoreWebView2ControllerCompletedHandler,
                [weak = weak_from_this()](HRESULT hr, ICoreWebView2Controller* c) -> HRESULT {
                    auto self = weak.lock();
                    if (!self || self->closed) {
                        if (SUCCEEDED(hr) && c) {
                            c->Close();
                        }
                        return S_OK;
                    }
                    if (FAILED(hr) || !c) {
                        self->fail(FS(_F("Could not create the web view (error 0x{1})") %
                                      Environment::hexCode(hr)));
                        return S_OK;
                    }
                    self->onController(c);
                    return S_OK;
                });
        if (HRESULT hr = env->CreateCoreWebView2Controller(clip, h.get()); FAILED(hr)) {
            fail(FS(_F("Could not create the web view (error 0x{1})") % Environment::hexCode(hr)));
        }
    }

    void onController(ICoreWebView2Controller* c) {
        controller = ComPtr<ICoreWebView2Controller>(c, true);
        if (FAILED(controller->get_CoreWebView2(view.put())) || !view) {
            fail(_("Could not create the web view."));
            return;
        }
        ComPtr<ICoreWebView2Settings> settings;
        if (SUCCEEDED(view->get_Settings(settings.put())) && settings) {
            // The zoom follows the canvas zoom
            settings->put_IsZoomControlEnabled(FALSE);
        }

        auto weak = weak_from_this();
        EventRegistrationToken token;
        controller->add_AcceleratorKeyPressed(
                makeHandler<ICoreWebView2AcceleratorKeyPressedEventHandler, ICoreWebView2Controller*,
                            ICoreWebView2AcceleratorKeyPressedEventArgs*>(
                        IID_ICoreWebView2AcceleratorKeyPressedEventHandler,
                        [weak](ICoreWebView2Controller*, ICoreWebView2AcceleratorKeyPressedEventArgs* args) -> HRESULT {
                            auto self = weak.lock();
                            if (!self || !self->view) {
                                return S_OK;
                            }
                            COREWEBVIEW2_KEY_EVENT_KIND kind;
                            UINT key = 0;
                            args->get_KeyEventKind(&kind);
                            args->get_VirtualKey(&key);
                            if (kind != COREWEBVIEW2_KEY_EVENT_KIND_KEY_DOWN || key != VK_ESCAPE) {
                                return S_OK;
                            }
                            BOOL fullscreen = FALSE;
                            self->view->get_ContainsFullScreenElement(&fullscreen);
                            if (!fullscreen) {
                                args->put_Handled(TRUE);
                                self->post([](WebView* w) {
                                    if (w->onEscape) {
                                        w->onEscape();
                                    }
                                });
                            }
                            return S_OK;
                        })
                        .get(),
                &token);

        auto changed = [weak](ICoreWebView2*, IUnknown*) -> HRESULT {
            if (auto self = weak.lock()) {
                self->stateChanged();
            }
            return S_OK;
        };
        view->add_HistoryChanged(makeHandler<ICoreWebView2HistoryChangedEventHandler, ICoreWebView2*, IUnknown*>(
                                         IID_ICoreWebView2HistoryChangedEventHandler, changed)
                                         .get(),
                                 &token);
        view->add_DocumentTitleChanged(
                makeHandler<ICoreWebView2DocumentTitleChangedEventHandler, ICoreWebView2*, IUnknown*>(
                        IID_ICoreWebView2DocumentTitleChangedEventHandler, changed)
                        .get(),
                &token);
        view->add_SourceChanged(
                makeHandler<ICoreWebView2SourceChangedEventHandler, ICoreWebView2*,
                            ICoreWebView2SourceChangedEventArgs*>(
                        IID_ICoreWebView2SourceChangedEventHandler,
                        [weak](ICoreWebView2*, ICoreWebView2SourceChangedEventArgs*) -> HRESULT {
                            if (auto self = weak.lock()) {
                                self->stateChanged();
                            }
                            return S_OK;
                        })
                        .get(),
                &token);
        view->add_NavigationStarting(
                makeHandler<ICoreWebView2NavigationStartingEventHandler, ICoreWebView2*,
                            ICoreWebView2NavigationStartingEventArgs*>(
                        IID_ICoreWebView2NavigationStartingEventHandler,
                        [weak](ICoreWebView2*, ICoreWebView2NavigationStartingEventArgs*) -> HRESULT {
                            if (auto self = weak.lock()) {
                                self->loading = true;
                                self->stateChanged();
                            }
                            return S_OK;
                        })
                        .get(),
                &token);
        view->add_NavigationCompleted(
                makeHandler<ICoreWebView2NavigationCompletedEventHandler, ICoreWebView2*,
                            ICoreWebView2NavigationCompletedEventArgs*>(
                        IID_ICoreWebView2NavigationCompletedEventHandler,
                        [weak](ICoreWebView2*, ICoreWebView2NavigationCompletedEventArgs* args) -> HRESULT {
                            if (auto self = weak.lock()) {
                                self->loading = false;
                                self->stateChanged();
                                BOOL ok = FALSE;
                                args->get_IsSuccess(&ok);
                                self->post([ok](WebView* w) {
                                    if (w->onLoaded) {
                                        w->onLoaded(ok);
                                    }
                                });
                            }
                            return S_OK;
                        })
                        .get(),
                &token);
        // Links opening a new window (target="_blank", window.open) open in the box itself
        view->add_NewWindowRequested(
                makeHandler<ICoreWebView2NewWindowRequestedEventHandler, ICoreWebView2*,
                            ICoreWebView2NewWindowRequestedEventArgs*>(
                        IID_ICoreWebView2NewWindowRequestedEventHandler,
                        [weak](ICoreWebView2* sender, ICoreWebView2NewWindowRequestedEventArgs* args) -> HRESULT {
                            LPWSTR uri = nullptr;
                            if (SUCCEEDED(args->get_Uri(&uri)) && uri) {
                                args->put_Handled(TRUE);
                                sender->Navigate(uri);
                                CoTaskMemFree(uri);
                            }
                            return S_OK;
                        })
                        .get(),
                &token);
        view->add_ProcessFailed(
                makeHandler<ICoreWebView2ProcessFailedEventHandler, ICoreWebView2*,
                            ICoreWebView2ProcessFailedEventArgs*>(
                        IID_ICoreWebView2ProcessFailedEventHandler,
                        [weak](ICoreWebView2*, ICoreWebView2ProcessFailedEventArgs* args) -> HRESULT {
                            COREWEBVIEW2_PROCESS_FAILED_KIND kind;
                            if (SUCCEEDED(args->get_ProcessFailedKind(&kind)) &&
                                kind == COREWEBVIEW2_PROCESS_FAILED_KIND_BROWSER_PROCESS_EXITED) {
                                if (auto self = weak.lock()) {
                                    self->fail(_("The web browser process stopped."));
                                }
                            }
                            return S_OK;
                        })
                        .get(),
                &token);

        if (offscreen) {
            ComPtr<ICoreWebView2_8> v8;
            if (SUCCEEDED(view->QueryInterface(IID_ICoreWebView2_8, reinterpret_cast<void**>(v8.put()))) && v8) {
                v8->put_IsMuted(TRUE);
            }
        }
        controller->put_IsVisible(TRUE);
        apply();
        if (!pendingUrl.empty()) {
            open(pendingUrl);
            pendingUrl.clear();
        }
        if (!offscreen) {
            controller->MoveFocus(COREWEBVIEW2_MOVE_FOCUS_REASON_PROGRAMMATIC);
        }
        stateChanged();
    }

    /// Navigates to url. YouTube embed URLs are loaded in an <iframe> of the local embed page (see embedPageUrl).
    void open(const std::string& url) {
        if (isYouTubeEmbed(url)) {
            if (!embedHostMapped) {
                ComPtr<ICoreWebView2_3> v3;
                auto folder = embedFolder();
                embedHostMapped =
                        !folder.empty() &&
                        SUCCEEDED(view->QueryInterface(IID_ICoreWebView2_3, reinterpret_cast<void**>(v3.put()))) && v3 &&
                        SUCCEEDED(v3->SetVirtualHostNameToFolderMapping(
                                EMBED_HOST, folder.wstring().c_str(), COREWEBVIEW2_HOST_RESOURCE_ACCESS_KIND_DENY_CORS));
            }
            if (embedHostMapped) {
                view->Navigate(widen(embedPageUrl(url)).c_str());
                return;
            }
        }
        view->Navigate(widen(url).c_str());
    }
    bool embedHostMapped = false;

    double rasterizationScale() const {
        ComPtr<ICoreWebView2Controller3> c3;
        double s = 1.0;
        if (controller &&
            SUCCEEDED(controller->QueryInterface(IID_ICoreWebView2Controller3, reinterpret_cast<void**>(c3.put()))) &&
            c3) {
            c3->get_RasterizationScale(&s);
        }
        return s > 0 ? s : 1.0;
    }

    /// Moves the clip window and the web view to the last geometry
    void apply() {
        if (offscreen) {
            if (controller && !closed) {
                controller->put_Bounds(RECT{0, 0, offPxW, offPxH});
                controller->put_ZoomFactor(
                        std::clamp(static_cast<double>(offPxW) / (std::max(offW, 1) * rasterizationScale()), 0.25, 5.0));
            }
            return;
        }
        if (!hasGeometry || !clip || closed) {
            return;
        }
        GdkWindow* gw = gtk_widget_get_window(canvas);
        if (!gw) {
            return;
        }
        int ox = 0;
        int oy = 0;
        if (!gtk_widget_get_has_window(canvas)) {
            GtkAllocation a;
            gtk_widget_get_allocation(canvas, &a);
            ox = a.x;
            oy = a.y;
        }
        const int scale = gdk_window_get_scale_factor(gw);
        auto toClient = [&](int x, int y) {
            int rx = 0;
            int ry = 0;
            gdk_window_get_root_coords(gw, ox + x, oy + y, &rx, &ry);
            POINT p{rx * scale, ry * scale};
            ScreenToClient(parent, &p);
            return p;
        };

        if (clipRect.width <= 0 || clipRect.height <= 0) {
            if (IsWindowVisible(clip)) {
                ShowWindow(clip, SW_HIDE);
            }
            lastClip = RECT{-1, -1, -1, -1};
            return;
        }
        const POINT c0 = toClient(clipRect.x, clipRect.y);
        const POINT c1 = toClient(clipRect.x + clipRect.width, clipRect.y + clipRect.height);
        const RECT cr{c0.x, c0.y, c1.x, c1.y};
        if (!sameRect(cr, lastClip) || !IsWindowVisible(clip)) {
            SetWindowPos(clip, HWND_TOP, cr.left, cr.top, cr.right - cr.left, cr.bottom - cr.top,
                         SWP_NOACTIVATE | SWP_SHOWWINDOW);
            lastClip = cr;
        }
        if (!controller) {
            return;
        }
        const POINT b0 = toClient(box.x, box.y);
        const POINT b1 = toClient(box.x + box.width, box.y + box.height);
        const RECT bounds{b0.x - c0.x, b0.y - c0.y, b1.x - c0.x, b1.y - c0.y};
        if (!sameRect(bounds, lastBounds)) {
            controller->put_Bounds(bounds);
            lastBounds = bounds;
        }
        const double zoom = std::clamp(static_cast<double>(b1.x - b0.x) /
                                               (std::max(cssWidth, 1) * rasterizationScale()),
                                       0.25, 5.0);
        if (std::abs(zoom - lastZoom) > 1e-3) {
            controller->put_ZoomFactor(zoom);
            lastZoom = zoom;
        }
    }

    void destroy() {
        closed = true;
        owner = nullptr;
        if (controller) {
            controller->Close();
        }
        view.reset();
        controller.reset();
        if (clip) {
            HWND focus = GetFocus();
            const bool hadFocus = focus == clip || IsChild(clip, focus);
            DestroyWindow(clip);
            clip = nullptr;
            if (hadFocus && parent) {
                SetFocus(parent);
            }
        }
    }
};

WebView::WebView(GtkWidget* canvas): impl(std::make_shared<Impl>()) {
    impl->owner = this;
    impl->canvas = canvas;
    impl->create();
}

WebView::WebView(GtkWidget* widget, int cssWidth, int cssHeight): impl(std::make_shared<Impl>()) {
    impl->owner = this;
    impl->canvas = widget;
    impl->offscreen = true;
    impl->offW = std::max(cssWidth, 16);
    impl->offH = std::max(cssHeight, 16);
    impl->create();
}

WebView::~WebView() { impl->destroy(); }

void WebView::evaluate(const std::string& script, std::function<void(std::string)> done) {
    auto finish = [weak = std::weak_ptr<Impl>(impl), done](std::string json) {
        Util::execInUiThread([weak, done, json = std::move(json)]() mutable {
            if (auto self = weak.lock(); self && self->owner && done) {
                done(std::move(json));
            }
        });
    };
    if (!impl->view) {
        finish("null");
        return;
    }
    auto h = makeHandler<ICoreWebView2ExecuteScriptCompletedHandler, HRESULT, LPCWSTR>(
            IID_ICoreWebView2ExecuteScriptCompletedHandler, [finish](HRESULT hr, LPCWSTR result) -> HRESULT {
                finish(SUCCEEDED(hr) && result ? narrow(result) : std::string("null"));
                return S_OK;
            });
    if (FAILED(impl->view->ExecuteScript(widen(script).c_str(), h.get()))) {
        finish("null");
    }
}

void WebView::navigate(const std::string& url) {
    if (impl->view) {
        impl->open(url);
    } else {
        impl->pendingUrl = url;
    }
}

void WebView::setGeometry(const GdkRectangle& box, const GdkRectangle& clip, int cssWidth) {
    impl->box = box;
    impl->clipRect = clip;
    impl->cssWidth = cssWidth;
    impl->hasGeometry = true;
    impl->apply();
}

void WebView::goBack() {
    if (impl->view) {
        impl->view->GoBack();
    }
}

void WebView::goForward() {
    if (impl->view) {
        impl->view->GoForward();
    }
}

void WebView::reload() {
    if (impl->view) {
        impl->view->Reload();
    }
}

void WebView::focus() {
    if (impl->controller) {
        impl->controller->MoveFocus(COREWEBVIEW2_MOVE_FOCUS_REASON_PROGRAMMATIC);
    }
}

bool WebView::isReady() const { return static_cast<bool>(impl->view); }

bool WebView::canGoBack() const {
    BOOL b = FALSE;
    if (impl->view) {
        impl->view->get_CanGoBack(&b);
    }
    return b;
}

bool WebView::canGoForward() const {
    BOOL b = FALSE;
    if (impl->view) {
        impl->view->get_CanGoForward(&b);
    }
    return b;
}

bool WebView::isLoading() const { return !impl->view || impl->loading; }

std::string WebView::currentUrl() const {
    LPWSTR s = nullptr;
    if (impl->view && SUCCEEDED(impl->view->get_Source(&s))) {
        return unwrapEmbedUrl(takeString(s));
    }
    return impl->pendingUrl;
}

std::string WebView::title() const {
    LPWSTR s = nullptr;
    if (impl->view && SUCCEEDED(impl->view->get_DocumentTitle(&s))) {
        return takeString(s);
    }
    return {};
}

void WebView::capture(std::function<void(std::string)> done) {
    auto finish = [weak = std::weak_ptr<Impl>(impl), done](std::string png) {
        Util::execInUiThread([weak, done, png = std::move(png)]() mutable {
            if (auto self = weak.lock(); self && self->owner) {
                done(std::move(png));
            }
        });
    };
    ComPtr<IStream> stream;
    if (!impl->view || FAILED(CreateStreamOnHGlobal(nullptr, TRUE, stream.put())) || !stream) {
        finish({});
        return;
    }
    auto h = makeHandler<ICoreWebView2CapturePreviewCompletedHandler, HRESULT>(
            IID_ICoreWebView2CapturePreviewCompletedHandler, [stream, finish](HRESULT hr) -> HRESULT {
                std::string png;
                HGLOBAL mem = nullptr;
                STATSTG st{};
                if (SUCCEEDED(hr) && SUCCEEDED(GetHGlobalFromStream(stream.get(), &mem)) &&
                    SUCCEEDED(stream->Stat(&st, STATFLAG_NONAME))) {
                    if (const void* p = GlobalLock(mem)) {
                        png.assign(static_cast<const char*>(p), static_cast<size_t>(st.cbSize.QuadPart));
                        GlobalUnlock(mem);
                    }
                }
                finish(std::move(png));
                return S_OK;
            });
    if (FAILED(impl->view->CapturePreview(COREWEBVIEW2_CAPTURE_PREVIEW_IMAGE_FORMAT_PNG, stream.get(), h.get()))) {
        finish({});
    }
}

#endif

}  // namespace xoj::web
