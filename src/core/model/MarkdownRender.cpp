#include "MarkdownRender.h"

#include <algorithm>  // for max, min, upper_bound
#include <cctype>     // for toupper
#include <cstring>    // for strlen
#include <mutex>      // for mutex, lock_guard
#include <utility>    // for move

#include <pango/pangocairo.h>

#include "util/raii/GObjectSPtr.h"

#include "CodeHighlighter.h"
#include "MathRenderer.h"
#include "MediaRenderer.h"

namespace xoj::markdown {

// ----------------------------------------------------------------------------------------------------------------
// Settings

const std::vector<ShortcutAction>& shortcutActions() {
    static const std::vector<ShortcutAction> actions = {
            {"bold", "Bold", "<Primary>b"},
            {"italic", "Italic", "<Primary>i"},
            {"strike", "Strikethrough", "<Primary><Shift>x"},
            {"highlight", "Highlight", "<Primary><Shift>h"},
            {"code", "Inline code", "<Primary>e"},
            {"codeblock", "Code block", "<Primary><Shift>c"},
            {"codelanguage", "Change code block language", "<Primary><Shift>k"},
            {"link", "Link", "<Primary>k"},
            {"heading", "Cycle heading level", "<Primary>h"},
            {"task", "Toggle task checkbox", "<Primary>l"},
            {"bullet", "Bullet list", "<Primary><Shift>l"},
            {"quote", "Quote", "<Primary><Shift>q"},
    };
    return actions;
}

std::map<std::string, std::string> defaultShortcuts() {
    std::map<std::string, std::string> res;
    for (const auto& a: shortcutActions()) {
        res[a.id] = a.defaultAccelerator;
    }
    return res;
}

namespace {
std::mutex& styleMutex() {
    static std::mutex m;
    return m;
}
std::shared_ptr<const Style>& styleStorage() {
    static std::shared_ptr<const Style> s = std::make_shared<const Style>();
    return s;
}
}  // namespace

std::shared_ptr<const Style> getStyle() {
    std::lock_guard lock(styleMutex());
    return styleStorage();
}

void setStyle(std::shared_ptr<const Style> style) {
    std::lock_guard lock(styleMutex());
    styleStorage() = style ? std::move(style) : std::make_shared<const Style>();
}

// ----------------------------------------------------------------------------------------------------------------
// Geometry helpers

size_t lineAt(const Parsed& parsed, size_t offset) {
    auto it = std::upper_bound(parsed.lines.begin(), parsed.lines.end(), offset,
                               [](size_t o, const LineInfo& l) { return o < l.range.start; });
    return it == parsed.lines.begin() ? 0 : static_cast<size_t>(it - parsed.lines.begin()) - 1;
}

std::vector<LineRect> rangeRects(PangoLayout* layout, size_t start, size_t end) {
    std::vector<LineRect> out;
    PangoLayoutIter* iter = pango_layout_get_iter(layout);
    do {
        PangoLayoutLine* line = pango_layout_iter_get_line_readonly(iter);
        auto lineStart = static_cast<size_t>(line->start_index);
        auto lineEnd = lineStart + static_cast<size_t>(line->length);
        size_t s = std::max(start, lineStart);
        size_t e = std::min(end, lineEnd);
        if (s >= e) {
            continue;
        }
        PangoRectangle lineRect;
        pango_layout_iter_get_line_extents(iter, nullptr, &lineRect);
        const double baseline = static_cast<double>(pango_layout_iter_get_baseline(iter)) / PANGO_SCALE;
        int* ranges = nullptr;
        int nRanges = 0;
        pango_layout_line_get_x_ranges(line, static_cast<int>(s), static_cast<int>(e), &ranges, &nRanges);
        const size_t firstOfLine = out.size();
        for (int i = 0; i < nRanges; i++) {
            const double x1 = static_cast<double>(ranges[2 * i]) / PANGO_SCALE;
            const double x2 = static_cast<double>(ranges[2 * i + 1]) / PANGO_SCALE;
            // Pango gives one range per run (e.g. per font): merge the ones that touch
            if (out.size() > firstOfLine && x1 <= out.back().x2 + 0.01) {
                out.back().x2 = std::max(out.back().x2, x2);
                continue;
            }
            out.push_back({x1, x2, static_cast<double>(lineRect.y) / PANGO_SCALE, baseline,
                           static_cast<double>(lineRect.y + lineRect.height) / PANGO_SCALE});
        }
        g_free(ranges);  // Allocated by Pango
    } while (pango_layout_iter_next_line(iter));
    pango_layout_iter_free(iter);
    return out;
}

namespace {

struct LineGeometry {
    double top = 0;
    double bottom = 0;
    double baseline = 0;  ///< Of the first visual line
    bool set = false;
};

/// Vertical extent of each line of the text (a line of the text may be wrapped on several visual lines)
std::vector<LineGeometry> lineGeometry(PangoLayout* layout, const Parsed& parsed) {
    std::vector<LineGeometry> g(parsed.lines.size());
    if (g.empty()) {
        return g;
    }
    PangoLayoutIter* iter = pango_layout_get_iter(layout);
    do {
        PangoLayoutLine* line = pango_layout_iter_get_line_readonly(iter);
        size_t idx = lineAt(parsed, static_cast<size_t>(line->start_index));
        PangoRectangle r;
        pango_layout_iter_get_line_extents(iter, nullptr, &r);
        double top = static_cast<double>(r.y) / PANGO_SCALE;
        double bottom = static_cast<double>(r.y + r.height) / PANGO_SCALE;
        auto& lg = g[idx];
        if (!lg.set) {
            lg = {top, bottom, static_cast<double>(pango_layout_iter_get_baseline(iter)) / PANGO_SCALE, true};
        } else {
            lg.top = std::min(lg.top, top);
            lg.bottom = std::max(lg.bottom, bottom);
        }
    } while (pango_layout_iter_next_line(iter));
    pango_layout_iter_free(iter);
    return g;
}

/// Width available for full-width decorations (wrap width, or the widest line)
double contentWidth(PangoLayout* layout) {
    int w = pango_layout_get_width(layout);
    PangoRectangle logical;
    pango_layout_get_extents(layout, nullptr, &logical);
    double extents = static_cast<double>(logical.x + logical.width) / PANGO_SCALE;
    return w > 0 ? std::max(static_cast<double>(w) / PANGO_SCALE, extents) : extents;
}

struct Rgb {
    double r, g, b;
};

Rgb toRgb(Color c) { return {c.red / 255.0, c.green / 255.0, c.blue / 255.0}; }

/// Obsidian's callout colours
Rgb calloutColor(const std::string& type) {
    if (type == "abstract" || type == "summary" || type == "tldr" || type == "tip" || type == "hint" ||
        type == "important") {
        return {0.0, 0.749, 0.737};
    }
    if (type == "success" || type == "check" || type == "done") {
        return {0.031, 0.725, 0.306};
    }
    if (type == "question" || type == "help" || type == "faq" || type == "warning" || type == "caution" ||
        type == "attention") {
        return {0.925, 0.459, 0.0};
    }
    if (type == "failure" || type == "fail" || type == "missing" || type == "danger" || type == "error" ||
        type == "bug") {
        return {0.914, 0.192, 0.278};
    }
    if (type == "example") {
        return {0.471, 0.322, 0.933};
    }
    if (type == "quote" || type == "cite") {
        return {0.62, 0.62, 0.62};
    }
    return {0.031, 0.427, 0.867};  // note, info, todo and unknown types
}

std::string calloutTitle(const std::string& type) {
    std::string t = type.empty() ? "Note" : type;
    t[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(t[0])));
    return t;
}

/// Desaturate while keeping the perceived lightness
Rgb desaturate(Rgb c, double amount) {
    double l = 0.299 * c.r + 0.587 * c.g + 0.114 * c.b;
    return {c.r + (l - c.r) * amount, c.g + (l - c.g) * amount, c.b + (l - c.b) * amount};
}

guint16 u16(double v) { return static_cast<guint16>(std::clamp(v, 0.0, 1.0) * 65535.0); }

void roundedRect(cairo_t* cr, double x, double y, double w, double h, double radius) {
    radius = std::min({radius, w / 2, h / 2});
    if (radius <= 0) {
        cairo_rectangle(cr, x, y, w, h);
        return;
    }
    cairo_new_sub_path(cr);
    cairo_arc(cr, x + w - radius, y + radius, radius, -G_PI / 2, 0);
    cairo_arc(cr, x + w - radius, y + h - radius, radius, 0, G_PI / 2);
    cairo_arc(cr, x + radius, y + h - radius, radius, G_PI / 2, G_PI);
    cairo_arc(cr, x + radius, y + radius, radius, G_PI, 3 * G_PI / 2);
    cairo_close_path(cr);
}

// ----------------------------------------------------------------------------------------------------------------
// Shapes

struct ShapeData {
    enum class Kind { SPACER, BULLET, BOX, BOX_CHECKED, CALLOUT, MATH, MEDIA } kind;
    Rgb color{0, 0, 0};
    double em = 12;
    std::string calloutType;
    std::string title;  ///< CALLOUT: drawn after the icon if not empty
    std::string font;   ///< CALLOUT: font family of the title
    std::shared_ptr<const math::Formula> formula;  ///< MATH
    double scale = 1;                              ///< MATH: of the formula
    double offsetX = 0;                            ///< MATH: of the formula in the shape (for centring)
    std::shared_ptr<const media::Media> media;     ///< MEDIA: the poster
    double mediaWidth = 0;                         ///< MEDIA: size of the poster (points)
    double mediaHeight = 0;
};

gpointer copyShapeData(gconstpointer data) { return new ShapeData(*static_cast<const ShapeData*>(data)); }
void destroyShapeData(gpointer data) { delete static_cast<ShapeData*>(data); }

constexpr double CALLOUT_ICON_WIDTH = 1.4;  ///< In em

void drawCalloutIcon(cairo_t* cr, double x, double baseline, const ShapeData& d) {
    const double em = d.em;
    const double cx = x + 0.55 * em;
    const double cy = baseline - 0.35 * em;
    const double r = 0.42 * em;
    cairo_set_source_rgb(cr, d.color.r, d.color.g, d.color.b);
    cairo_set_line_width(cr, 0.09 * em);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
    const std::string& t = d.calloutType;
    if (t == "warning" || t == "caution" || t == "attention") {
        cairo_move_to(cr, cx, cy - r);
        cairo_line_to(cr, cx + r, cy + 0.8 * r);
        cairo_line_to(cr, cx - r, cy + 0.8 * r);
        cairo_close_path(cr);
        cairo_stroke(cr);
        cairo_move_to(cr, cx, cy - 0.35 * r);
        cairo_line_to(cr, cx, cy + 0.2 * r);
        cairo_stroke(cr);
        cairo_new_path(cr);
        cairo_arc(cr, cx, cy + 0.5 * r, 0.06 * em, 0, 2 * G_PI);
        cairo_fill(cr);
        return;
    }
    cairo_new_path(cr);
    cairo_arc(cr, cx, cy, r, 0, 2 * G_PI);
    cairo_stroke(cr);
    if (t == "success" || t == "check" || t == "done" || t == "tip" || t == "hint" || t == "important") {
        cairo_move_to(cr, cx - 0.45 * r, cy);
        cairo_line_to(cr, cx - 0.1 * r, cy + 0.35 * r);
        cairo_line_to(cr, cx + 0.5 * r, cy - 0.35 * r);
        cairo_stroke(cr);
    } else if (t == "failure" || t == "fail" || t == "missing" || t == "danger" || t == "error" || t == "bug") {
        cairo_move_to(cr, cx - 0.35 * r, cy - 0.35 * r);
        cairo_line_to(cr, cx + 0.35 * r, cy + 0.35 * r);
        cairo_move_to(cr, cx + 0.35 * r, cy - 0.35 * r);
        cairo_line_to(cr, cx - 0.35 * r, cy + 0.35 * r);
        cairo_stroke(cr);
    } else if (t == "question" || t == "help" || t == "faq") {
        cairo_new_path(cr);
        cairo_arc(cr, cx, cy - 0.2 * r, 0.3 * r, G_PI, 2.3 * G_PI);
        cairo_line_to(cr, cx, cy + 0.25 * r);
        cairo_stroke(cr);
        cairo_new_path(cr);
        cairo_arc(cr, cx, cy + 0.55 * r, 0.06 * em, 0, 2 * G_PI);
        cairo_fill(cr);
    } else {  // "i"
        cairo_move_to(cr, cx, cy - 0.05 * r);
        cairo_line_to(cr, cx, cy + 0.5 * r);
        cairo_stroke(cr);
        cairo_new_path(cr);
        cairo_arc(cr, cx, cy - 0.45 * r, 0.06 * em, 0, 2 * G_PI);
        cairo_fill(cr);
    }
}

void shapeRenderer(cairo_t* cr, PangoAttrShape* attr, gboolean doPath, gpointer) {
    if (doPath || !attr->data) {
        return;
    }
    const auto& d = *static_cast<const ShapeData*>(attr->data);
    double x = 0;
    double baseline = 0;
    cairo_get_current_point(cr, &x, &baseline);
    const double em = d.em;
    cairo_save(cr);
    cairo_new_path(cr);  // Do not connect the drawings to the current point
    switch (d.kind) {
        case ShapeData::Kind::SPACER:
            break;
        case ShapeData::Kind::BULLET:
            cairo_arc(cr, x + 0.3 * em, baseline - 0.3 * em, 0.12 * em, 0, 2 * G_PI);
            cairo_fill(cr);  // With the text colour (the current source)
            break;
        case ShapeData::Kind::BOX:
        case ShapeData::Kind::BOX_CHECKED: {
            const double size = 0.8 * em;
            const double bx = x + 0.08 * em;
            const double by = baseline - 0.72 * em;
            roundedRect(cr, bx, by, size, size, 0.18 * em);
            if (d.kind == ShapeData::Kind::BOX_CHECKED) {
                cairo_set_source_rgb(cr, d.color.r, d.color.g, d.color.b);
                cairo_fill(cr);
                cairo_set_source_rgb(cr, 1, 1, 1);
                cairo_set_line_width(cr, 0.1 * em);
                cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
                cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
                cairo_move_to(cr, bx + 0.22 * size, by + 0.52 * size);
                cairo_line_to(cr, bx + 0.42 * size, by + 0.72 * size);
                cairo_line_to(cr, bx + 0.78 * size, by + 0.3 * size);
                cairo_stroke(cr);
            } else {
                cairo_set_line_width(cr, 0.07 * em);
                cairo_pattern_t* src = cairo_get_source(cr);
                double r = 0;
                double g = 0;
                double b = 0;
                double a = 1;
                cairo_pattern_get_rgba(src, &r, &g, &b, &a);
                cairo_set_source_rgba(cr, r, g, b, 0.55 * a);
                cairo_stroke(cr);
            }
            break;
        }
        case ShapeData::Kind::MATH:
            if (d.formula) {
                d.formula->draw(cr, x + d.offsetX, baseline, d.scale);  // With the text colour (the current source)
            }
            break;
        case ShapeData::Kind::MEDIA:
            if (d.media && d.media->poster && d.media->width > 0 && d.media->height > 0) {
                const double top = baseline - d.mediaHeight;
                roundedRect(cr, x, top, d.mediaWidth, d.mediaHeight, 0.25 * em);
                cairo_clip(cr);
                cairo_translate(cr, x, top);
                cairo_scale(cr, d.mediaWidth / d.media->width, d.mediaHeight / d.media->height);
                cairo_set_source_surface(cr, d.media->poster.get(), 0, 0);
                cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_GOOD);
                cairo_paint(cr);
            }
            break;
        case ShapeData::Kind::CALLOUT:
            drawCalloutIcon(cr, x, baseline, d);
            if (!d.title.empty()) {
                xoj::util::GObjectSPtr<PangoLayout> lp(pango_cairo_create_layout(cr), xoj::util::adopt);
                PangoLayout* l = lp.get();
                PangoFontDescription* desc = pango_font_description_from_string(d.font.c_str());
                pango_font_description_set_absolute_size(desc, em * PANGO_SCALE);
                pango_font_description_set_weight(desc, PANGO_WEIGHT_BOLD);
                pango_layout_set_font_description(l, desc);
                pango_font_description_free(desc);
                pango_layout_set_text(l, d.title.c_str(), -1);
                cairo_move_to(cr, x + CALLOUT_ICON_WIDTH * em,
                              baseline - static_cast<double>(pango_layout_get_baseline(l)) / PANGO_SCALE);
                cairo_set_source_rgb(cr, d.color.r, d.color.g, d.color.b);
                pango_cairo_show_layout(cr, l);
            }
            break;
    }
    cairo_restore(cr);
}

