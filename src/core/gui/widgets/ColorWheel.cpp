#include "ColorWheel.h"

#include <algorithm>  // for clamp, min, max, find
#include <cmath>      // for atan2, cos, sin, hypot, lround, floor, fmod
#include <cstdint>    // for uint32_t, uint8_t
#include <cstdlib>    // for strtol
#include <numbers>    // for pi, sqrt2
#include <string>     // for string, to_string
#include <utility>    // for exchange

#include "util/Color.h"        // for rgb_to_hex_string
#include "util/gtk4_helper.h"  // for gtk_box_append, gtk_drawing_area_set_draw_func
#include "util/i18n.h"         // for _

std::vector<Color> ColorWheel::recentColors;
std::string ColorWheel::lastTab = "hsv";

namespace {
constexpr int SELECTOR_SIZE = 220;  ///< Requested size of the ring + square area, in px
constexpr int SLIDER_HEIGHT = 16;
constexpr int HISTORY_SWATCH = 18;
constexpr size_t HISTORY_MAX = 12;
constexpr double TWO_PI = 2.0 * std::numbers::pi;

auto toU8(double v) -> uint8_t { return static_cast<uint8_t>(std::lround(std::clamp(v, 0.0, 1.0) * 255.0)); }

/// Hue angle in [0, 1) for the vector (dx, dy) (screen coordinates: y points down). Red is on the right.
auto hueOf(double dx, double dy) -> double {
    double h = std::atan2(-dy, dx) / TWO_PI;
    return h < 0.0 ? h + 1.0 : h;
}

struct RGB {
    double r, g, b;
};
auto hsv(double h, double s, double v) -> RGB {
    RGB c{};
    gtk_hsv_to_rgb(h, s, v, &c.r, &c.g, &c.b);
    return c;
}
auto pack(const RGB& c) -> uint32_t {
    return 0xff000000U | (uint32_t(toU8(c.r)) << 16U) | (uint32_t(toU8(c.g)) << 8U) | uint32_t(toU8(c.b));
}

void setSource(cairo_t* cr, Color c) { cairo_set_source_rgb(cr, c.red / 255.0, c.green / 255.0, c.blue / 255.0); }

/// Black + white double outline, visible on any background
void strokeContrast(cairo_t* cr) {
    cairo_set_source_rgb(cr, 0, 0, 0);
    cairo_set_line_width(cr, 3.0);
    cairo_stroke_preserve(cr);
    cairo_set_source_rgb(cr, 1, 1, 1);
    cairo_set_line_width(cr, 1.0);
    cairo_stroke(cr);
}

auto scrollSteps(const GdkEventScroll* ev) -> int {
    switch (ev->direction) {
        case GDK_SCROLL_UP:
        case GDK_SCROLL_RIGHT:
            return 1;
        case GDK_SCROLL_DOWN:
        case GDK_SCROLL_LEFT:
            return -1;
        case GDK_SCROLL_SMOOTH:
            return ev->delta_y < 0 ? 1 : (ev->delta_y > 0 ? -1 : 0);
        default:
            return 0;
    }
}
}  // namespace

auto ColorWheel::create(Color initial) -> ColorWheel* { return new ColorWheel(initial); }

void ColorWheel::addToHistory(Color c) {
    c.alpha = 0xff;
    recentColors.erase(std::remove(recentColors.begin(), recentColors.end(), c), recentColors.end());
    recentColors.insert(recentColors.begin(), c);
    if (recentColors.size() > HISTORY_MAX) {
        recentColors.resize(HISTORY_MAX);
    }
}

ColorWheel::ColorWheel(Color initial): previousColor(initial) {
    previousColor.alpha = 0xff;
    for (size_t i = 0; i < sliders.size(); i++) {
        sliders[i].self = this;
        sliders[i].channel = static_cast<Channel>(i);
    }

    box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    gtk_widget_set_margin_start(box, 8);
    gtk_widget_set_margin_end(box, 8);
    gtk_widget_set_margin_top(box, 8);
    gtk_widget_set_margin_bottom(box, 8);
    // The widget owns this object
    g_object_set_data_full(G_OBJECT(box), "xoj-color-wheel", this,
                           +[](gpointer p) { delete static_cast<ColorWheel*>(p); });
    // Focus-out handlers may run while the children are being destroyed: ignore them from then on
    g_signal_connect(box, "destroy", G_CALLBACK(+[](GtkWidget*, gpointer self) {
                         static_cast<ColorWheel*>(self)->updatingControls = true;
                     }),
                     this);

    gtk_box_append(GTK_BOX(box), buildSelector());
    gtk_box_append(GTK_BOX(box), buildPreviewRow());
    gtk_box_append(GTK_BOX(box), buildSliders());
    gtk_box_append(GTK_BOX(box), buildHistory());

    setHsvFromColor(initial);
    syncControls();
    gtk_widget_show_all(box);
    gtk_widget_set_visible(history, !recentColors.empty());
}

