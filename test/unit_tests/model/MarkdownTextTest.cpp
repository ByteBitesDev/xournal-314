/*
 * Xournal++
 *
 * This file is part of the Xournal UnitTests
 *
 * @license GNU GPLv2 or later
 */

#include <string>

#include <gtest/gtest.h>

#include "model/MarkdownText.h"

using namespace xoj::markdown;

namespace {
/// Flags of the byte at position pos
uint32_t flagsAt(const Parsed& p, size_t pos) {
    for (const auto& r: p.runs) {
        if (r.start <= pos && pos < r.end) {
            return r.flags;
        }
    }
    return 0;
}

std::string sub(const std::string& s, Range r) { return s.substr(r.start, r.end - r.start); }
}  // namespace

TEST(MarkdownText, plainText) {
    auto p = parse("hello world");
    EXPECT_TRUE(p.runs.empty());
    EXPECT_TRUE(p.links.empty());
    ASSERT_EQ(p.lines.size(), 1u);
    EXPECT_EQ(p.lines[0].kind, LineKind::PLAIN);
}

TEST(MarkdownText, inlineStyles) {
    std::string s = "a **b** *c* ~~d~~ ==e== `f`";
    auto p = parse(s);
    EXPECT_EQ(flagsAt(p, 2), BOLD | SYNTAX);  // "**"
    EXPECT_EQ(flagsAt(p, 4), BOLD);
    EXPECT_EQ(flagsAt(p, s.find('c')), ITALIC);
    EXPECT_EQ(flagsAt(p, s.find('d')), STRIKE);
    EXPECT_EQ(flagsAt(p, s.find('e')), HIGHLIGHT);
    EXPECT_EQ(flagsAt(p, s.find('f')), CODE);
    EXPECT_EQ(flagsAt(p, s.find('`')), CODE | SYNTAX);
    EXPECT_EQ(flagsAt(p, 0), 0u);
}

TEST(MarkdownText, nestedAndLiteral) {
    std::string s = "**bold *it***";
    auto p = parse(s);
    EXPECT_EQ(flagsAt(p, 2), BOLD);
    EXPECT_EQ(flagsAt(p, s.find("it")), BOLD | ITALIC);

    EXPECT_TRUE(parse("2 * 3 * 4").runs.empty());
    EXPECT_TRUE(parse("snake_case_name").runs.empty());
    auto e = parse("\\*not italic\\*");
    EXPECT_EQ(flagsAt(e, 0), SYNTAX);  // the backslash
    EXPECT_EQ(flagsAt(e, 1), 0u);      // the escaped star is plain text
}

TEST(MarkdownText, links) {
    std::string s = "see [site](https://example.com) and www.example.org.";
    auto p = parse(s);
    ASSERT_EQ(p.links.size(), 2u);
    EXPECT_EQ(s.substr(p.links[0].start, p.links[0].end - p.links[0].start), "site");
    EXPECT_EQ(p.links[0].url, "https://example.com");
    EXPECT_EQ(flagsAt(p, s.find("site")), LINK);
    EXPECT_EQ(flagsAt(p, s.find("](")), SYNTAX);
    EXPECT_EQ(p.links[1].url, "https://www.example.org");
    EXPECT_EQ(s.substr(p.links[1].start, p.links[1].end - p.links[1].start), "www.example.org");
}

TEST(MarkdownText, blocks) {
    std::string s = "### Title\n- item\n- [x] done\n- [ ] todo\n2. two\n> quote\n---\nplain";
    auto p = parse(s);
    ASSERT_EQ(p.lines.size(), 8u);
    EXPECT_EQ(p.lines[0].kind, LineKind::HEADING);
    EXPECT_EQ(p.lines[0].headingLevel, 3);
    EXPECT_EQ(sub(s, p.lines[0].marker), "### ");
    EXPECT_EQ(p.lines[1].kind, LineKind::BULLET);
    EXPECT_EQ(sub(s, p.lines[1].content), "item");
    EXPECT_EQ(p.lines[2].kind, LineKind::TASK);
    EXPECT_TRUE(p.lines[2].checked);
    EXPECT_EQ(sub(s, p.lines[2].taskBox), "[x]");
    EXPECT_FALSE(p.lines[3].checked);
    EXPECT_EQ(p.lines[4].kind, LineKind::NUMBERED);
    EXPECT_EQ(p.lines[5].kind, LineKind::QUOTE);
    EXPECT_EQ(sub(s, p.lines[5].content), "quote");
    EXPECT_EQ(p.lines[6].kind, LineKind::RULE);
    EXPECT_EQ(p.lines[7].kind, LineKind::PLAIN);
    EXPECT_EQ(parse("#nospace").lines[0].kind, LineKind::PLAIN);
    EXPECT_EQ(parse("###### six").lines[0].headingLevel, 6);
}