/// Width of a text in the layout's font (bold)
double boldTextWidth(PangoLayout* layout, const std::string& text) {
    xoj::util::GObjectSPtr<PangoLayout> lp(pango_layout_new(pango_layout_get_context(layout)), xoj::util::adopt);
    PangoLayout* l = lp.get();
    PangoFontDescription* desc = pango_font_description_copy(pango_layout_get_font_description(layout));
    if (desc) {
        pango_font_description_set_weight(desc, PANGO_WEIGHT_BOLD);
        pango_layout_set_font_description(l, desc);
        pango_font_description_free(desc);
    }
    pango_layout_set_text(l, text.c_str(), -1);
    int w = 0;
    int h = 0;
    pango_layout_get_size(l, &w, &h);
    return static_cast<double>(w) / PANGO_SCALE;
}

class AttrBuilder {
public:
    AttrBuilder(PangoAttrList* list, double em): list(list), em(em) {}

    void insert(PangoAttribute* a, size_t start, size_t end) {
        a->start_index = static_cast<guint>(start);
        a->end_index = static_cast<guint>(end);
        pango_attr_list_insert(list, a);
    }
    void insert(PangoAttribute* a, Range r) { insert(a, r.start, r.end); }

    void dim(size_t start, size_t end) {
        if (end > start) {
            insert(pango_attr_foreground_alpha_new(0x5A00), start, end);
        }
    }
    void dim(Range r) { dim(r.start, r.end); }