ColorWheel::~ColorWheel() = default;

/*
 * Building the widgets
 */

auto ColorWheel::buildSelector() -> GtkWidget* {
    selector = gtk_drawing_area_new();
    gtk_widget_set_size_request(selector, SELECTOR_SIZE, SELECTOR_SIZE);
    gtk_widget_add_events(selector, GDK_BUTTON_PRESS_MASK | GDK_BUTTON_RELEASE_MASK | GDK_BUTTON1_MOTION_MASK |
                                            GDK_SCROLL_MASK);
    gtk_drawing_area_set_draw_func(
            GTK_DRAWING_AREA(selector),
            +[](GtkDrawingArea*, cairo_t* cr, int, int, gpointer self) {
                static_cast<ColorWheel*>(self)->drawSelector(cr);
            },
            this, nullptr);
    g_signal_connect(selector, "button-press-event",
                     G_CALLBACK(+[](GtkWidget*, GdkEventButton* ev, gpointer self) -> gboolean {
                         if (ev->button != 1) {
                             return false;
                         }
                         static_cast<ColorWheel*>(self)->selectorPress(ev->x, ev->y);
                         return true;
                     }),
                     this);
    g_signal_connect(selector, "motion-notify-event",
                     G_CALLBACK(+[](GtkWidget*, GdkEventMotion* ev, gpointer self) -> gboolean {
                         if (!(ev->state & GDK_BUTTON1_MASK)) {
                             return false;
                         }
                         static_cast<ColorWheel*>(self)->selectorDrag(ev->x, ev->y);
                         return true;
                     }),
                     this);
    g_signal_connect(selector, "button-release-event", G_CALLBACK(+[](GtkWidget*, GdkEventButton*, gpointer self) {
                         static_cast<ColorWheel*>(self)->drag = DragZone::NONE;
                         return false;
                     }),
                     this);
    // Mouse wheel over the selector rotates the hue
    g_signal_connect(selector, "scroll-event", G_CALLBACK(+[](GtkWidget*, GdkEventScroll* ev, gpointer self) {
                         static_cast<ColorWheel*>(self)->stepChannel(Channel::H, scrollSteps(ev));
                         return true;
                     }),
                     this);
    return selector;
}

