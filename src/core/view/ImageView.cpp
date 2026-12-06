#include "ImageView.h"

#include <algorithm>  // for clamp, min
#include <cmath>      // for M_PI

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
    // (video posters stay opaque: the play tool plays them)
    if (ctx.fadeOutNonAudio && !image->hasVideo()) {
        cairo_paint_with_alpha(cr, OPACITY_NO_AUDIO);
    } else {
        cairo_paint(cr);
    }

    cairo_restore(cr);

    if (ctx.showVideoBadges && image->hasVideo()) {
        drawPlayBadge(cr, image->getBoundingBox());
    }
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