    void hide(size_t start, size_t end) {
        if (end > start) {
            PangoRectangle zero = {0, 0, 0, 0};
            insert(pango_attr_shape_new(&zero, &zero), start, end);
        }
    }
    void hide(Range r) { hide(r.start, r.end); }

    /// Hides the range but keeps a line of the given ascent/descent, so that a fully hidden line does not collapse
    void hideKeepHeight(Range r, double ascent, double descent) {
        if (!r.empty()) {
            PangoRectangle ink = {0, 0, 0, 0};
            PangoRectangle logical = {0, -static_cast<int>(ascent * PANGO_SCALE), 0,
                                      static_cast<int>((ascent + descent) * PANGO_SCALE)};
            insert(pango_attr_shape_new(&ink, &logical), r);
        }
    }

    /// Replaces the character at `start` (of length `len` bytes) with a shape of the given width (in em)
    void shape(size_t start, size_t len, double widthEm, ShapeData data) {
        PangoRectangle r = {0, static_cast<int>(-0.8 * em * PANGO_SCALE), static_cast<int>(widthEm * em * PANGO_SCALE),
                            static_cast<int>(em * PANGO_SCALE)};
        data.em = em;
        insert(pango_attr_shape_new_with_data(&r, &r, new ShapeData(std::move(data)), copyShapeData,
                                              destroyShapeData),
               start, start + len);
    }

