#include "VideoPlaybackView.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>

#include "control/video/VideoPlaybackHandler.h"
#include "model/Element.h"
#include "util/raii/CairoWrappers.h"
#include "view/Repaintable.h"
#include "view/View.h"

using namespace xoj::view;

VideoPlaybackView::VideoPlaybackView(const VideoPlaybackHandler* handler, Repaintable* parent):
        OverlayView(parent), handler(handler) {}

VideoPlaybackView::~VideoPlaybackView() noexcept = default;

bool VideoPlaybackView::isViewOf(const OverlayBase* overlay) const { return overlay == handler; }

static std::string formatTime(double s) {
    const auto total = static_cast<long>(std::max(0.0, s));
    char buf[32];
    if (total >= 3600) {
        std::snprintf(buf, sizeof(buf), "%ld:%02ld:%02ld", total / 3600, (total / 60) % 60, total % 60);
    } else {
        std::snprintf(buf, sizeof(buf), "%ld:%02ld", total / 60, total % 60);
    }
    return buf;
}

static void drawPlayIcon(cairo_t* cr, const xoj::util::Rectangle<double>& r, bool playing) {
    const double cx = r.x + r.width / 2;
    const double cy = r.y + r.height / 2;
    const double s = 0.22 * r.height;
    if (playing) {
        cairo_rectangle(cr, cx - 0.8 * s, cy - s, 0.55 * s, 2 * s);
        cairo_rectangle(cr, cx + 0.25 * s, cy - s, 0.55 * s, 2 * s);
    } else {
        cairo_move_to(cr, cx - 0.7 * s, cy - s);
        cairo_line_to(cr, cx + s, cy);
        cairo_line_to(cr, cx - 0.7 * s, cy + s);
        cairo_close_path(cr);
    }
    cairo_fill(cr);
}

static void drawMuteIcon(cairo_t* cr, const xoj::util::Rectangle<double>& r, bool muted, double u) {
    const double cx = r.x + r.width / 2;
    const double cy = r.y + r.height / 2;
    const double s = 0.2 * r.height;
    // Speaker
    cairo_move_to(cr, cx - 1.2 * s, cy - 0.45 * s);
    cairo_line_to(cr, cx - 0.6 * s, cy - 0.45 * s);
    cairo_line_to(cr, cx + 0.1 * s, cy - s);
    cairo_line_to(cr, cx + 0.1 * s, cy + s);
    cairo_line_to(cr, cx - 0.6 * s, cy + 0.45 * s);
    cairo_line_to(cr, cx - 1.2 * s, cy + 0.45 * s);
    cairo_close_path(cr);
    cairo_fill(cr);
    cairo_set_line_width(cr, 1.6 * u);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    if (muted) {
        cairo_move_to(cr, cx + 0.45 * s, cy - 0.45 * s);
        cairo_line_to(cr, cx + 1.25 * s, cy + 0.45 * s);
        cairo_move_to(cr, cx + 1.25 * s, cy - 0.45 * s);
        cairo_line_to(cr, cx + 0.45 * s, cy + 0.45 * s);
        cairo_stroke(cr);
    } else {
        cairo_new_sub_path(cr);
        cairo_arc(cr, cx + 0.1 * s, cy, 0.7 * s, -0.8, 0.8);
        cairo_new_sub_path(cr);
        cairo_arc(cr, cx + 0.1 * s, cy, 1.15 * s, -0.8, 0.8);
        cairo_stroke(cr);
    }
}

static void drawLoopIcon(cairo_t* cr, const xoj::util::Rectangle<double>& r, double u) {
    const double cx = r.x + r.width / 2;
    const double cy = r.y + r.height / 2;
    const double s = 0.22 * r.height;
    cairo_set_line_width(cr, 1.6 * u);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    cairo_new_sub_path(cr);
    cairo_arc(cr, cx, cy, s, 0.35, 2 * M_PI - 0.35);
    cairo_stroke(cr);
    // Arrow head at the end of the arc
    const double a = 2 * M_PI - 0.35;
    const double ex = cx + s * std::cos(a);
    const double ey = cy + s * std::sin(a);
    const double h = 0.55 * s;
    cairo_move_to(cr, ex + h, ey);
    cairo_line_to(cr, ex - 0.1 * h, ey - h);
    cairo_line_to(cr, ex - 0.25 * h, ey + 0.6 * h);
    cairo_close_path(cr);
    cairo_fill(cr);
}

