#include "MarkdownText.h"

#include <algorithm>  // for min
#include <cctype>     // for isalnum, tolower
#include <cstdlib>  // for strtod
#include <cstring>  // for strchr
#include <utility>  // for move

namespace xoj::markdown {

namespace {

constexpr size_t npos = std::string_view::npos;

bool isSpace(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; }
bool isDigit(char c) { return c >= '0' && c <= '9'; }
/// Bytes >= 0x80 (UTF-8 sequences) count as word characters
bool isWordChar(char c) {
    auto u = static_cast<unsigned char>(c);
    return u >= 0x80 || std::isalnum(u) != 0;
}
bool isEscapable(char c) { return c != '\0' && std::strchr("\\`*_~=[]()#+-.!>|$", c) != nullptr; }
bool startsWith(std::string_view s, size_t i, std::string_view prefix) { return s.substr(i, prefix.size()) == prefix; }

/// Length of the run of character c starting at i
size_t runLength(std::string_view s, size_t i, char c) {
    size_t n = 0;
    while (i + n < s.size() && s[i + n] == c) {
        n++;
    }
    return n;
}

std::string_view trim(std::string_view s) {
    while (!s.empty() && isSpace(s.front())) {
        s.remove_prefix(1);
    }
    while (!s.empty() && isSpace(s.back())) {
        s.remove_suffix(1);
    }
    return s;
}

/// Collects the inline runs and links, in raw text coordinates
class Inline {
public:
    Inline(const char* base, Parsed& out): base(base), out(out) {}

    size_t pos(std::string_view s) const { return static_cast<size_t>(s.data() - base); }