    /// Replaces the character at `start` (of length `len` bytes) with a shape of the given metrics (in points)
    void shapeBox(size_t start, size_t len, double width, double ascent, double descent, ShapeData data) {
        PangoRectangle r = {0, -static_cast<int>(ascent * PANGO_SCALE), static_cast<int>(width * PANGO_SCALE),
                            static_cast<int>((ascent + descent) * PANGO_SCALE)};
        data.em = em;
        insert(pango_attr_shape_new_with_data(&r, &r, new ShapeData(std::move(data)), copyShapeData,
                                              destroyShapeData),
               start, start + len);
    }

    void color(Range r, Rgb c) {
        if (!r.empty()) {
            insert(pango_attr_foreground_new(u16(c.r), u16(c.g), u16(c.b)), r);
        }
    }

private:
    PangoAttrList* list;
    double em;
};

/// Quote markers ("> > "): the '>' become spacers (the bars are decorations), the spaces are hidden
void hideQuoteMarkers(AttrBuilder& a, const std::string_view text, Range marker, double spacerEm = 0.75) {
    for (size_t k = marker.start; k < marker.end; k++) {
        if (text[k] == '>') {
            a.shape(k, 1, spacerEm, ShapeData{ShapeData::Kind::SPACER, {}, 0, {}, {}, {}});
        } else {
            a.hide(k, k + 1);
        }
    }
}

constexpr double HEADING_SCALE[] = {1.802, 1.602, 1.424, 1.266, 1.125, 1.0};

}  // namespace

void installShapeRenderer(PangoContext* context) {
    pango_cairo_context_set_shape_renderer(context, shapeRenderer, nullptr, nullptr);
}

// ----------------------------------------------------------------------------------------------------------------
// Attributes

namespace {

/// Formulas on the lines that are not revealed: compiled ones become shapes, the others stay as (dimmed) source
void renderMath(AttrBuilder& a, PangoLayout* layout, const Rendered& r, std::string_view raw) {
    const Style& st = *r.style;
    const auto& lines = r.parsed.lines;
    for (const auto& m: r.parsed.math) {
        const size_t lineIdx = lineAt(r.parsed, m.start);
        if (r.revealed[lineIdx]) {
            continue;  // The source is shown (the delimiters are dimmed like any markup)
        }
        if (!st.mathEnabled) {
            a.dim(m.start, m.body.start);
            a.dim(m.body.end, m.end);
            continue;
        }
        const auto res = math::lookup(std::string(raw.substr(m.body.start, m.body.end - m.body.start)), m.display,
                                      st.mathPreamble);
        if (res.state == math::Result::State::PENDING) {
            a.dim(m.start, m.end);
            continue;
        }
        if (res.state == math::Result::State::ERROR || !res.formula) {
            a.dim(m.start, m.body.start);
            a.dim(m.body.end, m.end);
            a.insert(pango_attr_underline_new(PANGO_UNDERLINE_ERROR), m.body);
            a.insert(pango_attr_underline_color_new(0xE000, 0x2000, 0x2000), m.body);
            continue;
        }

        const auto& li = lines[lineIdx];
        const double lineScale =
                li.kind == LineKind::HEADING ? HEADING_SCALE[std::clamp(li.headingLevel, 1, 6) - 1] : 1.0;
        const auto& f = *res.formula;
        const double scale = r.em / math::BASE_SIZE * st.mathScale / 100.0 * lineScale;
        const double width = f.width * scale;
        ShapeData d{ShapeData::Kind::MATH, {}, 0, {}, {}, {}};
        d.formula = res.formula;
        d.scale = scale;
        double shapeWidth = width;
        if (m.block >= 0) {
            // A display block: centred in the box if it has a width
            if (const int w = pango_layout_get_width(layout); w > 0) {
                shapeWidth = std::max(width, static_cast<double>(w - 1) / PANGO_SCALE);
                d.offsetX = (shapeWidth - width) / 2;
            }
            const auto& blk = r.parsed.blocks[static_cast<size_t>(m.block)];
            // Everything else of the block is hidden, line by line
            for (size_t i = blk.firstLine; i <= blk.lastLine; i++) {
                const Range lr = lines[i].range;
                a.hide(lr.start, std::min(lr.end, m.start));
                a.hide(std::max(lr.start, m.start + 1), lr.end);
#if PANGO_VERSION_CHECK(1, 50, 0)
                if (i != lineIdx) {  // The lines without the formula collapse
                    a.insert(pango_attr_line_height_new_absolute(1), lr.start, std::min(lr.end + 1, raw.size()));
                }
#endif
            }
        } else {
            a.hide(m.start + 1, m.end);
        }
        a.shapeBox(m.start, 1, shapeWidth, f.ascent * scale, f.descent * scale, std::move(d));
    }
}

/// Width available for a video poster (the box width, or a default width for texts that do not wrap)
double mediaAvailableWidth(PangoLayout* layout, double em) {
    const int w = pango_layout_get_width(layout);
    return w > 0 ? static_cast<double>(w - 1) / PANGO_SCALE : 28 * em;
}

std::string utf8(const fs::path& p) {
    const auto s = p.u8string();
    return std::string(s.begin(), s.end());
}

/// The source of a closed ```manim block (between its fences), or nullopt
std::optional<std::string> manimSource(const Parsed& parsed, const Block& b, std::string_view raw) {
    if (b.type != Block::Type::CODE || !media::isManimLanguage(b.info) || !b.closed || b.lastLine < b.firstLine + 2) {
        return std::nullopt;
    }
    const size_t start = parsed.lines[b.firstLine + 1].range.start;
    const size_t end = parsed.lines[b.lastLine - 1].range.end;
    return std::string(raw.substr(start, end - start));
}

/// Video embeds and rendered ```manim blocks on the lines that are not revealed become posters
void renderMedia(AttrBuilder& a, PangoLayout* layout, Rendered& r, std::string_view raw,
                 const std::vector<std::shared_ptr<const media::Media>>& blockMedia) {
    const Style& st = *r.style;
    const auto& lines = r.parsed.lines;
    const double avail = mediaAvailableWidth(layout, r.em);

    for (const auto& e: r.parsed.embeds) {
        if (r.revealed[lineAt(r.parsed, e.start)]) {
            continue;  // The source is shown (dimmed with the other markup)
        }
        if (!st.mediaEnabled) {
            a.dim(e.start, e.end);
            continue;
        }
        const auto res = media::lookupVideo(e.path);
        if (res.state != media::Result::State::READY || !res.media) {
            a.dim(e.start, e.end);
            if (res.state == media::Result::State::ERROR) {
                a.insert(pango_attr_underline_new(PANGO_UNDERLINE_ERROR), e.start, e.end);
                a.insert(pango_attr_underline_color_new(0xE000, 0x2000, 0x2000), e.start, e.end);
            }
            continue;
        }
        const auto& m = *res.media;
        const double width = e.width > 0 ? e.width : std::min(static_cast<double>(m.width), avail);
        const double height = width * m.height / m.width;
        ShapeData d{ShapeData::Kind::MEDIA, {}, 0, {}, {}, {}};
        d.media = res.media;
        d.mediaWidth = width;
        d.mediaHeight = height;
        a.hide(e.start + 1, e.end);
        a.shapeBox(e.start, 1, width, height, 0, std::move(d));
        r.mediaShapes.push_back({e.start, utf8(m.video), height});
    }

    for (size_t bi = 0; bi < r.parsed.blocks.size(); bi++) {
        if (r.blockMedia[bi] != Rendered::MediaState::SHOWN) {
            continue;
        }
        const auto& blk = r.parsed.blocks[bi];
        const auto& m = *blockMedia[bi];
        const int w = pango_layout_get_width(layout);
        const double width = w > 0 ? avail : std::min(static_cast<double>(m.width), avail);
        const double height = width * m.height / m.width;
        const size_t at = lines[blk.firstLine].range.start;
        for (size_t i = blk.firstLine; i <= blk.lastLine; i++) {
            const Range lr = lines[i].range;
            if (i == blk.firstLine) {
                a.hide(lr.start + 1, lr.end);
            } else {
                a.hide(lr.start, lr.end);
#if PANGO_VERSION_CHECK(1, 50, 0)
                a.insert(pango_attr_line_height_new_absolute(1), lr.start, std::min(lr.end + 1, raw.size()));
#endif
            }
        }
        ShapeData d{ShapeData::Kind::MEDIA, {}, 0, {}, {}, {}};
        d.media = blockMedia[bi];
        d.mediaWidth = width;
        d.mediaHeight = height;
        a.shapeBox(at, 1, width, height, 0, std::move(d));
        r.mediaShapes.push_back({at, utf8(m.video), height});
    }
}

}  // namespace