auto ColorWheel::buildPreviewRow() -> GtkWidget* {
    auto* row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);

    preview = gtk_drawing_area_new();
    gtk_widget_set_size_request(preview, 64, 26);
    gtk_widget_add_events(preview, GDK_BUTTON_PRESS_MASK);
    gtk_widget_set_tooltip_text(preview, _("Left: new colour. Right: previous colour (click it to go back)."));
    gtk_drawing_area_set_draw_func(
            GTK_DRAWING_AREA(preview),
            +[](GtkDrawingArea*, cairo_t* cr, int w, int h, gpointer d) {
                auto* self = static_cast<ColorWheel*>(d);
                const double half = std::floor(w / 2.0);
                cairo_rectangle(cr, 0, 0, half, h);
                setSource(cr, self->getColor());
                cairo_fill(cr);
                cairo_rectangle(cr, half, 0, w - half, h);
                setSource(cr, self->previousColor);
                cairo_fill(cr);
                cairo_rectangle(cr, 0.5, 0.5, w - 1.0, h - 1.0);
                cairo_set_source_rgb(cr, 0.4, 0.4, 0.4);
                cairo_set_line_width(cr, 1.0);
                cairo_stroke(cr);
            },
            this, nullptr);
    g_signal_connect(preview, "button-press-event",
                     G_CALLBACK(+[](GtkWidget* w, GdkEventButton* ev, gpointer d) -> gboolean {
                         auto* self = static_cast<ColorWheel*>(d);
                         if (ev->button == 1 && ev->x >= gtk_widget_get_allocated_width(w) / 2.0 &&
                             self->getColor() != self->previousColor) {
                             self->setHsvFromColor(self->previousColor);
                             self->userChanged();
                         }
                         return true;
                     }),
                     this);
    gtk_box_append(GTK_BOX(row), preview);

    hexEntry = gtk_entry_new();
    gtk_entry_set_width_chars(GTK_ENTRY(hexEntry), 9);
    gtk_entry_set_max_length(GTK_ENTRY(hexEntry), 16);
    gtk_widget_set_tooltip_text(hexEntry, _("Hex colour code, e.g. #3366cc"));
    gtk_widget_set_hexpand(hexEntry, true);
    auto applyHex = +[](GtkWidget* entry, gpointer d) {
        auto* self = static_cast<ColorWheel*>(d);
        if (self->updatingControls) {
            return;
        }
        std::string text = gtk_entry_get_text(GTK_ENTRY(entry));
        if (text.size() == 6 && text.find_first_not_of("0123456789abcdefABCDEF") == std::string::npos) {
            text = "#" + text;
        }
        GdkRGBA rgba;
        if (gdk_rgba_parse(&rgba, text.c_str())) {
            Color c = Util::GdkRGBA_to_rgb(rgba);
            if (c != self->getColor()) {
                self->setHsvFromColor(c);
                self->userChanged();
                return;
            }
        }
        self->syncControls();  // Restore the text of the current colour
    };
    g_signal_connect(hexEntry, "activate", G_CALLBACK(applyHex), this);
    g_signal_connect(hexEntry, "focus-out-event",
                     G_CALLBACK(+[](GtkWidget* entry, GdkEvent*, gpointer d) -> gboolean {
                         auto* self = static_cast<ColorWheel*>(d);
                         if (!self->updatingControls &&
                             gtk_entry_get_text(GTK_ENTRY(entry)) != Util::rgb_to_hex_string(self->getColor())) {
                             g_signal_emit_by_name(entry, "activate");
                         }
                         return false;  // Let the event propagate
                     }),
                     this);
    gtk_box_append(GTK_BOX(row), hexEntry);
    return row;
}

