/*
 * Xournal++
 *
 * Obsidian-like rendering of Markdown Text elements.
 *
 * Layouts always hold the raw text (so that offsets in the text, the editor buffer and the layout coincide). Markup is
 * hidden with zero-width Pango shapes, or dimmed on "revealed" lines (the lines being edited). Bullets, checkboxes and
 * callout titles are Pango shapes drawn by a custom shape renderer; block backgrounds, quote bars and rules are drawn by
 * drawDecorations() before the text.
 *
 * @license GNU GPLv2 or later
 */

#pragma once

#include <cstddef>  // for size_t
#include <map>      // for map
#include <memory>   // for shared_ptr
#include <optional> // for optional
#include <string>   // for string
#include <vector>   // for vector

#include <cairo.h>        // for cairo_t
#include <pango/pango.h>  // for PangoLayout

#include "util/Color.h"
#include "util/Rectangle.h"
#include "util/raii/PangoSPtr.h"

#include "MarkdownText.h"

namespace xoj::markdown {

/// An action of the text editor that can be bound to a shortcut in the Markdown settings
struct ShortcutAction {
    const char* id;
    const char* label;  ///< Untranslated
    const char* defaultAccelerator;
};
const std::vector<ShortcutAction>& shortcutActions();
std::map<std::string, std::string> defaultShortcuts();

/// User settings of the Markdown rendering (stored in Settings as markdownSettings.*)
struct Style {
    bool enabled = true;
    bool sourceMode = false;  ///< Always show the markup while editing (instead of Live Preview)
    Color accentColor{0xff8a5cf5U};
    int quoteDesaturation = 60;  ///< In percent
    bool strikeDoneTasks = true;
    std::string codeFont = "Consolas";
    std::string codeScheme = "classic";  ///< GtkSourceView style scheme
    std::string defaultCodeLanguage = "python";
    bool showCodeLanguageLabel = true;
    bool mathEnabled = true;   ///< Render $LaTeX$ math (with pdflatex)
    int mathScale = 100;       ///< Size of the formulas relative to the text, in percent
    std::string mathPreamble;  ///< Added to the LaTeX preamble of the formulas (packages, commands...)
    bool mediaEnabled = true;  ///< Show ![](video) embeds and ```manim blocks as videos
    /// Renders a ```manim block. {file} {scene} {media} {quality} are replaced (quoted); any .mp4 under {media} is used
    std::string manimCommand = "manim render -q{quality} --format mp4 --media_dir {media} {file} {scene}";
    std::string manimQuality = "l";  ///< l, m, h, p or k (ManimCommunity's -q)
    std::map<std::string, std::string> shortcuts = defaultShortcuts();  ///< action id -> accelerator ("" = none)

    bool operator==(const Style& o) const = default;
};

/// The style used for rendering. Thread safe.
std::shared_ptr<const Style> getStyle();
void setStyle(std::shared_ptr<const Style> style);

struct Rendered {
    bool active = false;  ///< false if Markdown is disabled
    Parsed parsed;
    std::vector<bool> revealed;  ///< Per line of the text
    Color textColor{};
    std::shared_ptr<const Style> style;
    double em = 12;  ///< Font size of the layout
    xoj::util::PangoAttrListSPtr attrs;

    /// ```manim blocks: per block of `parsed`
    enum class MediaState : char { NONE, SHOWN, PENDING, ERROR };
    std::vector<MediaState> blockMedia;
    std::vector<std::string> blockMediaError;
    /// Videos shown as posters: the byte index of their shape and the video file (UTF-8)
    struct MediaShape {
        size_t index;
        std::string video;
        double height;  ///< Of the poster, above the baseline
    };
    std::vector<MediaShape> mediaShapes;
};

/**
 * Computes the Markdown attributes for the text of `layout` (which must already be set). The attributes are returned
 * in Rendered::attrs and must be set on the layout by the caller (possibly after adding more, e.g. the selection).
 * @param revealed Lines on which the markup is shown (dimmed). nullptr: none (unless the style is in source mode).
 */
Rendered render(PangoLayout* layout, Color textColor, const std::vector<bool>* revealed);

/// Draws the backgrounds, bars, rules and labels. Call before pango_cairo_show_layout(), in layout coordinates.
void drawDecorations(cairo_t* cr, PangoLayout* layout, const Rendered& r);

/// Extent of what drawDecorations() draws, in layout coordinates (code/callout boxes overhang the text).
/// nullopt: nothing is drawn.
std::optional<xoj::util::Rectangle<double>> decorationBounds(PangoLayout* layout, const Rendered& r);

struct HitArea {
    enum class Kind { LINK, TASK, CODE_LANGUAGE, VIDEO } kind;
    double x;  ///< Layout coordinates
    double y;
    double width;
    double height;
    std::string url;     ///< LINK: the URL. CODE_LANGUAGE: the current language. VIDEO: the video file (UTF-8)
    size_t offset = 0;   ///< TASK: offset of the '[' of the checkbox. CODE_LANGUAGE: start of the fence line
    size_t end = 0;      ///< CODE_LANGUAGE: end of the fence line
};
/// Clickable areas (links, checkboxes, code languages, videos)
std::vector<HitArea> hitAreas(PangoLayout* layout, const Rendered& r);

/// Must be installed on the context of layouts rendered with render()
void installShapeRenderer(PangoContext* context);

/// Horizontal extent of a byte range on one line of a layout, with the line's vertical metrics (layout coordinates)
struct LineRect {
    double x1;
    double x2;
    double top;
    double baseline;
    double bottom;
};
/// The pieces (one per line) covered by the byte range [start, end) of the layout's text
std::vector<LineRect> rangeRects(PangoLayout* layout, size_t start, size_t end);

/// Index of the line containing byte `offset`
size_t lineAt(const Parsed& parsed, size_t offset);

}  // namespace xoj::markdown
