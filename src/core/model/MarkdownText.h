/*
 * Xournal++
 *
 * Markdown parser for Text elements (Obsidian flavoured).
 *
 * The parser never changes the text: it returns style runs, links and per-line block information on the raw text, so
 * that layouts keep the raw text (buffer offsets == layout indices). The syntax is hidden or dimmed by the renderer
 * (MarkdownRender.h).
 *
 * Inline: **bold** __bold__ *italic* _italic_ ~~strike~~ ==highlight== `code` [label](url), bare http(s):// and www.
 * links, \ escapes.
 * Blocks: # to ###### headings, - * + bullets, - [ ] / - [x] tasks, 1. numbered items, > quotes, > [!type] callouts,
 * --- *** ___ rules, ``` / ~~~ fenced code blocks with a language.
 * Math: $inline$ and $$display$$ (on one line, or as a block from a line starting with $$ to a line ending with $$).
 * Media: ![alt](clip.mp4) video embeds (![alt|300](...) sets the width in points); ```manim code blocks are rendered by
 * the renderer (MediaRenderer.h).
 *
 * @license GNU GPLv2 or later
 */

#pragma once

#include <cstddef>      // for size_t
#include <cstdint>      // for uint32_t
#include <string>       // for string
#include <string_view>  // for string_view
#include <vector>       // for vector

namespace xoj::markdown {

/// Inline style flags
enum Flag : uint32_t {
    BOLD = 1 << 0,
    ITALIC = 1 << 1,
    STRIKE = 1 << 2,
    HIGHLIGHT = 1 << 3,
    CODE = 1 << 4,
    LINK = 1 << 5,
    SYNTAX = 1 << 6,  ///< Markup characters: hidden in Live Preview, dimmed on revealed lines
    MATH = 1 << 7,    ///< LaTeX math (the $ delimiters also have SYNTAX)
    EMBED = 1 << 8,   ///< ![alt](video) embed (the whole span)
};

/// A byte range [start, end) of the raw text
struct Range {
    size_t start = 0;
    size_t end = 0;
    bool empty() const { return end <= start; }
};

/// A styled byte range of the raw text
struct Run {
    size_t start;
    size_t end;
    uint32_t flags;
};

struct LinkRun {
    size_t start;
    size_t end;
    std::string url;
};

/// A LaTeX formula: [start, end) includes the $ / $$ delimiters, `body` is the TeX source between them
struct MathSpan {
    size_t start;
    size_t end;
    Range body;
    bool display;    ///< $$...$$
    int block = -1;  ///< Index in Parsed::blocks if the formula is a math block (alone on its line(s))
};

/// A video embed ![alt](path): [start, end) is the whole span
struct EmbedSpan {
    size_t start;
    size_t end;
    std::string path;  ///< As written (may be relative to the document)
    std::string alt;   ///< Without the size suffix
    double width = 0;  ///< From ![alt|width](...), in points. 0: automatic
};

/// Is the path a video file (by its extension)?
bool isVideoPath(std::string_view path);

enum class LineKind {
    PLAIN,
    HEADING,
    BULLET,
    TASK,
    NUMBERED,
    QUOTE,
    CALLOUT_START,
    CALLOUT_BODY,
    RULE,
    FENCE_OPEN,
    FENCE_CLOSE,
    CODE,
    MATH,  ///< Line of a math block
};

struct LineInfo {
    Range range;  ///< The line, without its '\n'
    LineKind kind = LineKind::PLAIN;
    int headingLevel = 0;  ///< 1 to 6 for headings
    bool checked = false;  ///< Tasks
    /**
     * Block markup at the start of the line (after the indentation): "## ", "- ", "- [ ] ", "> " (all nested quote
     * markers), "> " of callouts, the whole line for rules and fences. Empty for plain lines.
     */
    Range marker;
    Range taskBox;     ///< "[ ]" / "[x]" of tasks
    Range calloutTag;  ///< "[!type]" (with an optional + or -) of callout starts
    Range content;     ///< The text after the markup
    int block = -1;    ///< Index in Parsed::blocks, for code blocks, callouts and math blocks
};

struct Block {
    enum class Type { CODE, CALLOUT, MATH } type;
    size_t firstLine;
    size_t lastLine;
    std::string info;  ///< Code: the language (may be empty). Callout: the type, lower case (e.g. "note")
    bool closed = true;
};

struct Parsed {
    std::vector<Run> runs;
    std::vector<LinkRun> links;
    std::vector<MathSpan> math;  ///< In text order
    std::vector<EmbedSpan> embeds;  ///< In text order
    std::vector<LineInfo> lines;
    std::vector<Block> blocks;
};

Parsed parse(std::string_view raw);

}  // namespace xoj::markdown