auto ColorWheel::buildSliders() -> GtkWidget* {
    // One tab per colour model
    auto* stack = gtk_stack_new();
    gtk_stack_set_transition_type(GTK_STACK(stack), GTK_STACK_TRANSITION_TYPE_NONE);
    gtk_stack_set_homogeneous(GTK_STACK(stack), true);
    GtkWidget* grids[2];
    for (auto& grid: grids) {
        grid = gtk_grid_new();
        gtk_grid_set_row_spacing(GTK_GRID(grid), 4);
        gtk_grid_set_column_spacing(GTK_GRID(grid), 6);
    }
    gtk_stack_add_titled(GTK_STACK(stack), grids[0], "hsv", "HSV");
    gtk_stack_add_titled(GTK_STACK(stack), grids[1], "rgb", "RGB");

    const char* labels[] = {"H", "S", "V", "R", "G", "B"};
    const char* tooltips[] = {_("Hue (0–360°)"), _("Saturation (0–100%)"), _("Value / brightness (0–100%)"),
                              _("Red (0–255)"),  _("Green (0–255)"),       _("Blue (0–255)")};

    for (size_t i = 0; i < sliders.size(); i++) {
        Slider& s = sliders[i];
        GtkWidget* grid = grids[i / 3];
        const int row = static_cast<int>(i % 3);

        auto* label = gtk_label_new(labels[i]);
        gtk_widget_set_tooltip_text(label, tooltips[i]);
        gtk_grid_attach(GTK_GRID(grid), label, 0, row, 1, 1);

        s.bar = gtk_drawing_area_new();
        gtk_widget_set_size_request(s.bar, 120, SLIDER_HEIGHT);
        gtk_widget_set_hexpand(s.bar, true);
        gtk_widget_set_valign(s.bar, GTK_ALIGN_CENTER);
        gtk_widget_set_tooltip_text(s.bar, tooltips[i]);
        gtk_widget_add_events(s.bar, GDK_BUTTON_PRESS_MASK | GDK_BUTTON1_MOTION_MASK | GDK_SCROLL_MASK);
        gtk_drawing_area_set_draw_func(
                GTK_DRAWING_AREA(s.bar),
                +[](GtkDrawingArea*, cairo_t* cr, int w, int h, gpointer d) {
                    auto* sl = static_cast<Slider*>(d);
                    sl->self->drawSlider(*sl, cr, w, h);
                },
                &s, nullptr);
        g_signal_connect(s.bar, "button-press-event",
                         G_CALLBACK(+[](GtkWidget* w, GdkEventButton* ev, gpointer d) -> gboolean {
                             if (ev->button != 1) {
                                 return false;
                             }
                             auto* sl = static_cast<Slider*>(d);
                             const double width = std::max(1, gtk_widget_get_allocated_width(w) - 2);
                             sl->self->setChannelValue(sl->channel, std::clamp((ev->x - 1.0) / width, 0.0, 1.0));
                             sl->self->userChanged();
                             return true;
                         }),
                         &s);
        g_signal_connect(s.bar, "motion-notify-event",
                         G_CALLBACK(+[](GtkWidget* w, GdkEventMotion* ev, gpointer d) -> gboolean {
                             if (!(ev->state & GDK_BUTTON1_MASK)) {
                                 return false;
                             }
                             auto* sl = static_cast<Slider*>(d);
                             const double width = std::max(1, gtk_widget_get_allocated_width(w) - 2);
                             sl->self->setChannelValue(sl->channel, std::clamp((ev->x - 1.0) / width, 0.0, 1.0));
                             sl->self->userChanged();
                             return true;
                         }),
                         &s);
        g_signal_connect(s.bar, "scroll-event", G_CALLBACK(+[](GtkWidget*, GdkEventScroll* ev, gpointer d) {
                             auto* sl = static_cast<Slider*>(d);
                             sl->self->stepChannel(sl->channel, scrollSteps(ev));
                             return true;
                         }),
                         &s);
        gtk_grid_attach(GTK_GRID(grid), s.bar, 1, row, 1, 1);

        s.entry = gtk_entry_new();
        gtk_entry_set_width_chars(GTK_ENTRY(s.entry), 4);
        gtk_entry_set_max_length(GTK_ENTRY(s.entry), 4);
        gtk_entry_set_alignment(GTK_ENTRY(s.entry), 1.0);
        gtk_widget_set_tooltip_text(s.entry, tooltips[i]);
        g_signal_connect(s.entry, "activate", G_CALLBACK(+[](GtkEntry*, gpointer d) {
                             auto* sl = static_cast<Slider*>(d);
                             sl->self->applyEntry(*sl);
                         }),
                         &s);
        g_signal_connect(s.entry, "focus-out-event", G_CALLBACK(+[](GtkWidget*, GdkEvent*, gpointer d) -> gboolean {
                             auto* sl = static_cast<Slider*>(d);
                             sl->self->applyEntry(*sl);
                             return false;
                         }),
                         &s);
        // Up/Down arrows (with Shift: steps of 10) and the mouse wheel change the value
        g_signal_connect(s.entry, "key-press-event",
                         G_CALLBACK(+[](GtkWidget*, GdkEventKey* ev, gpointer d) -> gboolean {
                             const int step = (ev->state & GDK_SHIFT_MASK) ? 10 : 1;
                             auto* sl = static_cast<Slider*>(d);
                             if (ev->keyval == GDK_KEY_Up || ev->keyval == GDK_KEY_KP_Up) {
                                 sl->self->stepChannel(sl->channel, step);
                                 return true;
                             }
                             if (ev->keyval == GDK_KEY_Down || ev->keyval == GDK_KEY_KP_Down) {
                                 sl->self->stepChannel(sl->channel, -step);
                                 return true;
                             }
                             return false;
                         }),
                         &s);
        gtk_widget_add_events(s.entry, GDK_SCROLL_MASK);
        g_signal_connect(s.entry, "scroll-event", G_CALLBACK(+[](GtkWidget*, GdkEventScroll* ev, gpointer d) {
                             auto* sl = static_cast<Slider*>(d);
                             sl->self->stepChannel(sl->channel, scrollSteps(ev));
                             return true;
                         }),
                         &s);
        gtk_grid_attach(GTK_GRID(grid), s.entry, 2, row, 1, 1);
    }

    auto* switcher = gtk_stack_switcher_new();
    gtk_stack_switcher_set_stack(GTK_STACK_SWITCHER(switcher), GTK_STACK(stack));
    gtk_widget_set_halign(switcher, GTK_ALIGN_CENTER);

    // Remember the chosen tab for the next time a selector is opened
    gtk_widget_show_all(stack);  // A GtkStack only switches to visible children
    gtk_stack_set_visible_child_name(GTK_STACK(stack), lastTab.c_str());
    g_signal_connect(stack, "notify::visible-child-name", G_CALLBACK(+[](GtkStack* st, GParamSpec*, gpointer) {
                         if (const char* name = gtk_stack_get_visible_child_name(st)) {
                             lastTab = name;
                         }
                     }),
                     nullptr);

    auto* tabs = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_box_append(GTK_BOX(tabs), switcher);
    gtk_box_append(GTK_BOX(tabs), stack);
    return tabs;
}

