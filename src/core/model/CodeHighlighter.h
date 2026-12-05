/*
 * Xournal++
 *
 * Syntax highlighting of Markdown code blocks, using GtkSourceView when available.
 *
 * @license GNU GPLv2 or later
 */

#pragma once

#include <cstddef>   // for size_t
#include <optional>  // for optional
#include <string>    // for string
#include <utility>  // for pair
#include <vector>   // for vector

namespace xoj::markdown {

struct HlSpan {
    size_t start;  ///< Byte offsets in the highlighted code
    size_t end;
    bool hasForeground = false;
    double r = 0, g = 0, b = 0;
    bool bold = false;
    bool italic = false;
};

/**
 * Highlight `code` written in `language` (a GtkSourceView language id or a common alias like "py", "js", "c++"),
 * with the given GtkSourceView style scheme. Results are cached. Thread safe.
 * Returns no span if the language is unknown or GtkSourceView is not available.
 */
std::vector<HlSpan> highlight(const std::string& language, const std::string& code, const std::string& scheme);

/// Resolves aliases ("py" -> "python3"...). Returns an empty string for an unknown language.
std::string resolveLanguage(const std::string& language);

/// Display name of a language id (e.g. "Python 3"), or the id itself
std::string languageName(const std::string& language);

/// All known languages as (id, display name), sorted by display name. Excludes hidden languages.
std::vector<std::pair<std::string, std::string>> availableLanguages();

/// All style scheme ids
std::vector<std::string> availableSchemes();

struct RgbColor {
    double r = 0, g = 0, b = 0;
};

/// Base colours of a style scheme (its "text" style). Unset when the scheme does not define them (e.g. "classic")
struct SchemeColors {
    std::optional<RgbColor> foreground;
    std::optional<RgbColor> background;
};

/// Cached. Thread safe.
SchemeColors schemeColors(const std::string& scheme);

}  // namespace xoj::markdown
