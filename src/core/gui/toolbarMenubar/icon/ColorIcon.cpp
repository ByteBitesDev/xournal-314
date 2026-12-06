#include "ColorIcon.h"

#include <cmath>  // for M_PI

#include "gui/theme/FreshTheme.h"
#include "util/raii/CairoWrappers.h"
#include "util/raii/GObjectSPtr.h"

namespace ColorIcon {
/**
 * Create a new GtkImage with preview color
 */
auto newGtkImage(Color color, int size, bool circle, std::optional<Color> secondaryColor) -> GtkWidget* {
    xoj::util::GObjectSPtr<GdkPixbuf> img(newGdkPixbuf(color, size, circle, secondaryColor));
    GtkWidget* w = gtk_image_new_from_pixbuf(img.get());
    gtk_widget_show(w);
    return w;
}

/**
 * Create a new GdkPixbuf* with preview color
 */
auto newGdkPixbuf(Color color, int size, bool circle, std::optional<Color> secondaryColor)
        -> xoj::util::GObjectSPtr<GdkPixbuf> {
    xoj::util::CairoSurfaceSPtr buf(cairo_image_surface_create(CAIRO_FORMAT_ARGB32, size, size), xoj::util::adopt);
    xoj::util::CairoSPtr cr(cairo_create(buf.get()), xoj::util::adopt);

    Util::cairo_set_source_rgbi(cr.get(), color, 1);

    constexpr double PADDING = 1;

    const auto* fresh = xoj::fresh::active();

    if (circle) {
        const double mid = .5 * size;
        const double radius = mid - PADDING;
        cairo_arc(cr.get(), mid, mid, radius, 0, 2 * M_PI);
    } else if (fresh) {
        // Fresh UI: rounded "squircle" swatch
        const double r = 0.3 * size;
        const double a = PADDING + 0.5, b = size - PADDING - 0.5;
        cairo_new_sub_path(cr.get());
        cairo_arc(cr.get(), b - r, a + r, r, -M_PI / 2, 0);
        cairo_arc(cr.get(), b - r, b - r, r, 0, M_PI / 2);
        cairo_arc(cr.get(), a + r, b - r, r, M_PI / 2, M_PI);
        cairo_arc(cr.get(), a + r, a + r, r, M_PI, 3 * M_PI / 2);
        cairo_close_path(cr.get());
    } else {
        cairo_rectangle(cr.get(), PADDING, PADDING, size - 2 * PADDING, size - 2 * PADDING);
    }
    cairo_fill_preserve(cr.get());

    auto setOutline = [&]() {
        if (fresh) {
            Util::cairo_set_source_rgbi(cr.get(), fresh->text, 0.35);
        } else {
            cairo_set_source_rgba(cr.get(), 0, 0, 0, 1);
        }
    };
    setOutline();
    cairo_set_line_width(cr.get(), 1);
    cairo_stroke(cr.get());

    if (secondaryColor) {
        // Draw an indicator for the secondary color
        Util::cairo_set_source_rgbi(cr.get(), secondaryColor.value(), 1);

        const double indicatorMid = size - 2 * PADDING;
        const double indicatorRadius = (0.5 * size) - PADDING;
        // only draws the upper left quarter of the arc
        cairo_arc(cr.get(), indicatorMid, indicatorMid, indicatorRadius, M_PI, M_PI / 2);
        cairo_fill_preserve(cr.get());

        setOutline();
        cairo_set_line_width(cr.get(), 1);
        cairo_stroke(cr.get());
    }

    return xoj::util::GObjectSPtr<GdkPixbuf>(gdk_pixbuf_get_from_surface(buf.get(), 0, 0, size, size),
                                             xoj::util::adopt);
}
};  // namespace ColorIcon