Rendered render(PangoLayout* layout, Color textColor, const std::vector<bool>* revealed) {
    Rendered r;
    r.style = getStyle();
    r.textColor = textColor;
    if (!r.style->enabled) {
        return r;
    }
    const Style& st = *r.style;
    const char* text = pango_layout_get_text(layout);
    const std::string_view raw(text, strlen(text));
    r.parsed = parse(raw);
    const auto& lines = r.parsed.lines;

    // Revealed lines (a whole code block or callout is revealed when one of its lines is)
    r.revealed.assign(lines.size(), st.sourceMode);
    if (revealed) {
        for (size_t i = 0; i < lines.size() && i < revealed->size(); i++) {
            r.revealed[i] = r.revealed[i] || (*revealed)[i];
        }
    }
    for (const auto& b: r.parsed.blocks) {
        bool any = false;
        for (size_t i = b.firstLine; i <= b.lastLine; i++) {
            any = any || r.revealed[i];
        }
        if (any) {
            for (size_t i = b.firstLine; i <= b.lastLine; i++) {
                r.revealed[i] = true;
            }
        }
    }

    // ```manim blocks that are not revealed are shown as the poster of their rendered scene
    const size_t blockCount = r.parsed.blocks.size();
    r.blockMedia.assign(blockCount, Rendered::MediaState::NONE);
    r.blockMediaError.assign(blockCount, {});
    std::vector<std::shared_ptr<const media::Media>> blockMedia(blockCount);
    bool hasMedia = st.mediaEnabled && !r.parsed.embeds.empty();
    for (size_t bi = 0; bi < blockCount && st.mediaEnabled; bi++) {
        const auto& b = r.parsed.blocks[bi];
        auto source = manimSource(r.parsed, b, raw);
        if (!source || r.revealed[b.firstLine]) {
            continue;
        }
        const auto res = media::lookupManim(*source, st);
        if (res.state == media::Result::State::READY && res.media && res.media->width > 0) {
            r.blockMedia[bi] = Rendered::MediaState::SHOWN;
            blockMedia[bi] = res.media;
            hasMedia = true;
        } else if (res.state == media::Result::State::ERROR) {
            r.blockMedia[bi] = Rendered::MediaState::ERROR;
            r.blockMediaError[bi] = res.error;
        } else {
            r.blockMedia[bi] = Rendered::MediaState::PENDING;
        }
    }
    auto shownAsMedia = [&r](int block) {
        return block >= 0 && r.blockMedia[static_cast<size_t>(block)] == Rendered::MediaState::SHOWN;
    };

#if PANGO_VERSION_CHECK(1, 48, 5)
    // With a line spacing factor (see Text::createPangoLayout), the line heights only depend on the fonts: the lines
    // would not make room for the formulas and posters. Such texts stack the logical extents of their lines instead.
    pango_layout_set_line_spacing(layout, (st.mathEnabled && !r.parsed.math.empty()) || hasMedia ? 0.0f : 1.0f);
#endif

    if (const PangoFontDescription* desc = pango_layout_get_font_description(layout)) {
        r.em = static_cast<double>(pango_font_description_get_size(desc)) / PANGO_SCALE;
    }
    std::string fontFamily = "Sans";
    if (const PangoFontDescription* desc = pango_layout_get_font_description(layout);
        desc && pango_font_description_get_family(desc)) {
        fontFamily = pango_font_description_get_family(desc);
    }

    // Line metrics of the code font (for the hidden fence lines)
    double codeAscent = 0.8 * r.em;
    double codeDescent = 0.2 * r.em;
    if (const PangoFontDescription* desc = pango_layout_get_font_description(layout)) {
        PangoFontDescription* codeDesc = pango_font_description_copy(desc);
        pango_font_description_set_family(codeDesc, st.codeFont.c_str());
        if (PangoFontMetrics* m = pango_context_get_metrics(pango_layout_get_context(layout), codeDesc, nullptr)) {
            codeAscent = static_cast<double>(pango_font_metrics_get_ascent(m)) / PANGO_SCALE;
            codeDescent = static_cast<double>(pango_font_metrics_get_descent(m)) / PANGO_SCALE;
            pango_font_metrics_unref(m);
        }
        pango_font_description_free(codeDesc);
    }

    r.attrs = xoj::util::PangoAttrListSPtr(pango_attr_list_new(), xoj::util::adopt);
    AttrBuilder a(r.attrs.get(), r.em);
    const Rgb text3 = toRgb(textColor);
    const Rgb accent = toRgb(st.accentColor);
    const Rgb quoteColor = desaturate(text3, st.quoteDesaturation / 100.0);

    for (size_t i = 0; i < lines.size(); i++) {
        const auto& li = lines[i];
        const bool rev = r.revealed[i];
        if (shownAsMedia(li.block)) {
            continue;  // See renderMedia()
        }
        switch (li.kind) {
            case LineKind::HEADING:
                a.insert(pango_attr_scale_new(HEADING_SCALE[std::clamp(li.headingLevel, 1, 6) - 1]), li.range);
                a.insert(pango_attr_weight_new(PANGO_WEIGHT_BOLD), li.range);
                rev ? a.dim(li.marker) : a.hide(li.marker);
                break;
            case LineKind::BULLET:
                if (rev) {
                    a.dim(li.marker.start, li.marker.start + 1);
                } else {
                    a.shape(li.marker.start, 1, 0.6, ShapeData{ShapeData::Kind::BULLET, {}, 0, {}, {}, {}});
                }
                break;
            case LineKind::TASK:
                if (rev) {
                    a.dim(li.marker);
                } else {
                    a.hide(li.marker.start, li.taskBox.start);
                    a.shape(li.taskBox.start, 1, 1.0,
                            ShapeData{li.checked ? ShapeData::Kind::BOX_CHECKED : ShapeData::Kind::BOX, accent, 0,
                                      {}, {}, {}});
                    a.hide(li.taskBox.start + 1, li.taskBox.end);
                }
                if (li.checked && !li.content.empty()) {
                    a.insert(pango_attr_foreground_alpha_new(0x8C00), li.content);
                    if (st.strikeDoneTasks) {
                        a.insert(pango_attr_strikethrough_new(true), li.content);
                    }
                }
                break;
            case LineKind::QUOTE:
                a.color(li.content, quoteColor);
                rev ? a.dim(li.marker) : hideQuoteMarkers(a, raw, li.marker);
                break;
            case LineKind::CALLOUT_START: {
                const auto& blk = r.parsed.blocks[static_cast<size_t>(li.block)];
                const Rgb c = calloutColor(blk.info);
                if (!li.content.empty()) {
                    a.insert(pango_attr_weight_new(PANGO_WEIGHT_BOLD), li.content);
                    a.color(li.content, c);
                }
                if (rev) {
                    a.dim(li.marker);
                    a.dim(li.calloutTag);
                    a.color(li.calloutTag, c);
                } else {
                    hideQuoteMarkers(a, raw, li.marker, 0.3);
                    ShapeData d{ShapeData::Kind::CALLOUT, c, 0, blk.info, {}, fontFamily};
                    double width = CALLOUT_ICON_WIDTH;
                    if (li.content.empty()) {
                        d.title = calloutTitle(blk.info);
                        width += boldTextWidth(layout, d.title) / r.em;
                    }
                    a.shape(li.calloutTag.start, 1, width, std::move(d));
                    a.hide(li.calloutTag.start + 1, li.calloutTag.end);
                    // The space between the tag and the title stays
                }
                break;
            }
            case LineKind::CALLOUT_BODY:
                rev ? a.dim(li.marker) : hideQuoteMarkers(a, raw, li.marker, 0.3);
                break;
            case LineKind::RULE:
                rev ? a.dim(li.marker) : a.hide(li.marker);
                break;
            case LineKind::FENCE_OPEN:
            case LineKind::FENCE_CLOSE:
                a.insert(pango_attr_family_new(st.codeFont.c_str()), li.range);
                // Hidden fences stay as blank lines: the padding of the box (and the room of the language label)
                rev ? a.dim(li.marker) : a.hideKeepHeight(li.marker, codeAscent, codeDescent);
                if (li.kind == LineKind::FENCE_OPEN && li.block >= 0 &&
                    r.blockMedia[static_cast<size_t>(li.block)] == Rendered::MediaState::ERROR) {
                    a.insert(pango_attr_underline_new(PANGO_UNDERLINE_ERROR), li.range);
                    a.insert(pango_attr_underline_color_new(0xE000, 0x2000, 0x2000), li.range);
                }
                break;
            case LineKind::CODE:
                a.insert(pango_attr_family_new(st.codeFont.c_str()), li.range);
                break;
            case LineKind::NUMBERED:
            case LineKind::PLAIN:
                break;
        }
    }

    // Base text colour of the code scheme (inserted first: the syntax colours below take precedence)
    if (const auto fg = schemeColors(st.codeScheme).foreground; fg) {
        for (size_t bi = 0; bi < r.parsed.blocks.size(); bi++) {
            const auto& b = r.parsed.blocks[bi];
            if (b.type == Block::Type::CODE && !shownAsMedia(static_cast<int>(bi))) {
                a.color({lines[b.firstLine].range.start, lines[b.lastLine].range.end}, {fg->r, fg->g, fg->b});
            }
        }
    }

    // Syntax highlighting of code blocks
    for (size_t bi = 0; bi < r.parsed.blocks.size(); bi++) {
        const auto& b = r.parsed.blocks[bi];
        if (b.type != Block::Type::CODE || b.firstLine + 1 > b.lastLine || shownAsMedia(static_cast<int>(bi))) {
            continue;
        }
        size_t lastCode = b.closed ? b.lastLine - 1 : b.lastLine;
        if (lastCode < b.firstLine + 1) {
            continue;
        }
        size_t start = lines[b.firstLine + 1].range.start;
        size_t end = lines[lastCode].range.end;
        if (end <= start) {
            continue;
        }
        std::string language = b.info.empty() ? std::string() : b.info;
        for (const auto& span: highlight(language, std::string(raw.substr(start, end - start)), st.codeScheme)) {
            Range rg{start + span.start, start + span.end};
            if (span.hasForeground) {
                a.color(rg, {span.r, span.g, span.b});
            }
            if (span.bold) {
                a.insert(pango_attr_weight_new(PANGO_WEIGHT_BOLD), rg);
            }
            if (span.italic) {
                a.insert(pango_attr_style_new(PANGO_STYLE_ITALIC), rg);
            }
        }
    }

    // Inline styles
    for (const auto& run: r.parsed.runs) {
        const uint32_t f = run.flags;
        Range rg{run.start, run.end};
        if ((f & MATH) && !r.revealed[lineAt(r.parsed, run.start)]) {
            continue;  // Rendered below
        }
        if (f & EMBED) {
            if (r.revealed[lineAt(r.parsed, run.start)]) {
                a.dim(rg);
            }
            continue;  // Otherwise rendered below
        }
        if (f & BOLD) {
            a.insert(pango_attr_weight_new(PANGO_WEIGHT_BOLD), rg);
        }
        if (f & ITALIC) {
            a.insert(pango_attr_style_new(PANGO_STYLE_ITALIC), rg);
        }
        if (f & STRIKE) {
            a.insert(pango_attr_strikethrough_new(true), rg);
        }
        if (f & CODE) {
            a.insert(pango_attr_family_new(st.codeFont.c_str()), rg);
        }
        if (f & LINK) {
            a.color(rg, accent);
            a.insert(pango_attr_underline_new(PANGO_UNDERLINE_SINGLE), rg);
        }
        if (f & SYNTAX) {
            r.revealed[lineAt(r.parsed, run.start)] ? a.dim(rg) : a.hide(rg);
        }
    }

    renderMath(a, layout, r, raw);
    renderMedia(a, layout, r, raw, blockMedia);

    r.active = true;
    return r;
}

