/*
 * Xournal++ (fork)
 *
 * "Fresh" UI theme: lime + deep-teal CSS theme, plus the colours used by Cairo-drawn
 * surfaces (canvas backdrop, page shadow/border, sidebar badges).
 *
 * @license GNU GPLv2 or later
 */

#pragma once

#include <cairo.h>  // for cairo_t

#include "util/Color.h"           // for Color
#include "filesystem.h"           // for path

namespace xoj::fresh {

/// Colours for things drawn with Cairo (they cannot be reached by CSS).
struct Palette {
    bool dark;
    Color canvas;       ///< area around the pages
    Color primary;      ///< teal (light) / lime (dark): selection border, badges
    Color onPrimary;    ///< text drawn on top of `primary`
    Color accent;       ///< lime
    Color surface;      ///< card / toolbar colour
    Color border;       ///< hairlines
    Color text;
    Color muted;
    Color shadow;       ///< tint of page shadows
    double shadowAlpha; ///< strength of page shadows
};

/// UI font used for Cairo-drawn labels (sidebar page numbers etc.)
constexpr const char* UI_FONT = "Segoe UI";

/**
 * (Un)load the Fresh CSS (fresh.css + fresh-light/dark.css tokens) for the whole screen.
 * Called from MainWindow::updateColorscheme(). `uiDir` is the folder holding the .css files.
 */
void applyStyle(const fs::path& uiDir, bool enabled, bool dark);

/// The active palette, or nullptr when the classic look is used. Safe to call from any thread.
const Palette* active();

/**
 * A colour setting whose value is still the upstream default follows the theme;
 * a colour the user picked explicitly wins.
 */
Color resolve(Color settingValue, Color upstreamDefault, Color themed);

/**
 * Paint the canvas backdrop image as a repeating pattern over the current clip, with the given opacity.
 * `imagePath` empty means the bundled quilt image (ui/pixmaps/backdrop-quilt.jpg). The image is cached.
 * Must be called from the UI thread. Does nothing if the image cannot be loaded.
 */
void paintBackdrop(cairo_t* cr, const fs::path& imagePath, double opacity);

/// Soft page shadow in the palette's tint (replaces the black bitmap shadow while the theme is active).
void drawPageShadow(cairo_t* cr, const Palette& p, double x, double y, double width, double height);

}  // namespace xoj::fresh
