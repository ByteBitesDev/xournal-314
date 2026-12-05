/*
 * Xournal++
 *
 * A Krita-style colour selector: hue ring around a saturation/value square, HSV and RGB channel sliders with
 * numeric fields, new/previous colour preview, hex entry and a strip of recently used colours.
 *
 * @license GNU GPLv2 or later
 */

#pragma once

#include <array>       // for array
#include <functional>  // for function
#include <string>      // for string
#include <vector>      // for vector

#include <gtk/gtk.h>  // for GtkWidget

#include "util/Color.h"               // for Color
#include "util/raii/CairoWrappers.h"  // for CairoSurfaceSPtr

class ColorWheel final {
public:
    /**
     * Creates a new colour selector. The returned object is owned by its widget (see getWidget()) and is deleted when
     * that widget is destroyed.
     */
    static ColorWheel* create(Color initial);

    /// A small hue-ring icon with `center` drawn in the middle (used for the "select colour" toolbar button)
    static GtkWidget* newIcon(Color center, int size);

    /// Remember a colour in the "recent colours" strip (shared by all selectors, kept for the session)
    static void addToHistory(Color c);

    GtkWidget* getWidget() const;

    Color getColor() const;
    void setColor(Color c);

    /// Called whenever the user changes the colour (not when setColor() is called)
    void setOnChanged(std::function<void(Color)> cb);

    ColorWheel(const ColorWheel&) = delete;
    ColorWheel& operator=(const ColorWheel&) = delete;
    ~ColorWheel();

private:
    enum class Channel { H, S, V, R, G, B };
    enum class DragZone { NONE, RING, SQUARE };

    struct Slider {
        ColorWheel* self = nullptr;
        Channel channel = Channel::H;
        GtkWidget* bar = nullptr;
        GtkWidget* entry = nullptr;
    };

    /// Layout of the ring + square selector, in widget coordinates
    struct Geometry {
        double cx, cy;      ///< Centre
        double outer;       ///< Outer radius of the hue ring
        double inner;       ///< Inner radius of the hue ring
        double x0, y0;      ///< Top-left corner of the square
        int side;           ///< Side of the square, in px
    };

    explicit ColorWheel(Color initial);

    GtkWidget* buildSelector();
    GtkWidget* buildPreviewRow();
    GtkWidget* buildSliders();
    GtkWidget* buildHistory();

    void setHsvFromColor(Color c);
    void userChanged();
    void syncControls();

    // Ring + square
    Geometry geometry() const;
    void selectorPress(double x, double y);
    void selectorDrag(double x, double y);
    void drawSelector(cairo_t* cr);
    void ensureRingSurface(int size, const Geometry& g);
    void ensureSquareSurface(int side);

    // Channel sliders
    static int channelMax(Channel ch);
    double channelValue(Channel ch) const;  ///< In [0, 1]
    void setChannelValue(Channel ch, double t);
    void drawSlider(const Slider& s, cairo_t* cr, int w, int h) const;
    void applyEntry(const Slider& s);
    void stepChannel(Channel ch, int steps);

    // Recent colours
    void drawHistory(cairo_t* cr, int w, int h) const;
    void pickHistory(double x);

    GtkWidget* box = nullptr;
    GtkWidget* selector = nullptr;
    GtkWidget* preview = nullptr;
    GtkWidget* hexEntry = nullptr;
    GtkWidget* history = nullptr;
    std::array<Slider, 6> sliders{};

    double hue = 0.0;         ///< [0, 1)
    double saturation = 0.0;  ///< [0, 1]
    double value = 1.0;       ///< [0, 1]
    Color previousColor;      ///< The colour when the selector was opened

    xoj::util::CairoSurfaceSPtr ring;  ///< Cached rendering of the hue ring
    int ringSize = 0;
    xoj::util::CairoSurfaceSPtr square;  ///< Cached rendering of the saturation/value square
    int squareSide = 0;
    double squareHue = -1.0;

    DragZone drag = DragZone::NONE;
    bool updatingControls = false;
    std::function<void(Color)> onChanged;

    static std::vector<Color> recentColors;
    static std::string lastTab;  ///< Name of the slider tab shown last ("hsv" or "rgb")
};
