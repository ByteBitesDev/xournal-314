/*
 * Xournal++
 *
 * Shows a web box (an Image with a linked URL) as a live web page in place: a WebView2 window follows the box while
 * the canvas scrolls and zooms, with a navigation bar drawn on the page next to it. When it stops, a screenshot of the
 * page, its current URL and what was done in it (scroll position, form fields, Desmos graph...: see
 * xoj::web::collectStateScript) replace the box's picture (undoable); that state is restored the next time the box
 * goes live. Only one web box is live at a time.
 *
 * @license GNU GPLv2 or later
 */

#pragma once

#include <memory>
#include <string>

#include <gtk/gtk.h>

#include "model/OverlayBase.h"
#include "util/Rectangle.h"

class Image;
class XojPageView;

namespace xoj::web {
class WebView;
}

namespace xoj::view {
class OverlayView;
class Repaintable;
}  // namespace xoj::view

class WebLiveHandler final: public OverlayBase {
public:
    WebLiveHandler(XojPageView* pageView, const Image* host);
    ~WebLiveHandler() override;

    /// Non-empty if the page cannot be shown
    const std::string& getError() const { return error; }

    const Image* getHost() const { return host; }
    /// The box, in page coordinates
    const xoj::util::Rectangle<double>& getRect() const { return rect; }
    bool contains(double x, double y) const;

    struct Layout {
        xoj::util::Rectangle<double> bar;
        xoj::util::Rectangle<double> back;
        xoj::util::Rectangle<double> forward;
        xoj::util::Rectangle<double> reload;
        xoj::util::Rectangle<double> url;  ///< width 0 if there is no room
        xoj::util::Rectangle<double> open;
        xoj::util::Rectangle<double> close;
        xoj::util::Rectangle<double> web;  ///< Where the page is shown (the box, minus the bar if it is inside)
        double unit;                       ///< One screen pixel, in page coordinates
    };
    Layout layout(double zoom) const;
    bool isOnBar(double x, double y, double zoom) const;
    void onButtonPress(double x, double y, double zoom);

    auto createView(xoj::view::Repaintable* parent) const -> std::unique_ptr<xoj::view::OverlayView>;

    // Read by the view
    bool isReady() const;
    bool isLoading() const;
    bool canGoBack() const;
    bool canGoForward() const;
    bool isClosing() const { return closing; }
    std::string currentUrl() const;
    std::string title() const;

    /**
     * Ends live mode. With `keepScreenshot`, a screenshot of the page and its URL are first stored in the document
     * (asynchronously); the handler is deleted by the page view afterwards.
     */
    void finish(bool keepScreenshot);

    /// Ends the live web box anywhere in the application, if any (keeping its screenshot)
    static void stopActive();

private:
    static gboolean onTick(GtkWidget* widget, GdkFrameClock* clock, gpointer self);
    void updateGeometry();
    bool hostOnPage() const;
    void storeScreenshot(std::string png, const std::string& url, const std::string& stateJson);
    void repaintBar() const;

private:
    XojPageView* pageView;
    const Image* host;
    xoj::util::Rectangle<double> rect;
    int cssWidth;
    std::string error;
    std::unique_ptr<xoj::web::WebView> web;
    GtkWidget* canvas = nullptr;
    guint tickId = 0;
    unsigned ticks = 0;
    bool closing = false;
    bool restored = false;
    double lastZoom = 0;
    std::shared_ptr<bool> alive = std::make_shared<bool>(true);

    static WebLiveHandler* active;
    /// Larger page states (JSON) are not saved
    static constexpr size_t MAX_STATE_SIZE = 8 * 1024 * 1024;
};