auto ColorWheel::buildHistory() -> GtkWidget* {
    history = gtk_drawing_area_new();
    gtk_widget_set_size_request(history, -1, HISTORY_SWATCH);
    gtk_widget_add_events(history, GDK_BUTTON_PRESS_MASK);
    gtk_widget_set_tooltip_text(history, _("Recently used colours"));
    gtk_drawing_area_set_draw_func(
            GTK_DRAWING_AREA(history),
            +[](GtkDrawingArea*, cairo_t* cr, int w, int h, gpointer d) {
                static_cast<ColorWheel*>(d)->drawHistory(cr, w, h);
            },
            this, nullptr);
    g_signal_connect(history, "button-press-event",
                     G_CALLBACK(+[](GtkWidget*, GdkEventButton* ev, gpointer d) -> gboolean {
                         if (ev->button == 1) {
                             static_cast<ColorWheel*>(d)->pickHistory(ev->x);
                         }
                         return true;
                     }),
                     this);
    return history;
}

/*
 * State
 */

auto ColorWheel::getWidget() const -> GtkWidget* { return box; }

auto ColorWheel::getColor() const -> Color {
    const RGB c = hsv(hue, saturation, value);
    return Color(toU8(c.r), toU8(c.g), toU8(c.b));
}

void ColorWheel::setColor(Color c) {
    setHsvFromColor(c);
    syncControls();
}

void ColorWheel::setOnChanged(std::function<void(Color)> cb) { onChanged = std::move(cb); }

void ColorWheel::setHsvFromColor(Color c) {
    double h{}, s{}, v{};
    gtk_rgb_to_hsv(c.red / 255.0, c.green / 255.0, c.blue / 255.0, &h, &s, &v);
    if (s > 0.0 && v > 0.0) {
        hue = h >= 1.0 ? 0.0 : h;  // Greys have no hue: keep the previous one
    }
    if (v > 0.0) {
        saturation = s;  // Black has no saturation either
    }
    value = v;
}

void ColorWheel::userChanged() {
    syncControls();
    if (onChanged) {
        onChanged(getColor());
    }
}

void ColorWheel::syncControls() {
    const bool wasUpdating = std::exchange(updatingControls, true);
    const Color c = getColor();
    gtk_entry_set_text(GTK_ENTRY(hexEntry), Util::rgb_to_hex_string(c).c_str());
    for (const Slider& s: sliders) {
        long v = std::lround(channelValue(s.channel) * channelMax(s.channel));
        if (s.channel == Channel::H) {
            v %= 360;
        }
        gtk_entry_set_text(GTK_ENTRY(s.entry), std::to_string(v).c_str());
        gtk_widget_queue_draw(s.bar);
    }
    gtk_widget_queue_draw(selector);
    gtk_widget_queue_draw(preview);
    updatingControls = wasUpdating;
}

/*
 * Ring + square
 */

auto ColorWheel::geometry() const -> Geometry {
    const double w = gtk_widget_get_allocated_width(selector);
    const double h = gtk_widget_get_allocated_height(selector);
    Geometry g{};
    g.cx = std::floor(w / 2.0);
    g.cy = std::floor(h / 2.0);
    g.outer = std::min(w, h) / 2.0 - 2.0;
    g.inner = g.outer - std::max(12.0, g.outer * 0.16);
    g.side = std::max(1, static_cast<int>(std::floor((g.inner - 5.0) * std::numbers::sqrt2)));
    g.x0 = g.cx - std::floor(g.side / 2.0);
    g.y0 = g.cy - std::floor(g.side / 2.0);
    return g;
}