TEST(MarkdownText, callouts) {
    std::string s = "> [!Warning]- Careful\n> body **b**\nafter";
    auto p = parse(s);
    ASSERT_EQ(p.blocks.size(), 1u);
    EXPECT_EQ(p.blocks[0].type, Block::Type::CALLOUT);
    EXPECT_EQ(p.blocks[0].info, "warning");
    EXPECT_EQ(p.blocks[0].firstLine, 0u);
    EXPECT_EQ(p.blocks[0].lastLine, 1u);
    EXPECT_EQ(p.lines[0].kind, LineKind::CALLOUT_START);
    EXPECT_EQ(sub(s, p.lines[0].calloutTag), "[!Warning]-");
    EXPECT_EQ(sub(s, p.lines[0].content), "Careful");
    EXPECT_EQ(p.lines[1].kind, LineKind::CALLOUT_BODY);
    EXPECT_EQ(flagsAt(p, s.find("b**")), BOLD);
    EXPECT_EQ(p.lines[2].kind, LineKind::PLAIN);
}

TEST(MarkdownText, codeBlocks) {
    std::string s = "```Python\nx = **1**\n```\n`a`";
    auto p = parse(s);
    ASSERT_EQ(p.blocks.size(), 1u);
    EXPECT_EQ(p.blocks[0].type, Block::Type::CODE);
    EXPECT_EQ(p.blocks[0].info, "python");
    EXPECT_TRUE(p.blocks[0].closed);
    EXPECT_EQ(p.lines[0].kind, LineKind::FENCE_OPEN);
    EXPECT_EQ(p.lines[1].kind, LineKind::CODE);
    EXPECT_EQ(p.lines[2].kind, LineKind::FENCE_CLOSE);
    EXPECT_EQ(flagsAt(p, s.find("**")), 0u);  // no inline parsing in code blocks
    EXPECT_EQ(flagsAt(p, s.rfind('a')), CODE);

    auto open = parse("~~~\ncode");
    ASSERT_EQ(open.blocks.size(), 1u);
    EXPECT_FALSE(open.blocks[0].closed);
    EXPECT_EQ(open.blocks[0].lastLine, 1u);
}

TEST(MarkdownText, rangesStayInsideText) {
    for (const char* raw: {"", "\n\n", "**", "> ", "- [", "```", "> [!x", "[a](", "==a", "\\", "$", "$$", "\\$",
                           "$$\n", "$a\\$", "$$a\\$$"}) {
        std::string s = raw;
        auto p = parse(s);
        for (const auto& r: p.runs) {
            EXPECT_LE(r.end, s.size());
            EXPECT_LT(r.start, r.end);
        }
        for (const auto& l: p.lines) {
            EXPECT_LE(l.range.end, s.size());
        }
        for (const auto& m: p.math) {
            EXPECT_LE(m.end, s.size());
            EXPECT_LT(m.body.start, m.body.end);
        }
    }
}

TEST(MarkdownText, inlineMath) {
    std::string s = "Euler $e^{i\\pi}+1=0$ and $$\\sum x$$.";
    auto p = parse(s);
    ASSERT_EQ(p.math.size(), 2u);
    EXPECT_EQ(sub(s, p.math[0].body), "e^{i\\pi}+1=0");
    EXPECT_FALSE(p.math[0].display);
    EXPECT_EQ(p.math[0].block, -1);
    EXPECT_EQ(s.substr(p.math[0].start, p.math[0].end - p.math[0].start), "$e^{i\\pi}+1=0$");
    EXPECT_EQ(sub(s, p.math[1].body), "\\sum x");
    EXPECT_TRUE(p.math[1].display);
    EXPECT_EQ(flagsAt(p, s.find('$')), MATH | SYNTAX);
    EXPECT_EQ(flagsAt(p, s.find('^')), MATH);
}

TEST(MarkdownText, notMath) {
    for (const char* raw: {"costs $5 and $6", "$ x$", "$x $", "\\$x$", "a $$ $$ b", "$x$5"}) {
        EXPECT_TRUE(parse(raw).math.empty()) << raw;
    }
    // An escaped dollar is literal text
    std::string s = "a \\$ b";
    auto p = parse(s);
    EXPECT_EQ(flagsAt(p, s.find('\\')), SYNTAX);
    EXPECT_EQ(flagsAt(p, s.find('$')), 0u);
}