void VideoPlaybackView::draw(cairo_t* cr) const {
    const auto& rect = handler->getRect();
    xoj::util::CairoSaveGuard guard(cr);

    // Video frame (until the first frame arrives, the poster underneath stays visible). It is drawn at the video's
    // place in the stacking order: the elements above the video are drawn again over the frame.
    if (auto frame = handler->getFrame(); frame) {
        const int fw = cairo_image_surface_get_width(frame.get());
        const int fh = cairo_image_surface_get_height(frame.get());
        if (fw > 0 && fh > 0) {
            xoj::util::CairoSaveGuard g2(cr);
            cairo_rectangle(cr, rect.x, rect.y, rect.width, rect.height);
            cairo_clip(cr);

            // Draw the frame in a group, so nothing reaches the screen if the video's element is gone
            cairo_push_group(cr);
            {
                xoj::util::CairoSaveGuard g3(cr);
                cairo_translate(cr, rect.x, rect.y);
                cairo_scale(cr, rect.width / fw, rect.height / fh);
                cairo_set_source_surface(cr, frame.get(), 0, 0);
                cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_GOOD);
                cairo_paint(cr);
            }
            const auto ctx = handler->renderContext(cr);
            const bool hostOnPage = handler->forEachElementAbove(
                    [&](const Element* e) { ElementView::createFromElement(e)->draw(ctx); });
            cairo_pop_group_to_source(cr);
            if (!hostOnPage) {
                return;
            }
            cairo_paint(cr);
        }
    }

    const auto l = handler->layout(parent->getZoom());
    const double u = l.unit;

    // Control bar
    cairo_set_source_rgba(cr, 0, 0, 0, 0.55);
    cairo_rectangle(cr, l.bar.x, l.bar.y, l.bar.width, l.bar.height);
    cairo_fill(cr);

    cairo_set_source_rgba(cr, 1, 1, 1, 0.95);
    drawPlayIcon(cr, l.play, handler->isPlaying());

    const double dur = handler->getDuration();
    const double pos = std::min(handler->getPosition(), dur > 0 ? dur : 0.0);

    if (l.track.width > 0) {
        const double ty = l.track.y + l.track.height / 2;
        cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
        cairo_set_line_width(cr, 4 * u);
        cairo_set_source_rgba(cr, 1, 1, 1, 0.3);
        cairo_move_to(cr, l.track.x, ty);
        cairo_line_to(cr, l.track.x + l.track.width, ty);
        cairo_stroke(cr);
        const double f = dur > 0 ? std::clamp(pos / dur, 0.0, 1.0) : 0.0;
        const double kx = l.track.x + f * l.track.width;
        cairo_set_source_rgba(cr, 1, 1, 1, 0.95);
        cairo_move_to(cr, l.track.x, ty);
        cairo_line_to(cr, kx, ty);
        cairo_stroke(cr);
        cairo_arc(cr, kx, ty, 6 * u, 0, 2 * M_PI);
        cairo_fill(cr);
    }

    if (l.time.width > 0) {
        const std::string text = formatTime(pos) + " / " + formatTime(dur);
        cairo_select_font_face(cr, "Sans", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_NORMAL);
        cairo_set_font_size(cr, 11 * u);
        cairo_text_extents_t ext;
        cairo_text_extents(cr, text.c_str(), &ext);
        cairo_move_to(cr, l.time.x + (l.time.width - ext.width) / 2 - ext.x_bearing,
                      l.time.y + l.time.height / 2 - ext.height / 2 - ext.y_bearing);
        cairo_set_source_rgba(cr, 1, 1, 1, 0.9);
        cairo_show_text(cr, text.c_str());
    }

    cairo_set_source_rgba(cr, 1, 1, 1, handler->isMuted() ? 0.6 : 0.95);
    drawMuteIcon(cr, l.mute, handler->isMuted(), u);

    if (handler->getLoop()) {
        cairo_set_source_rgba(cr, 0.84, 0.93, 0.54, 1.0);  // Fresh lime: loop on
    } else {
        cairo_set_source_rgba(cr, 1, 1, 1, 0.5);
    }
    drawLoopIcon(cr, l.loop, u);
}