// ----------------------------------------------------------------------------------------------------------------
// Decorations

namespace {

struct LabelGeometry {
    double x, y, width, height, baseline;
    std::string text;
};

/// Language label of a code block, drawn at the right of its opening fence line
bool codeLabel(PangoLayout* layout, const Rendered& r, const Block& b, const std::vector<LineGeometry>& geo,
               LabelGeometry& out) {
    if (b.type != Block::Type::CODE || b.info.empty() || r.revealed[b.firstLine] || !geo[b.firstLine].set) {
        return false;
    }
    // Index of the block (for the state of ```manim blocks)
    const size_t bi = static_cast<size_t>(&b - r.parsed.blocks.data());
    const auto state = bi < r.blockMedia.size() ? r.blockMedia[bi] : Rendered::MediaState::NONE;
    if (state == Rendered::MediaState::SHOWN) {
        return false;
    }
    if (state == Rendered::MediaState::PENDING) {
        out.text = "Manim · rendering…";
    } else if (state == Rendered::MediaState::ERROR) {
        std::string err = r.blockMediaError[bi];
        if (g_utf8_strlen(err.c_str(), -1) > 60) {
            gchar* cut = g_utf8_substring(err.c_str(), 0, 59);
            err = std::string(cut) + "…";
            g_free(cut);
        }
        out.text = "Manim error: " + err;
    } else if (!r.style->showCodeLanguageLabel) {
        return false;
    } else {
        out.text = languageName(b.info);
    }
    const double size = 0.7 * r.em;
    xoj::util::GObjectSPtr<PangoLayout> lp(pango_layout_new(pango_layout_get_context(layout)), xoj::util::adopt);
    PangoLayout* l = lp.get();
    PangoFontDescription* desc = pango_font_description_from_string("Sans");
    pango_font_description_set_absolute_size(desc, size * PANGO_SCALE);
    pango_layout_set_font_description(l, desc);
    pango_font_description_free(desc);
    pango_layout_set_text(l, out.text.c_str(), -1);
    int w = 0;
    int h = 0;
    pango_layout_get_size(l, &w, &h);
    out.baseline = static_cast<double>(pango_layout_get_baseline(l)) / PANGO_SCALE;
    out.width = static_cast<double>(w) / PANGO_SCALE;
    out.height = static_cast<double>(h) / PANGO_SCALE;
    const auto& g = geo[b.firstLine];
    out.x = contentWidth(layout) - out.width;
    out.y = (g.top + g.bottom - out.height) / 2;
    return true;
}

/// Spans of consecutive runs having one of `flags`
std::vector<Range> flagSpans(const Parsed& parsed, uint32_t flags) {
    std::vector<Range> spans;
    for (const auto& run: parsed.runs) {
        if (!(run.flags & flags)) {
            continue;
        }
        if (!spans.empty() && spans.back().end == run.start) {
            spans.back().end = run.end;
        } else {
            spans.push_back({run.start, run.end});
        }
    }
    return spans;
}

constexpr double BLOCK_OVERHANG = 0.4;    ///< Code/callout boxes overhang the text by this on both sides (in em)
constexpr double CODE_SPAN_PAD = 0.18;    ///< Horizontal padding of inline code backgrounds (in em)
constexpr double HIGHLIGHT_PAD = 0.05;    ///< Horizontal padding of highlight backgrounds (in em)
constexpr double SPAN_TOP_INSET = 0.85;   ///< Span backgrounds start at this fraction of the ascent

}  // namespace

