#include "WebLiveView.h"

#include <cmath>
#include <string>

#include <glib.h>

#include "control/web/WebLiveHandler.h"
#include "util/i18n.h"
#include "util/raii/CairoWrappers.h"
#include "view/Repaintable.h"

using namespace xoj::view;
using Rect = xoj::util::Rectangle<double>;

WebLiveView::WebLiveView(const WebLiveHandler* handler, Repaintable* parent): OverlayView(parent), handler(handler) {}

WebLiveView::~WebLiveView() noexcept = default;

bool WebLiveView::isViewOf(const OverlayBase* overlay) const { return overlay == handler; }

namespace {
void chevron(cairo_t* cr, const Rect& r, bool left, double u) {
    const double cx = r.x + r.width / 2;
    const double cy = r.y + r.height / 2;
    const double s = 0.17 * r.height;
    const double d = left ? 1 : -1;
    cairo_set_line_width(cr, 2 * u);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
    cairo_move_to(cr, cx + 0.5 * s * d, cy - s);
    cairo_line_to(cr, cx - 0.5 * s * d, cy);
    cairo_line_to(cr, cx + 0.5 * s * d, cy + s);
    cairo_stroke(cr);
}

void reloadIcon(cairo_t* cr, const Rect& r, double u) {
    const double cx = r.x + r.width / 2;
    const double cy = r.y + r.height / 2;
    const double s = 0.2 * r.height;
    cairo_set_line_width(cr, 2 * u);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    cairo_new_sub_path(cr);
    cairo_arc(cr, cx, cy, s, -M_PI / 2 + 0.5, 2 * M_PI - M_PI / 2 - 0.1);
    cairo_stroke(cr);
    // Arrow head at the top
    const double ax = cx + s * std::cos(-M_PI / 2 - 0.1);
    const double ay = cy + s * std::sin(-M_PI / 2 - 0.1);
    cairo_move_to(cr, ax + 0.55 * s, ay);
    cairo_line_to(cr, ax - 0.1 * s, ay - 0.5 * s);
    cairo_line_to(cr, ax - 0.1 * s, ay + 0.5 * s);
    cairo_close_path(cr);
    cairo_fill(cr);
}

void openIcon(cairo_t* cr, const Rect& r, double u) {
    const double cx = r.x + r.width / 2;
    const double cy = r.y + r.height / 2;
    const double s = 0.2 * r.height;
    cairo_set_line_width(cr, 1.8 * u);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
    // Box open at the top right
    cairo_move_to(cr, cx + 0.1 * s, cy - s);
    cairo_line_to(cr, cx - s, cy - s);
    cairo_line_to(cr, cx - s, cy + s);
    cairo_line_to(cr, cx + s, cy + s);
    cairo_line_to(cr, cx + s, cy - 0.1 * s);
    cairo_stroke(cr);
    // Arrow to the top right
    cairo_move_to(cr, cx - 0.1 * s, cy + 0.1 * s);
    cairo_line_to(cr, cx + 1.1 * s, cy - 1.1 * s);
    cairo_move_to(cr, cx + 0.4 * s, cy - 1.1 * s);
    cairo_line_to(cr, cx + 1.1 * s, cy - 1.1 * s);
    cairo_line_to(cr, cx + 1.1 * s, cy - 0.4 * s);
    cairo_stroke(cr);
}

void closeIcon(cairo_t* cr, const Rect& r, double u) {
    const double cx = r.x + r.width / 2;
    const double cy = r.y + r.height / 2;
    const double s = 0.17 * r.height;
    cairo_set_line_width(cr, 2 * u);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    cairo_move_to(cr, cx - s, cy - s);
    cairo_line_to(cr, cx + s, cy + s);
    cairo_move_to(cr, cx + s, cy - s);
    cairo_line_to(cr, cx - s, cy + s);
    cairo_stroke(cr);
}

/// Shortens `text` (UTF-8) with an ellipsis until it fits in `width`
std::string elide(cairo_t* cr, std::string text, double width) {
    cairo_text_extents_t ext;
    cairo_text_extents(cr, text.c_str(), &ext);
    if (ext.x_advance <= width) {
        return text;
    }
    glong n = g_utf8_strlen(text.c_str(), -1);
    while (n > 1) {
        n = n * 4 / 5;
        const char* end = g_utf8_offset_to_pointer(text.c_str(), n);
        std::string t = std::string(text.c_str(), end) + "…";
        cairo_text_extents(cr, t.c_str(), &ext);
        if (ext.x_advance <= width) {
            return t;
        }
    }
    return "…";
}
}  // namespace

void WebLiveView::draw(cairo_t* cr) const {
    const auto l = handler->layout(parent->getZoom());
    const double u = l.unit;
    const auto& rect = handler->getRect();
    xoj::util::CairoSaveGuard guard(cr);

    // Lime frame: the box is live
    cairo_set_source_rgba(cr, 0.84, 0.93, 0.54, 1.0);
    cairo_set_line_width(cr, 2 * u);
    cairo_rectangle(cr, rect.x - u, rect.y - u, rect.width + 2 * u, rect.height + 2 * u);
    cairo_stroke(cr);

    cairo_select_font_face(cr, "Sans", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_NORMAL);
    cairo_set_font_size(cr, 12 * u);
    cairo_text_extents_t ext;

    // Until the browser shows (and while the screenshot is taken), the picture is dimmed with a message
    if (!handler->isReady() || handler->isClosing()) {
        cairo_set_source_rgba(cr, 0.04, 0.29, 0.29, 0.35);
        cairo_rectangle(cr, l.web.x, l.web.y, l.web.width, l.web.height);
        cairo_fill(cr);
        const std::string msg = handler->isClosing() ? _("Saving the page…") : _("Loading…");
        cairo_text_extents(cr, msg.c_str(), &ext);
        cairo_move_to(cr, l.web.x + (l.web.width - ext.width) / 2 - ext.x_bearing,
                      l.web.y + (l.web.height - ext.height) / 2 - ext.y_bearing);
        cairo_set_source_rgba(cr, 1, 1, 1, 0.95);
        cairo_show_text(cr, msg.c_str());
    }

    // Navigation bar (Fresh deep teal)
    cairo_set_source_rgba(cr, 0.043, 0.29, 0.29, 0.94);
    cairo_rectangle(cr, l.bar.x, l.bar.y, l.bar.width, l.bar.height);
    cairo_fill(cr);

    auto setIconColor = [&](bool enabled) { cairo_set_source_rgba(cr, 1, 1, 1, enabled ? 0.95 : 0.35); };
    const bool ready = handler->isReady() && !handler->isClosing();
    setIconColor(ready && handler->canGoBack());
    chevron(cr, l.back, true, u);
    setIconColor(ready && handler->canGoForward());
    chevron(cr, l.forward, false, u);
    setIconColor(ready);
    reloadIcon(cr, l.reload, u);
    setIconColor(true);
    openIcon(cr, l.open, u);
    closeIcon(cr, l.close, u);

    if (l.url.width > 0) {
        std::string text = handler->currentUrl();
        if (handler->isLoading() && ready) {
            text = std::string(_("Loading")) + " · " + text;
        }
        text = elide(cr, text, l.url.width);
        cairo_text_extents(cr, text.c_str(), &ext);
        cairo_move_to(cr, l.url.x - ext.x_bearing, l.url.y + l.url.height / 2 - ext.height / 2 - ext.y_bearing);
        cairo_set_source_rgba(cr, 0.85, 0.93, 0.54, 0.95);
        cairo_show_text(cr, text.c_str());
    }
}
