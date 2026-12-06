#include "FreshTheme.h"

#include <atomic>  // for atomic
#include <string>  // for string

#include <gdk/gdk.h>  // for gdk_cairo_set_source_pixbuf
#include <glib.h>     // for g_warning
#include <gtk/gtk.h>  // for GtkCssProvider

#include "util/raii/CairoWrappers.h"  // for CairoSurfaceSPtr
#include "util/raii/GObjectSPtr.h"    // for GObjectSPtr
#include "util/StringUtils.h"         // for char_cast

namespace xoj::fresh {

namespace {

constexpr Palette LIGHT{
        false,
        Color{0xffe3ead5U},  // canvas
        Color{0xff0b4a4aU},  // primary
        Color{0xffe7f6b0U},  // onPrimary
        Color{0xffdcf08eU},  // accent
        Color{0xffffffffU},  // surface
        Color{0xffd6e2c4U},  // border
        Color{0xff12312fU},  // text
        Color{0xff6b7f78U},  // muted
        Color{0xff0b4a4aU},  // shadow
        0.10,
};

constexpr Palette DARK{
        true,
        Color{0xff072626U},  // canvas
        Color{0xffd8ee8aU},  // primary
        Color{0xff0b3a3aU},  // onPrimary
        Color{0xffd8ee8aU},  // accent
        Color{0xff0e3d3cU},  // surface
        Color{0xff1f5755U},  // border
        Color{0xffeaf4d8U},  // text
        Color{0xff9db8aeU},  // muted
        Color{0xff000000U},  // shadow
        0.22,
};

std::atomic<const Palette*> activePalette{nullptr};

fs::path uiDirectory;

xoj::util::GObjectSPtr<GtkCssProvider> tokensProvider;
xoj::util::GObjectSPtr<GtkCssProvider> mainProvider;

void onParsingError(GtkCssProvider*, GtkCssSection* section, GError* error, gpointer) {
    g_warning("Fresh theme CSS: line %u: %s", gtk_css_section_get_start_line(section) + 1, error->message);
}

auto loadProvider(const fs::path& file) -> xoj::util::GObjectSPtr<GtkCssProvider> {
    xoj::util::GObjectSPtr<GtkCssProvider> provider(gtk_css_provider_new(), xoj::util::adopt);
    g_signal_connect(provider.get(), "parsing-error", G_CALLBACK(onParsingError), nullptr);
    gtk_css_provider_load_from_path(provider.get(), char_cast(file.u8string().c_str()), nullptr);
    return provider;
}

void removeProvider(xoj::util::GObjectSPtr<GtkCssProvider>& provider) {
    if (provider) {
        gtk_style_context_remove_provider_for_screen(gdk_screen_get_default(), GTK_STYLE_PROVIDER(provider.get()));
        provider.reset();
    }
}

void addProvider(const xoj::util::GObjectSPtr<GtkCssProvider>& provider) {
    // +1 so the theme wins over xournalpp.css, which is loaded at APPLICATION priority
    gtk_style_context_add_provider_for_screen(gdk_screen_get_default(), GTK_STYLE_PROVIDER(provider.get()),
                                              GTK_STYLE_PROVIDER_PRIORITY_APPLICATION + 1);
}

// Backdrop cache (UI thread only)
std::string cachedBackdropPath;
xoj::util::CairoSurfaceSPtr cachedBackdrop;
bool cachedBackdropFailed = false;

auto loadBackdrop(const fs::path& imagePath) -> cairo_surface_t* {
    fs::path path = imagePath.empty() ? uiDirectory / "pixmaps" / "backdrop-quilt.jpg" : imagePath;
    std::string key{char_cast(path.u8string())};
    if (key == cachedBackdropPath) {
        return cachedBackdropFailed ? nullptr : cachedBackdrop.get();
    }
    cachedBackdropPath = key;
    cachedBackdrop.reset();
    cachedBackdropFailed = true;

    GError* err = nullptr;
    xoj::util::GObjectSPtr<GdkPixbuf> pixbuf(gdk_pixbuf_new_from_file(key.c_str(), &err),
                                             xoj::util::adopt);
    if (!pixbuf) {
        g_warning("Fresh theme: cannot load canvas backdrop \"%s\": %s", key.c_str(), err ? err->message : "?");
        if (err) {
            g_error_free(err);
        }
        return nullptr;
    }
    const int w = gdk_pixbuf_get_width(pixbuf.get());
    const int h = gdk_pixbuf_get_height(pixbuf.get());
    xoj::util::CairoSurfaceSPtr surface(cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h), xoj::util::adopt);
    cairo_t* cr = cairo_create(surface.get());
    gdk_cairo_set_source_pixbuf(cr, pixbuf.get(), 0, 0);
    cairo_paint(cr);
    cairo_destroy(cr);

    cachedBackdrop = std::move(surface);
    cachedBackdropFailed = false;
    return cachedBackdrop.get();
}

}  // namespace

void applyStyle(const fs::path& uiDir, bool enabled, bool dark) {
    uiDirectory = uiDir;
    removeProvider(tokensProvider);
    removeProvider(mainProvider);

    if (!enabled) {
        activePalette = nullptr;
        return;
    }
    activePalette = dark ? &DARK : &LIGHT;

    // Tokens first, so the @fr_* colours are known when fresh.css rules are resolved.
    tokensProvider = loadProvider(uiDir / (dark ? "fresh-dark.css" : "fresh-light.css"));
    mainProvider = loadProvider(uiDir / "fresh.css");
    addProvider(tokensProvider);
    addProvider(mainProvider);
}

auto active() -> const Palette* { return activePalette.load(); }

auto resolve(Color settingValue, Color upstreamDefault, Color themed) -> Color {
    if (active() != nullptr && settingValue == upstreamDefault) {
        return themed;
    }
    return settingValue;
}

void paintBackdrop(cairo_t* cr, const fs::path& imagePath, double opacity) {
    if (opacity <= 0.0) {
        return;
    }
    cairo_surface_t* img = loadBackdrop(imagePath);
    if (!img) {
        return;
    }
    cairo_save(cr);
    cairo_pattern_t* pattern = cairo_pattern_create_for_surface(img);
    cairo_pattern_set_extend(pattern, CAIRO_EXTEND_REPEAT);
    cairo_set_source(cr, pattern);
    cairo_paint_with_alpha(cr, opacity);
    cairo_pattern_destroy(pattern);
    cairo_restore(cr);
}

void drawPageShadow(cairo_t* cr, const Palette& p, double x, double y, double width, double height) {
    // A few stacked, growing rectangles approximate a soft blurred shadow, offset slightly downwards.
    constexpr int LAYERS = 8;
    cairo_save(cr);
    for (int i = LAYERS; i >= 1; --i) {
        const double grow = i * 1.25;
        const double a = p.shadowAlpha * (1.0 - static_cast<double>(i - 1) / LAYERS) / 2.2;
        Util::cairo_set_source_rgbi(cr, p.shadow, a);
        cairo_rectangle(cr, x - grow, y - grow + 2.5, width + 2 * grow, height + 2 * grow);
        cairo_fill(cr);
    }
    cairo_restore(cr);
}

}  // namespace xoj::fresh