void ColorWheel::selectorPress(double x, double y) {
    const Geometry g = geometry();
    const double dist = std::hypot(x - g.cx, y - g.cy);
    constexpr double TOLERANCE = 4.0;
    if (dist >= g.inner - TOLERANCE && dist <= g.outer + TOLERANCE) {
        drag = DragZone::RING;
    } else if (x >= g.x0 - TOLERANCE && x <= g.x0 + g.side + TOLERANCE && y >= g.y0 - TOLERANCE &&
               y <= g.y0 + g.side + TOLERANCE) {
        drag = DragZone::SQUARE;
    } else {
        drag = DragZone::NONE;
        return;
    }
    selectorDrag(x, y);
}

void ColorWheel::selectorDrag(double x, double y) {
    const Geometry g = geometry();
    switch (drag) {
        case DragZone::RING:
            hue = hueOf(x - g.cx, y - g.cy);
            // Choosing a hue for a grey would have no visible effect
            if (saturation < 0.02) {
                saturation = 1.0;
            }
            if (value < 0.02) {
                value = 1.0;
            }
            break;
        case DragZone::SQUARE:
            saturation = std::clamp((x - g.x0) / g.side, 0.0, 1.0);
            value = std::clamp(1.0 - (y - g.y0) / g.side, 0.0, 1.0);
            break;
        case DragZone::NONE:
            return;
    }
    userChanged();
}

void ColorWheel::ensureRingSurface(int size, const Geometry& g) {
    if (ring && ringSize == size) {
        return;
    }
    ring.reset(cairo_image_surface_create(CAIRO_FORMAT_ARGB32, size, size), xoj::util::adopt);
    ringSize = size;

    cairo_surface_flush(ring.get());
    unsigned char* data = cairo_image_surface_get_data(ring.get());
    const int stride = cairo_image_surface_get_stride(ring.get());
    const double c = size / 2.0;
    for (int py = 0; py < size; py++) {
        auto* row = reinterpret_cast<uint32_t*>(data + py * stride);
        for (int px = 0; px < size; px++) {
            const double dx = px + 0.5 - c;
            const double dy = py + 0.5 - c;
            const double d = std::hypot(dx, dy);
            // A bit wider than the ring, so that the antialiased clip looks smooth
            row[px] = (d >= g.inner - 2 && d <= g.outer + 2) ? pack(hsv(hueOf(dx, dy), 1.0, 1.0)) : 0U;
        }
    }
    cairo_surface_mark_dirty(ring.get());
}

void ColorWheel::ensureSquareSurface(int side) {
    if (square && squareSide == side && squareHue == hue) {
        return;
    }
    square.reset(cairo_image_surface_create(CAIRO_FORMAT_RGB24, side, side), xoj::util::adopt);
    squareSide = side;
    squareHue = hue;

    cairo_surface_flush(square.get());
    unsigned char* data = cairo_image_surface_get_data(square.get());
    const int stride = cairo_image_surface_get_stride(square.get());
    const double last = std::max(1, side - 1);
    for (int py = 0; py < side; py++) {
        auto* row = reinterpret_cast<uint32_t*>(data + py * stride);
        const double v = 1.0 - py / last;
        for (int px = 0; px < side; px++) {
            row[px] = pack(hsv(hue, px / last, v));
        }
    }
    cairo_surface_mark_dirty(square.get());
}