void drawDecorations(cairo_t* cr, PangoLayout* layout, const Rendered& r) {
    if (!r.active) {
        return;
    }
    const auto& parsed = r.parsed;
    const double em = r.em;
    const auto geo = lineGeometry(layout, parsed);
    const double width = contentWidth(layout);
    const Rgb accent = toRgb(r.style->accentColor);
    const Rgb text3 = toRgb(r.textColor);
    const char* text = pango_layout_get_text(layout);
    const SchemeColors scheme = schemeColors(r.style->codeScheme);
    const Rgb codeLabelColor = scheme.foreground ? Rgb{scheme.foreground->r, scheme.foreground->g, scheme.foreground->b}
                                                 : text3;

    cairo_save(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_OVER);

    // Code blocks and callouts
    for (size_t bi = 0; bi < parsed.blocks.size(); bi++) {
        const auto& b = parsed.blocks[bi];
        if (!geo[b.firstLine].set || !geo[b.lastLine].set ||
            (bi < r.blockMedia.size() && r.blockMedia[bi] == Rendered::MediaState::SHOWN)) {
            continue;
        }
        const double top = geo[b.firstLine].top;
        const double bottom = geo[b.lastLine].bottom;
        const double x = -BLOCK_OVERHANG * em;
        const double w = width + 2 * BLOCK_OVERHANG * em;
        if (b.type == Block::Type::CODE) {
            roundedRect(cr, x, top, w, bottom - top, 0.3 * em);
            if (const auto& bg = scheme.background; bg) {
                cairo_set_source_rgb(cr, bg->r, bg->g, bg->b);
            } else {
                cairo_set_source_rgba(cr, 0.5, 0.5, 0.5, 0.12);
            }
            cairo_fill(cr);
            LabelGeometry label;
            if (codeLabel(layout, r, b, geo, label)) {
                xoj::util::GObjectSPtr<PangoLayout> lp(pango_layout_new(pango_layout_get_context(layout)),
                                                       xoj::util::adopt);
                PangoLayout* l = lp.get();
                PangoFontDescription* desc = pango_font_description_from_string("Sans");
                pango_font_description_set_absolute_size(desc, 0.7 * em * PANGO_SCALE);
                pango_layout_set_font_description(l, desc);
                pango_font_description_free(desc);
                pango_layout_set_text(l, label.text.c_str(), -1);
                cairo_move_to(cr, label.x, label.y);
                cairo_set_source_rgba(cr, codeLabelColor.r, codeLabelColor.g, codeLabelColor.b, 0.45);
                pango_cairo_show_layout(cr, l);
            }
        } else if (b.type == Block::Type::CALLOUT) {
            const Rgb c = calloutColor(b.info);
            roundedRect(cr, x, top, w, bottom - top, 0.3 * em);
            cairo_set_source_rgba(cr, c.r, c.g, c.b, 0.1);
            cairo_fill(cr);
            roundedRect(cr, x, top, 0.18 * em, bottom - top, 0.09 * em);
            cairo_set_source_rgba(cr, c.r, c.g, c.b, 0.9);
            cairo_fill(cr);
        }
    }

    // Quote bars and rules
    for (size_t i = 0; i < parsed.lines.size(); i++) {
        const auto& li = parsed.lines[i];
        if (r.revealed[i] || !geo[i].set) {
            continue;
        }
        if (li.kind == LineKind::QUOTE) {
            for (size_t k = li.marker.start; k < li.marker.end; k++) {
                if (text[k] != '>') {
                    continue;
                }
                PangoRectangle pos;
                pango_layout_index_to_pos(layout, static_cast<int>(k), &pos);
                const double x = static_cast<double>(pos.x) / PANGO_SCALE + 0.15 * em;
                cairo_rectangle(cr, x, geo[i].top, 0.15 * em, geo[i].bottom - geo[i].top);
            }
            cairo_set_source_rgba(cr, accent.r, accent.g, accent.b, 0.85);
            cairo_fill(cr);
        } else if (li.kind == LineKind::RULE) {
            const double y = (geo[i].top + geo[i].bottom) / 2;
            cairo_set_line_width(cr, std::max(0.07 * em, 0.5));
            cairo_move_to(cr, 0, y);
            cairo_line_to(cr, width, y);
            cairo_set_source_rgba(cr, text3.r, text3.g, text3.b, 0.3);
            cairo_stroke(cr);
        }
    }

    // Inline code and highlights
    auto drawSpans = [&](uint32_t flag, double pad, double vInset, double radius, double red, double green, double blue,
                         double alpha) {
        for (const auto& span: flagSpans(parsed, flag)) {
            for (const auto& rc: rangeRects(layout, span.start, span.end)) {
                const double top = rc.baseline - vInset * (rc.baseline - rc.top);
                roundedRect(cr, rc.x1 - pad, top, rc.x2 - rc.x1 + 2 * pad, rc.bottom - top, radius);
            }
        }
        cairo_set_source_rgba(cr, red, green, blue, alpha);
        cairo_fill(cr);
    };
    drawSpans(CODE, CODE_SPAN_PAD * em, SPAN_TOP_INSET, 0.2 * em, 0.5, 0.5, 0.5, 0.15);
    drawSpans(HIGHLIGHT, HIGHLIGHT_PAD * em, SPAN_TOP_INSET, 0.1 * em, 1.0, 0.82, 0.0, 0.45);

    cairo_restore(cr);
}

