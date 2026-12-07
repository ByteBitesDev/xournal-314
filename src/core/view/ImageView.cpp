#include "ImageView.h"

#include <algorithm>  // for clamp, min
#include <cmath>      // for M_PI
#include <locale>     // for locale
#include <sstream>    // for ostringstream
#include <string>     // for string

#include <cairo.h>  // for cairo_image_surface_get_height, cairo_image...

#include "model/Image.h"  // for Image
#include "util/Matrix.h"  // for Matrix
#include "util/raii/CairoWrappers.h"  // for CairoSaveGuard
#include "view/View.h"    // for Context, OPACITY_NO_AUDIO, view

using namespace xoj::view;

ImageView::ImageView(const Image* image): image(image) {}

ImageView::~ImageView() = default;

void ImageView::draw(const Context& ctx) const {
    cairo_t* cr = ctx.cr;

    cairo_save(cr);

    cairo_surface_t* img = image->getImage();
    if (!img) {
        g_warning("Image could not be rendered");
        return;
    }

    cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
    image->getTransformation().transformCairo(cr);

    cairo_set_source_surface(cr, img, 0, 0);
    // make images translucent when highlighting elements with audio, as they can not have audio
    // (video posters and web boxes stay opaque: the play tool plays/opens them)
    if (ctx.fadeOutNonAudio && !image->hasVideo() && !image->hasWeb()) {
        cairo_paint_with_alpha(cr, OPACITY_NO_AUDIO);
    } else {
        cairo_paint(cr);
    }

    cairo_restore(cr);

    if (ctx.showVideoBadges && image->hasVideo()) {
        drawPlayBadge(cr, image->getBoundingBox());
    }
    if (const auto& url = image->getWebUrl(); url) {
        if (ctx.showVideoBadges) {
            drawWebBadge(cr, image->getBoundingBox());
        }
        // Clickable link to the page (only has an effect on PDF surfaces)
        const auto r = image->getBoundingBox();
        std::string escaped;
        for (char c: *url) {
            if (c == '\\' || c == '\'') {
                escaped += '\\';
            }
            escaped += c;
        }
        std::ostringstream attrs;
        attrs.imbue(std::locale::classic());
        attrs << "rect=[" << r.x << " " << r.y << " " << r.width << " " << r.height << "] uri='" << escaped << "'";
        cairo_tag_begin(cr, CAIRO_TAG_LINK, attrs.str().c_str());
        cairo_tag_end(cr, CAIRO_TAG_LINK);
    }
}

void ImageView::drawWebBadge(cairo_t* cr, const xoj::util::Rectangle<double>& r) {
    const double size = std::clamp(0.06 * std::min(r.width, r.height), 5.0, 14.0);
    const double cx = r.x + r.width - 1.6 * size;
    const double cy = r.y + 1.6 * size;

    xoj::util::CairoSaveGuard guard(cr);
    cairo_new_path(cr);
    cairo_arc(cr, cx, cy, size, 0, 2 * M_PI);
    cairo_set_source_rgba(cr, 0.043, 0.29, 0.29, 0.85);
    cairo_fill(cr);

    const double g = 0.62 * size;
    cairo_set_source_rgba(cr, 0.85, 0.93, 0.54, 0.95);
    cairo_set_line_width(cr, 0.12 * size);
    cairo_arc(cr, cx, cy, g, 0, 2 * M_PI);
    cairo_stroke(cr);
    cairo_move_to(cr, cx - g, cy);
    cairo_line_to(cr, cx + g, cy);
    cairo_stroke(cr);
    cairo_save(cr);
    cairo_translate(cr, cx, cy);
    cairo_scale(cr, 0.45, 1.0);
    cairo_arc(cr, 0, 0, g, 0, 2 * M_PI);
    cairo_restore(cr);
    cairo_stroke(cr);
}

void ImageView::drawPlayBadge(cairo_t* cr, const xoj::util::Rectangle<double>& r) {
    const double size = std::clamp(0.18 * std::min(r.width, r.height), 6.0, 36.0);
    const double cx = r.x + 0.5 * r.width;
    const double cy = r.y + 0.5 * r.height;

    xoj::util::CairoSaveGuard guard(cr);
    cairo_new_path(cr);
    cairo_arc(cr, cx, cy, size, 0, 2 * M_PI);
    cairo_set_source_rgba(cr, 0, 0, 0, 0.45);
    cairo_fill_preserve(cr);
    cairo_set_line_width(cr, 0.08 * size);
    cairo_set_source_rgba(cr, 1, 1, 1, 0.85);
    cairo_stroke(cr);

    const double t = 0.5 * size;
    cairo_move_to(cr, cx - 0.4 * t, cy - t);
    cairo_line_to(cr, cx + t, cy);
    cairo_line_to(cr, cx - 0.4 * t, cy + t);
    cairo_close_path(cr);
    cairo_set_source_rgba(cr, 1, 1, 1, 0.95);
    cairo_fill(cr);
}