void ColorWheel::drawSelector(cairo_t* cr) {
    const Geometry g = geometry();
    if (g.inner <= 6) {
        return;
    }
    const int ringPx = static_cast<int>(std::ceil(2 * g.outer)) + 6;
    ensureRingSurface(ringPx, g);
    ensureSquareSurface(g.side);

    // Hue ring
    {
        xoj::util::CairoSaveGuard guard(cr);
        cairo_set_fill_rule(cr, CAIRO_FILL_RULE_EVEN_ODD);
        cairo_arc(cr, g.cx, g.cy, g.outer, 0, TWO_PI);
        cairo_new_sub_path(cr);
        cairo_arc(cr, g.cx, g.cy, g.inner, 0, TWO_PI);
        cairo_clip(cr);
        cairo_set_source_surface(cr, ring.get(), g.cx - ringPx / 2.0, g.cy - ringPx / 2.0);
        cairo_paint(cr);
    }

    // Saturation/value square
    cairo_set_source_surface(cr, square.get(), g.x0, g.y0);
    cairo_paint(cr);
    cairo_rectangle(cr, g.x0 - 0.5, g.y0 - 0.5, g.side + 1.0, g.side + 1.0);
    cairo_set_source_rgba(cr, 0, 0, 0, 0.3);
    cairo_set_line_width(cr, 1.0);
    cairo_stroke(cr);

    // Hue marker: a bar across the ring
    const double angle = hue * TWO_PI;
    const double ca = std::cos(angle);
    const double sa = -std::sin(angle);
    cairo_move_to(cr, g.cx + ca * (g.inner - 1), g.cy + sa * (g.inner - 1));
    cairo_line_to(cr, g.cx + ca * (g.outer + 1), g.cy + sa * (g.outer + 1));
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    cairo_set_source_rgb(cr, 0, 0, 0);
    cairo_set_line_width(cr, 5.0);
    cairo_stroke_preserve(cr);
    cairo_set_source_rgb(cr, 1, 1, 1);
    cairo_set_line_width(cr, 2.5);
    cairo_stroke(cr);

    // Saturation/value marker
    cairo_arc(cr, g.x0 + saturation * g.side, g.y0 + (1.0 - value) * g.side, 5.5, 0, TWO_PI);
    strokeContrast(cr);
}

/*
 * Channel sliders
 */

auto ColorWheel::channelMax(Channel ch) -> int {
    switch (ch) {
        case Channel::H:
            return 360;
        case Channel::S:
        case Channel::V:
            return 100;
        default:
            return 255;
    }
}

auto ColorWheel::channelValue(Channel ch) const -> double {
    const Color c = getColor();
    switch (ch) {
        case Channel::H:
            return hue;
        case Channel::S:
            return saturation;
        case Channel::V:
            return value;
        case Channel::R:
            return c.red / 255.0;
        case Channel::G:
            return c.green / 255.0;
        case Channel::B:
            return c.blue / 255.0;
    }
    return 0.0;
}

void ColorWheel::setChannelValue(Channel ch, double t) {
    t = std::clamp(t, 0.0, 1.0);
    Color c = getColor();
    switch (ch) {
        case Channel::H:
            hue = t >= 1.0 ? 0.0 : t;
            return;
        case Channel::S:
            saturation = t;
            return;
        case Channel::V:
            value = t;
            return;
        case Channel::R:
            c.red = toU8(t);
            break;
        case Channel::G:
            c.green = toU8(t);
            break;
        case Channel::B:
            c.blue = toU8(t);
            break;
    }
    setHsvFromColor(c);
}

void ColorWheel::stepChannel(Channel ch, int steps) {
    if (steps == 0) {
        return;
    }
    const int max = channelMax(ch);
    long v = std::lround(channelValue(ch) * max) + steps;
    if (ch == Channel::H) {
        v = ((v % 360) + 360) % 360;  // The hue wraps around
    }
    setChannelValue(ch, static_cast<double>(std::clamp(v, 0L, static_cast<long>(max))) / max);
    userChanged();
}

void ColorWheel::applyEntry(const Slider& s) {
    if (updatingControls) {
        return;
    }
    const std::string text = gtk_entry_get_text(GTK_ENTRY(s.entry));
    char* end = nullptr;
    const long parsed = std::strtol(text.c_str(), &end, 10);
    const int max = channelMax(s.channel);
    if (end == text.c_str()) {
        syncControls();  // Not a number: restore
        return;
    }
    long current = std::lround(channelValue(s.channel) * max);
    if (s.channel == Channel::H) {
        current %= 360;
    }
    const long v = std::clamp(parsed, 0L, static_cast<long>(max));
    if (v == current) {
        syncControls();  // Normalises the text
        return;
    }
    setChannelValue(s.channel, static_cast<double>(v) / max);
    userChanged();
}