    void content(std::string_view s, uint32_t flags) {
        if (s.empty() || flags == 0) {
            return;
        }
        size_t start = pos(s);
        size_t end = start + s.size();
        if (!out.runs.empty() && out.runs.back().end == start && out.runs.back().flags == flags) {
            out.runs.back().end = end;
        } else {
            out.runs.push_back({start, end, flags});
        }
    }
    void syntax(std::string_view s, uint32_t flags) { content(s, flags | SYNTAX); }
    void link(size_t start, size_t end, std::string url) {
        if (end > start && !url.empty()) {
            out.links.push_back({start, end, std::move(url)});
        }
    }
    void math(size_t start, size_t end, Range body, bool display, int block = -1) {
        out.math.push_back({start, end, body, display, block});
    }
    void embed(EmbedSpan e) { out.embeds.push_back(std::move(e)); }

private:
    const char* base;
    Parsed& out;
};

/**
 * For a '$' at i: index of the delimiter closing the math span opened there, or npos. `len` is set to the length of
 * the delimiters (2 for $$display$$, 1 for $inline$). Inline math follows Pandoc: no space after the opening $, no
 * space before the closing $ and no digit after it (so "$5 and $6" is not math).
 */
size_t findMathCloser(std::string_view s, size_t i, size_t& len) {
    len = startsWith(s, i, "$$") ? 2 : 1;
    const size_t bodyStart = i + len;
    if (bodyStart >= s.size() || (len == 1 && isSpace(s[bodyStart]))) {
        return npos;
    }
    for (size_t k = bodyStart; k < s.size(); k++) {
        if (s[k] == '\\') {
            k++;
            continue;
        }
        if (s[k] != '$') {
            continue;
        }
        if (len == 2) {
            if (k + 1 < s.size() && s[k + 1] == '$') {
                return trim(s.substr(bodyStart, k - bodyStart)).empty() ? npos : k;
            }
            continue;  // A single $ inside display math
        }
        if (k > bodyStart && !isSpace(s[k - 1]) && (k + 1 >= s.size() || !isDigit(s[k + 1]))) {
            return k;
        }
    }
    return npos;
}

/**
 * Find the closing delimiter (made of `len` times `c`) for an opener ending at `from`.
 * Returns the index of the closing delimiter, or npos.
 */
size_t findCloser(std::string_view s, size_t from, char c, size_t len) {
    size_t k = from;
    while (k < s.size()) {
        if (s[k] == '\\' && k + 1 < s.size()) {
            k += 2;
            continue;
        }
        if (s[k] == '`') {  // Skip code spans
            size_t close = s.find('`', k + 1);
            if (close != npos) {
                k = close + 1;
                continue;
            }
        }
        if (s[k] == '$') {  // Skip math
            size_t mathLen = 0;
            size_t close = findMathCloser(s, k, mathLen);
            if (close != npos) {
                k = close + mathLen;
                continue;
            }
        }
        if (s[k] != c) {
            k++;
            continue;
        }
        size_t r = runLength(s, k, c);
        bool prevOk = k > from && !isSpace(s[k - 1]);
        bool lengthOk = len == 1 ? r != 2 : r >= len;  // a run of exactly 2 is a bold delimiter, not an italic one
        if (prevOk && lengthOk) {
            size_t pos = k + r - len;  // Use the end of the run (e.g. "***" closes "**" after an inner "*")
            if (c != '_' || pos + len >= s.size() || !isWordChar(s[pos + len])) {
                return pos;
            }
        }
        k += r;
    }
    return npos;
}

/// Index of the ']' closing the '[' at i, or npos
size_t findClosingBracket(std::string_view s, size_t i) {
    int depth = 0;
    for (size_t k = i; k < s.size(); k++) {
        if (s[k] == '\\') {
            k++;
        } else if (s[k] == '[') {
            depth++;
        } else if (s[k] == ']') {
            if (--depth == 0) {
                return k;
            }
        }
    }
    return npos;
}

void parseInline(std::string_view s, uint32_t flags, Inline& b);

/// Try to parse an emphasis span (bold / italic / strike / highlight) at i. Returns the index after it, or npos.
size_t tryEmphasis(std::string_view s, size_t i, uint32_t flags, Inline& b, size_t& textStart) {
    char c = s[i];
    size_t len = 0;
    uint32_t f = 0;
    if (c == '~' || c == '=') {
        if (runLength(s, i, c) < 2) {
            return npos;
        }
        len = 2;
        f = c == '~' ? STRIKE : HIGHLIGHT;
    } else if (c == '*' || c == '_') {
        len = (i + 1 < s.size() && s[i + 1] == c) ? 2 : 1;
        f = len == 2 ? BOLD : ITALIC;
        if (c == '_' && i > 0 && isWordChar(s[i - 1])) {
            return npos;  // snake_case is not emphasis
        }
    } else {
        return npos;
    }

    size_t innerStart = i + len;
    if (innerStart >= s.size() || isSpace(s[innerStart])) {
        return npos;
    }
    size_t close = findCloser(s, innerStart, c, len);
    if (close == npos || close == innerStart) {
        return npos;
    }

    b.content(s.substr(textStart, i - textStart), flags);
    auto inner = flags | f;
    b.syntax(s.substr(i, len), inner);
    parseInline(s.substr(innerStart, close - innerStart), inner, b);
    b.syntax(s.substr(close, len), inner);
    textStart = close + len;
    return textStart;
}

/// Try to parse [label](url) at i. Returns the index after it, or npos.
size_t tryLink(std::string_view s, size_t i, uint32_t flags, Inline& b, size_t& textStart) {
    size_t closeBracket = findClosingBracket(s, i);
    if (closeBracket == npos || closeBracket + 1 >= s.size() || s[closeBracket + 1] != '(') {
        return npos;
    }
    size_t closeParen = s.find(')', closeBracket + 2);
    if (closeParen == npos) {
        return npos;
    }
    std::string_view url = trim(s.substr(closeBracket + 2, closeParen - closeBracket - 2));

    b.content(s.substr(textStart, i - textStart), flags);
    b.syntax(s.substr(i, 1), flags);
    std::string_view label = s.substr(i + 1, closeBracket - i - 1);
    parseInline(label, flags | LINK, b);
    b.syntax(s.substr(closeBracket, closeParen + 1 - closeBracket), flags);
    std::string target(url);
    if (startsWith(target, 0, "www.")) {
        target = "https://" + target;
    }
    b.link(b.pos(label), b.pos(label) + label.size(), std::move(target));
    textStart = closeParen + 1;
    return textStart;
}

/// Try to parse a video embed ![alt](path) at i (the '!'). Returns the index after it, or npos.
size_t tryEmbed(std::string_view s, size_t i, uint32_t flags, Inline& b, size_t& textStart) {
    if (i + 1 >= s.size() || s[i + 1] != '[') {
        return npos;
    }
    size_t closeBracket = findClosingBracket(s, i + 1);
    if (closeBracket == npos || closeBracket + 1 >= s.size() || s[closeBracket + 1] != '(') {
        return npos;
    }
    size_t closeParen = s.find(')', closeBracket + 2);
    if (closeParen == npos) {
        return npos;
    }
    std::string_view path = trim(s.substr(closeBracket + 2, closeParen - closeBracket - 2));
    if (path.size() >= 2 && path.front() == '<' && path.back() == '>') {
        path = path.substr(1, path.size() - 2);  // ![](<path with spaces.mp4>)
    }
    if (path.empty() || !isVideoPath(path)) {
        return npos;
    }
    EmbedSpan e;
    e.path = std::string(path);
    std::string_view alt = s.substr(i + 2, closeBracket - i - 2);
    if (size_t bar = alt.rfind('|'); bar != npos) {
        std::string size(trim(alt.substr(bar + 1)));
        if (!size.empty() && isDigit(size[0])) {
            e.width = std::strtod(size.c_str(), nullptr);  // "300" or "300x200" (the height follows the video)
            alt = alt.substr(0, bar);
        }
    }
    e.alt = std::string(trim(alt));

    b.content(s.substr(textStart, i - textStart), flags);
    b.content(s.substr(i, closeParen + 1 - i), flags | EMBED);
    e.start = b.pos(s) + i;
    e.end = b.pos(s) + closeParen + 1;
    b.embed(std::move(e));
    textStart = closeParen + 1;
    return textStart;
}

/// Try to parse a bare URL at i. Returns the index after it, or npos.
size_t tryAutolink(std::string_view s, size_t i, uint32_t flags, Inline& b, size_t& textStart) {
    if (i > 0 && isWordChar(s[i - 1])) {
        return npos;
    }
    bool www = startsWith(s, i, "www.");
    if (!www && !startsWith(s, i, "https://") && !startsWith(s, i, "http://")) {
        return npos;
    }
    size_t end = i;
    while (end < s.size() && !isSpace(s[end])) {
        end++;
    }
    // Do not include trailing punctuation
    while (end > i && std::strchr(".,;:!?)]'\"*_~=", s[end - 1]) != nullptr) {
        end--;
    }
    std::string_view url = s.substr(i, end - i);
    if (url.size() <= (www ? 4u : 8u)) {
        return npos;
    }

    b.content(s.substr(textStart, i - textStart), flags);
    b.content(url, flags | LINK);
    b.link(b.pos(url), b.pos(url) + url.size(), www ? "https://" + std::string(url) : std::string(url));
    textStart = end;
    return end;
}

void parseInline(std::string_view s, uint32_t flags, Inline& b) {
    size_t textStart = 0;
    size_t i = 0;
    while (i < s.size()) {
        char c = s[i];
        size_t next = npos;
        if (c == '\\' && i + 1 < s.size() && isEscapable(s[i + 1])) {
            b.content(s.substr(textStart, i - textStart), flags);
            b.syntax(s.substr(i, 1), flags);
            textStart = i + 1;  // The escaped character is plain content
            next = i + 2;
        } else if (c == '`') {
            size_t close = s.find('`', i + 1);
            if (close != npos && close > i + 1) {
                b.content(s.substr(textStart, i - textStart), flags);
                auto code = flags | CODE;
                b.syntax(s.substr(i, 1), code);
                b.content(s.substr(i + 1, close - i - 1), code);
                b.syntax(s.substr(close, 1), code);
                textStart = next = close + 1;
            }
        } else if (c == '$') {
            size_t len = 0;
            size_t close = findMathCloser(s, i, len);
            if (close != npos) {
                b.content(s.substr(textStart, i - textStart), flags);
                auto m = flags | MATH;
                b.syntax(s.substr(i, len), m);
                b.content(s.substr(i + len, close - i - len), m);
                b.syntax(s.substr(close, len), m);
                const size_t base = b.pos(s);
                b.math(base + i, base + close + len, {base + i + len, base + close}, len == 2);
                textStart = next = close + len;
            }
        } else if (c == '*' || c == '_' || c == '~' || c == '=') {
            next = tryEmphasis(s, i, flags, b, textStart);
        } else if (c == '!' && !(flags & LINK)) {
            next = tryEmbed(s, i, flags, b, textStart);
        } else if (c == '[' && !(flags & LINK)) {
            next = tryLink(s, i, flags, b, textStart);
        } else if ((c == 'h' || c == 'w') && !(flags & LINK)) {
            next = tryAutolink(s, i, flags, b, textStart);
        }

        if (next != npos) {
            i = next;
        } else if (c == '*' || c == '_' || c == '~' || c == '=' || c == '$') {
            i += runLength(s, i, c);  // An unmatched delimiter run is literal text
        } else {
            i++;
        }
    }
    b.content(s.substr(textStart), flags);
}

/// Is `rest` a thematic break (--- *** ___, spaces allowed)?
bool isRule(std::string_view rest) {
    char c = 0;
    int count = 0;
    for (char ch: rest) {
        if (ch == ' ' || ch == '\t') {
            continue;
        }
        if (ch != '-' && ch != '*' && ch != '_') {
            return false;
        }
        if (c != 0 && ch != c) {
            return false;
        }
        c = ch;
        count++;
    }
    return count >= 3;
}

/// Is `rest` a closing fence for a block opened with `len` times `c`?
bool isClosingFence(std::string_view rest, char c, size_t len) {
    size_t n = runLength(rest, 0, c);
    return n >= len && trim(rest.substr(n)).empty();
}

/**
 * For a "$$" at `open` (at the start of a line): index of the "$$" closing a math block, or npos if there is none or if
 * something follows it on its line.
 */
size_t findMathBlockCloser(std::string_view raw, size_t open) {
    size_t k = open + 2;
    while (k + 1 < raw.size()) {
        if (raw[k] == '\\') {
            k += 2;
            continue;
        }
        if (raw[k] == '$' && raw[k + 1] == '$') {
            break;
        }
        k++;
    }
    if (k + 1 >= raw.size() || trim(raw.substr(open + 2, k - open - 2)).empty()) {
        return npos;
    }
    size_t lineEnd = raw.find('\n', k);
    std::string_view after = raw.substr(k + 2, lineEnd == npos ? npos : lineEnd - k - 2);
    return trim(after).empty() ? k : npos;
}

std::string toLower(std::string_view s) {
    std::string r(s);
    for (auto& ch: r) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    return r;
}

}  // namespace

bool isVideoPath(std::string_view path) {
    static constexpr std::string_view EXT[] = {".mp4", ".m4v", ".webm", ".mkv", ".mov",
                                               ".avi", ".ogv", ".gif", ".mpg"};
    const size_t dot = path.rfind('.');
    if (dot == std::string_view::npos) {
        return false;
    }
    const std::string ext = toLower(path.substr(dot));
    for (auto e: EXT) {
        if (ext == e) {
            return true;
        }
    }
    return false;
}

Parsed parse(std::string_view raw) {
    Parsed out;
    Inline b(raw.data(), out);

    auto R = [&](std::string_view s) { return Range{b.pos(s), b.pos(s) + s.size()}; };

    int codeBlock = -1;  ///< Index of the open code block
    char fenceChar = 0;
    size_t fenceLen = 0;
    int callout = -1;  ///< Index of the open callout
    int mathBlock = -1;      ///< Index of the open math block
    size_t mathClose = npos;  ///< Offset of the "$$" closing the open math block

    size_t lineStart = 0;
    while (true) {
        size_t lineEnd = raw.find('\n', lineStart);
        std::string_view line = raw.substr(lineStart, lineEnd == npos ? npos : lineEnd - lineStart);
        if (!line.empty() && line.back() == '\r') {
            line.remove_suffix(1);
        }

        LineInfo li;
        li.range = R(line);
        const size_t lineIndex = out.lines.size();

        size_t indent = 0;
        while (indent < line.size() && (line[indent] == ' ' || line[indent] == '\t')) {
            indent++;
        }
        std::string_view rest = line.substr(indent);

        const size_t mathCloser = (mathBlock < 0 && codeBlock < 0 && startsWith(rest, 0, "$$"))
                                          ? findMathBlockCloser(raw, b.pos(rest))
                                          : npos;

        if (mathBlock >= 0) {
            auto& blk = out.blocks[static_cast<size_t>(mathBlock)];
            li.block = mathBlock;
            li.kind = LineKind::MATH;
            blk.lastLine = lineIndex;
            if (mathClose < li.range.end) {
                b.content(raw.substr(li.range.start, mathClose - li.range.start), MATH);
                b.syntax(raw.substr(mathClose, 2), MATH);
                li.content = Range{li.range.start, mathClose};
                li.marker = Range{mathClose, mathClose + 2};
                blk.closed = true;
                mathBlock = -1;
                mathClose = npos;
            } else {
                b.content(line, MATH);
                li.content = li.range;
            }
        } else if (mathCloser != npos) {
            callout = -1;
            const size_t open = b.pos(rest);
            li.kind = LineKind::MATH;
            li.marker = Range{open, open + 2};
            const int idx = static_cast<int>(out.blocks.size());
            li.block = idx;
            out.blocks.push_back({Block::Type::MATH, lineIndex, lineIndex, {}, false});
            b.math(open, mathCloser + 2, {open + 2, mathCloser}, true, idx);
            b.syntax(rest.substr(0, 2), MATH);
            if (mathCloser < li.range.end) {  // $$...$$ on one line
                b.content(raw.substr(open + 2, mathCloser - open - 2), MATH);
                b.syntax(raw.substr(mathCloser, 2), MATH);
                li.content = Range{open + 2, mathCloser};
                out.blocks.back().closed = true;
            } else {
                b.content(rest.substr(2), MATH);
                li.content = Range{open + 2, li.range.end};
                mathBlock = idx;
                mathClose = mathCloser;
            }
        } else if (codeBlock >= 0) {
            auto& blk = out.blocks[static_cast<size_t>(codeBlock)];
            li.block = codeBlock;
            blk.lastLine = lineIndex;
            if (isClosingFence(rest, fenceChar, fenceLen)) {
                li.kind = LineKind::FENCE_CLOSE;
                li.marker = R(rest);
                blk.closed = true;
                codeBlock = -1;
            } else {
                li.kind = LineKind::CODE;
                li.content = R(line);
            }
        } else if ((startsWith(rest, 0, "```") || startsWith(rest, 0, "~~~"))) {
            callout = -1;
            fenceChar = rest[0];
            fenceLen = runLength(rest, 0, fenceChar);
            std::string_view info = trim(rest.substr(fenceLen));
            info = info.substr(0, std::min(info.find(' '), info.size()));
            li.kind = LineKind::FENCE_OPEN;
            li.marker = R(rest);
            codeBlock = static_cast<int>(out.blocks.size());
            li.block = codeBlock;
            out.blocks.push_back({Block::Type::CODE, lineIndex, lineIndex, toLower(info), false});
        } else if (!rest.empty() && rest[0] == '>') {
            size_t k = 0;
            while (k < rest.size() && rest[k] == '>') {
                k++;
                if (k < rest.size() && rest[k] == ' ') {
                    k++;
                }
            }
            li.marker = R(rest.substr(0, k));
            std::string_view after = rest.substr(k);
            size_t close = startsWith(after, 0, "[!") ? after.find(']') : npos;
            if (close != npos && close > 2) {
                size_t tagEnd = close + 1;
                if (tagEnd < after.size() && (after[tagEnd] == '+' || after[tagEnd] == '-')) {
                    tagEnd++;
                }
                li.kind = LineKind::CALLOUT_START;
                li.calloutTag = R(after.substr(0, tagEnd));
                std::string_view title = after.substr(tagEnd);
                if (!title.empty() && title[0] == ' ') {
                    title.remove_prefix(1);
                }
                li.content = R(title);
                callout = static_cast<int>(out.blocks.size());
                li.block = callout;
                out.blocks.push_back({Block::Type::CALLOUT, lineIndex, lineIndex, toLower(after.substr(2, close - 2))});
            } else if (callout >= 0) {
                li.kind = LineKind::CALLOUT_BODY;
                li.content = R(after);
                li.block = callout;
                out.blocks[static_cast<size_t>(callout)].lastLine = lineIndex;
            } else {
                li.kind = LineKind::QUOTE;
                li.content = R(after);
            }
        } else {
            callout = -1;
            size_t hashes = runLength(rest, 0, '#');
            bool bulletChar = !rest.empty() && (rest[0] == '-' || rest[0] == '*' || rest[0] == '+');
            if (hashes >= 1 && hashes <= 6 && hashes < rest.size() && rest[hashes] == ' ') {
                li.kind = LineKind::HEADING;
                li.headingLevel = static_cast<int>(hashes);
                li.marker = R(rest.substr(0, hashes + 1));
                li.content = R(rest.substr(hashes + 1));
            } else if (isRule(rest)) {
                li.kind = LineKind::RULE;
                li.marker = R(rest);
            } else if (bulletChar && rest.size() >= 5 && rest[1] == ' ' && rest[2] == '[' && rest[4] == ']' &&
                       (rest[3] == ' ' || rest[3] == 'x' || rest[3] == 'X') && (rest.size() == 5 || rest[5] == ' ')) {
                li.kind = LineKind::TASK;
                li.checked = rest[3] != ' ';
                size_t markerLen = rest.size() == 5 ? 5 : 6;
                li.marker = R(rest.substr(0, markerLen));
                li.taskBox = R(rest.substr(2, 3));
                li.content = R(rest.substr(markerLen));
            } else if (bulletChar && rest.size() >= 2 && rest[1] == ' ') {
                li.kind = LineKind::BULLET;
                li.marker = R(rest.substr(0, 2));
                li.content = R(rest.substr(2));
            } else {
                size_t digits = 0;
                while (digits < rest.size() && isDigit(rest[digits])) {
                    digits++;
                }
                if (digits > 0 && digits + 1 < rest.size() && (rest[digits] == '.' || rest[digits] == ')') &&
                    rest[digits + 1] == ' ') {
                    li.kind = LineKind::NUMBERED;
                    li.marker = R(rest.substr(0, digits + 2));
                    li.content = R(rest.substr(digits + 2));
                } else {
                    li.content = R(rest);
                }
            }
        }

        if (li.kind != LineKind::CODE && li.kind != LineKind::FENCE_OPEN && li.kind != LineKind::FENCE_CLOSE &&
            li.kind != LineKind::RULE && li.kind != LineKind::MATH && !li.content.empty()) {
            parseInline(raw.substr(li.content.start, li.content.end - li.content.start), 0, b);
        }
        out.lines.push_back(li);

        if (lineEnd == npos) {
            break;
        }
        lineStart = lineEnd + 1;
    }
    return out;
}

}  // namespace xoj::markdown
