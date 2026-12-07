/*
 * Xournal++
 *
 * A live web page shown over a part of the canvas: a Microsoft Edge WebView2 (Chromium) control hosted in a native
 * child window of the main window. Only available on Windows builds with ENABLE_WEBVIEW; elsewhere available() is false.
 *
 * Everything here runs on the UI thread. WebView2 is created asynchronously: calls made before it is ready are applied
 * once it is.
 *
 * @license GNU GPLv2 or later
 */

#pragma once

#include <functional>
#include <memory>
#include <string>

#include <gtk/gtk.h>

namespace xoj::web {

/// True if live web views can be created (WebView2 runtime and loader found)
bool available();
/// Why available() is false (empty otherwise)
std::string unavailableReason();

/// Adds https:// to a URL without scheme ("example.org" -> "https://example.org")
std::string normalizeUrl(std::string url);

/// PNG picture shown in a web box until a screenshot of the page replaces it: a globe and the URL
std::string placeholderPng(const std::string& url, int width, int height);

/// Scales a PNG down to `maxWidth` pixels wide (returns it unchanged if it is narrower or cannot be read)
std::string shrinkPng(std::string png, int maxWidth);
/// Screenshots wider than this are scaled down before they are stored in the document
constexpr int MAX_SCREENSHOT_WIDTH = 1600;

/// JavaScript returning what was done in the page (scroll position, form fields, media time, Desmos graph...) as an
/// object, or null. The page can provide its own state with `window.xournal = {getState(), setState(s)}`.
std::string collectStateScript();
/// JavaScript restoring a state returned by collectStateScript() (a JSON text), waiting for the page to be ready
std::string restoreStateScript(const std::string& stateJson);

class WebView {
public:
    /// @param canvas The widget the geometry is relative to (the canvas). The web view is a child of its toplevel.
    explicit WebView(GtkWidget* canvas);
    /// A hidden web view (for screenshots) with a cssWidth × cssHeight viewport, muted.
    /// @param widget Any widget of the main window
    WebView(GtkWidget* widget, int cssWidth, int cssHeight);
    ~WebView();
    WebView(const WebView&) = delete;
    WebView& operator=(const WebView&) = delete;

    void navigate(const std::string& url);
    /**
     * Places the web view. Rectangles are in canvas widget coordinates (logical pixels).
     * @param box  Where the whole page is shown (may extend outside `clip`)
     * @param clip The visible part of it; empty hides the view
     * @param cssWidth Layout viewport width in CSS pixels: the page is zoomed so this width fills `box`
     */
    void setGeometry(const GdkRectangle& box, const GdkRectangle& clip, int cssWidth);

    void goBack();
    void goForward();
    void reload();
    void focus();

    bool isReady() const;
    bool canGoBack() const;
    bool canGoForward() const;
    bool isLoading() const;
    std::string currentUrl() const;
    std::string title() const;

    /// Screenshot of the page as PNG data (empty on failure). `done` is called later, on the UI thread, only if this
    /// WebView still exists.
    void capture(std::function<void(std::string png)> done);

    /// Runs JavaScript in the page; `done` gets the result as JSON ("null" on failure), later on the UI thread, only if
    /// this WebView still exists.
    void evaluate(const std::string& script, std::function<void(std::string json)> done);

    /// A navigation finished (true if it succeeded). Called from the main loop.
    std::function<void(bool)> onLoaded;
    /// Esc pressed in the page (not while an element is fullscreen). Called from the main loop, never re-entrantly.
    std::function<void()> onEscape;
    /// Navigation, title or history changed
    std::function<void()> onStateChanged;
    /// Creation or the browser process failed. Called from the main loop.
    std::function<void(const std::string&)> onError;

    struct Impl;

private:
    std::shared_ptr<Impl> impl;
};

}  // namespace xoj::web