TEST(MarkdownText, mathInsideEmphasis) {
    std::string s = "*a $x*y$ b*";
    auto p = parse(s);
    ASSERT_EQ(p.math.size(), 1u);
    EXPECT_EQ(sub(s, p.math[0].body), "x*y");
    EXPECT_TRUE(flagsAt(p, s.find('b')) & ITALIC);
    EXPECT_TRUE(flagsAt(p, s.find('x')) & MATH);
}

TEST(MarkdownText, escapedDollarInMath) {
    std::string s = "$a\\$b$";
    auto p = parse(s);
    ASSERT_EQ(p.math.size(), 1u);
    EXPECT_EQ(sub(s, p.math[0].body), "a\\$b");
}

TEST(MarkdownText, mathBlockOneLine) {
    std::string s = "text\n  $$\\int_0^1 x\\,dx$$  \nafter";
    auto p = parse(s);
    ASSERT_EQ(p.math.size(), 1u);
    ASSERT_EQ(p.blocks.size(), 1u);
    EXPECT_EQ(p.blocks[0].type, Block::Type::MATH);
    EXPECT_TRUE(p.blocks[0].closed);
    EXPECT_EQ(p.math[0].block, 0);
    EXPECT_TRUE(p.math[0].display);
    EXPECT_EQ(sub(s, p.math[0].body), "\\int_0^1 x\\,dx");
    EXPECT_EQ(p.lines[1].kind, LineKind::MATH);
    EXPECT_EQ(p.lines[2].kind, LineKind::PLAIN);
}

TEST(MarkdownText, mathBlockMultiLine) {
    std::string s = "$$\n\\begin{aligned} a&=b \\\\\n c&=d\\end{aligned}\n$$\n**x**";
    auto p = parse(s);
    ASSERT_EQ(p.math.size(), 1u);
    ASSERT_EQ(p.blocks.size(), 1u);
    EXPECT_EQ(p.blocks[0].firstLine, 0u);
    EXPECT_EQ(p.blocks[0].lastLine, 3u);
    EXPECT_EQ(sub(s, p.math[0].body), "\n\\begin{aligned} a&=b \\\\\n c&=d\\end{aligned}\n");
    for (size_t i = 0; i <= 3; i++) {
        EXPECT_EQ(p.lines[i].kind, LineKind::MATH);
    }
    // No inline parsing inside the block, but after it
    EXPECT_EQ(flagsAt(p, s.find('&')), MATH);
    EXPECT_TRUE(flagsAt(p, s.rfind('x')) & BOLD);
}

TEST(MarkdownText, unclosedMathBlock) {
    std::string s = "$$\na $x$ b";
    auto p = parse(s);
    EXPECT_TRUE(p.blocks.empty());
    ASSERT_EQ(p.math.size(), 1u);  // Only the inline formula
    EXPECT_EQ(sub(s, p.math[0].body), "x");
    // Something after the closing $$: not a block
    EXPECT_TRUE(parse("$$\na\n$$ b").blocks.empty());
}

TEST(MarkdownText, videoEmbed) {
    std::string s = "see ![a clip](clips/a.mp4) here";
    auto p = parse(s);
    ASSERT_EQ(p.embeds.size(), 1u);
    const auto& e = p.embeds[0];
    EXPECT_EQ(s.substr(e.start, e.end - e.start), "![a clip](clips/a.mp4)");
    EXPECT_EQ(e.path, "clips/a.mp4");
    EXPECT_EQ(e.alt, "a clip");
    EXPECT_EQ(e.width, 0);
    EXPECT_TRUE(flagsAt(p, s.find("![")) & EMBED);
    EXPECT_FALSE(flagsAt(p, s.find("here")) & EMBED);
    EXPECT_TRUE(p.links.empty());
}

TEST(MarkdownText, videoEmbedWidthAndAngleBrackets) {
    auto p = parse("![demo|320](<my clip.MOV>)");
    ASSERT_EQ(p.embeds.size(), 1u);
    EXPECT_EQ(p.embeds[0].path, "my clip.MOV");
    EXPECT_EQ(p.embeds[0].alt, "demo");
    EXPECT_EQ(p.embeds[0].width, 320);
}

TEST(MarkdownText, imageEmbedIsNotVideo) {
    auto p = parse("![pic](a.png)");
    EXPECT_TRUE(p.embeds.empty());
    EXPECT_EQ(p.links.size(), 1u);  // Still parsed as "!" + a link, as before
}