void ColorWheel::drawSlider(const Slider& s, cairo_t* cr, int w, int h) const {
    const double x0 = 1.0, y0 = 3.0;
    const double bw = w - 2.0, bh = h - 6.0;
    const Color c = getColor();
    const double r = c.red / 255.0, g = c.green / 255.0, b = c.blue / 255.0;

    cairo_pattern_t* grad = cairo_pattern_create_linear(x0, 0, x0 + bw, 0);
    auto stop = [grad](double t, const RGB& col) { cairo_pattern_add_color_stop_rgb(grad, t, col.r, col.g, col.b); };
    switch (s.channel) {
        case Channel::H:
            for (int k = 0; k <= 6; k++) {
                stop(k / 6.0, hsv(k == 6 ? 0.0 : k / 6.0, saturation, value));
            }
            break;
        case Channel::S:
            stop(0, hsv(hue, 0, value));
            stop(1, hsv(hue, 1, value));
            break;
        case Channel::V:
            stop(0, hsv(hue, saturation, 0));
            stop(1, hsv(hue, saturation, 1));
            break;
        case Channel::R:
            stop(0, {0, g, b});
            stop(1, {1, g, b});
            break;
        case Channel::G:
            stop(0, {r, 0, b});
            stop(1, {r, 1, b});
            break;
        case Channel::B:
            stop(0, {r, g, 0});
            stop(1, {r, g, 1});
            break;
    }
    cairo_rectangle(cr, x0, y0, bw, bh);
    cairo_set_source(cr, grad);
    cairo_fill_preserve(cr);
    cairo_pattern_destroy(grad);
    cairo_set_source_rgba(cr, 0, 0, 0, 0.35);
    cairo_set_line_width(cr, 1.0);
    cairo_stroke(cr);

    // Marker
    const double mx = std::round(x0 + channelValue(s.channel) * bw) + 0.5;
    cairo_rectangle(cr, mx - 2.0, 0.5, 4.0, h - 1.0);
    strokeContrast(cr);
}

/*
 * Recent colours
 */

void ColorWheel::drawHistory(cairo_t* cr, int, int h) const {
    double x = 0.5;
    for (Color c: recentColors) {
        cairo_rectangle(cr, x, 0.5, HISTORY_SWATCH - 1.0, h - 1.0);
        setSource(cr, c);
        cairo_fill_preserve(cr);
        cairo_set_source_rgba(cr, 0, 0, 0, 0.35);
        cairo_set_line_width(cr, 1.0);
        cairo_stroke(cr);
        x += HISTORY_SWATCH + 2;
    }
}

void ColorWheel::pickHistory(double x) {
    const auto i = static_cast<size_t>(x / (HISTORY_SWATCH + 2));
    if (x < 0 || i >= recentColors.size()) {
        return;
    }
    setHsvFromColor(recentColors[i]);
    userChanged();
}

/*
 * Toolbar icon
 */

auto ColorWheel::newIcon(Color center, int size) -> GtkWidget* {
    xoj::util::CairoSurfaceSPtr surface(cairo_image_surface_create(CAIRO_FORMAT_ARGB32, size, size),
                                        xoj::util::adopt);
    xoj::util::CairoSPtr cr(cairo_create(surface.get()), xoj::util::adopt);

    const double c = size / 2.0;
    const double outer = c - 0.5;
    const double inner = outer * 0.55;

    // Hue ring, drawn as thin wedges
    constexpr int SEGMENTS = 48;
    for (int i = 0; i < SEGMENTS; i++) {
        const double a0 = TWO_PI * i / SEGMENTS;
        const double a1 = TWO_PI * (i + 1) / SEGMENTS + 0.02;  // Slight overlap avoids hairline gaps
        const RGB col = hsv((i + 0.5) / SEGMENTS, 1.0, 1.0);
        cairo_new_path(cr.get());
        cairo_arc_negative(cr.get(), c, c, outer, -a0, -a1);
        cairo_arc(cr.get(), c, c, inner, -a1, -a0);
        cairo_close_path(cr.get());
        cairo_set_source_rgb(cr.get(), col.r, col.g, col.b);
        cairo_fill(cr.get());
    }

    // Current colour in the middle
    cairo_arc(cr.get(), c, c, inner - 1.0, 0, TWO_PI);
    setSource(cr.get(), center);
    cairo_fill_preserve(cr.get());
    cairo_set_source_rgba(cr.get(), 0, 0, 0, 0.5);
    cairo_set_line_width(cr.get(), 1.0);
    cairo_stroke(cr.get());

    cairo_surface_flush(surface.get());
    GtkWidget* img = gtk_image_new_from_surface(surface.get());
    gtk_widget_show(img);  // It may replace the child of an already visible button
    return img;
}