std::optional<xoj::util::Rectangle<double>> decorationBounds(PangoLayout* layout, const Rendered& r) {
    if (!r.active) {
        return std::nullopt;
    }
    std::optional<xoj::util::Rectangle<double>> out;
    auto add = [&out](double x, double y, double w, double h) {
        xoj::util::Rectangle<double> rc(x, y, w, h);
        if (out) {
            out->unite(rc);
        } else {
            out = rc;
        }
    };
    const double em = r.em;
    const auto geo = lineGeometry(layout, r.parsed);
    const double width = contentWidth(layout);
    for (size_t bi = 0; bi < r.parsed.blocks.size(); bi++) {
        const auto& b = r.parsed.blocks[bi];
        if (b.type == Block::Type::MATH || !geo[b.firstLine].set || !geo[b.lastLine].set ||
            (bi < r.blockMedia.size() && r.blockMedia[bi] == Rendered::MediaState::SHOWN)) {
            continue;
        }
        const double top = geo[b.firstLine].top;
        add(-BLOCK_OVERHANG * em, top, width + 2 * BLOCK_OVERHANG * em, geo[b.lastLine].bottom - top);
        LabelGeometry label;
        if (codeLabel(layout, r, b, geo, label)) {
            add(label.x, label.y, label.width, label.height);
        }
    }
    auto addSpans = [&](uint32_t flag, double pad) {
        for (const auto& span: flagSpans(r.parsed, flag)) {
            for (const auto& rc: rangeRects(layout, span.start, span.end)) {
                add(rc.x1 - pad, rc.top, rc.x2 - rc.x1 + 2 * pad, rc.bottom - rc.top);
            }
        }
    };
    addSpans(CODE, CODE_SPAN_PAD * em);
    addSpans(HIGHLIGHT, HIGHLIGHT_PAD * em);
    return out;
}

std::vector<HitArea> hitAreas(PangoLayout* layout, const Rendered& r) {
    std::vector<HitArea> areas;
    if (!r.active) {
        return areas;
    }
    for (const auto& link: r.parsed.links) {
        for (const auto& rc: rangeRects(layout, link.start, link.end)) {
            areas.push_back({HitArea::Kind::LINK, rc.x1, rc.top, rc.x2 - rc.x1, rc.bottom - rc.top, link.url});
        }
    }
    for (size_t i = 0; i < r.parsed.lines.size(); i++) {
        const auto& li = r.parsed.lines[i];
        if (li.kind != LineKind::TASK || r.revealed[i]) {
            continue;
        }
        PangoRectangle pos;
        pango_layout_index_to_pos(layout, static_cast<int>(li.taskBox.start), &pos);
        HitArea h{HitArea::Kind::TASK,
                  static_cast<double>(pos.x) / PANGO_SCALE,
                  static_cast<double>(pos.y) / PANGO_SCALE,
                  static_cast<double>(pos.width) / PANGO_SCALE,
                  static_cast<double>(pos.height) / PANGO_SCALE,
                  {}};
        h.offset = li.taskBox.start;
        areas.push_back(std::move(h));
    }
    const auto geo = lineGeometry(layout, r.parsed);
    for (const auto& b: r.parsed.blocks) {
        LabelGeometry label;
        if (codeLabel(layout, r, b, geo, label)) {
            HitArea h{HitArea::Kind::CODE_LANGUAGE, label.x, label.y, label.width, label.height, b.info};
            h.offset = r.parsed.lines[b.firstLine].range.start;
            h.end = r.parsed.lines[b.firstLine].range.end;
            areas.push_back(std::move(h));
        }
    }
    for (const auto& m: r.mediaShapes) {
        const auto rects = rangeRects(layout, m.index, m.index + 1);
        if (rects.empty() || rects[0].x2 <= rects[0].x1) {
            continue;
        }
        const auto& rc = rects[0];
        HitArea h{HitArea::Kind::VIDEO, rc.x1, rc.baseline - m.height, rc.x2 - rc.x1, m.height, m.video};
        h.offset = m.index;
        areas.push_back(std::move(h));
    }
    return areas;
}

}  // namespace xoj::markdown
