#include "CodeHighlighter.h"

#include <algorithm>  // for sort
#include <cstring>    // for strlen
#include <list>       // for list
#include <mutex>      // for mutex, lock_guard
#include <unordered_map>

#include "config-features.h"  // for ENABLE_GTK_SOURCEVIEW

#ifdef ENABLE_GTK_SOURCEVIEW
#include <gtksourceview/gtksource.h>

#include "util/raii/CStringWrapper.h"
#include "util/raii/GObjectSPtr.h"
#endif

namespace xoj::markdown {

namespace {
/// GtkSourceView is not thread safe: all its uses are serialized (rendering also happens in jobs)
std::mutex& gtkSourceMutex() {
    static std::mutex m;
    return m;
}

constexpr size_t CACHE_SIZE = 256;

struct Cache {
    std::list<std::pair<std::string, std::vector<HlSpan>>> entries;  // Most recently used first
    std::unordered_map<std::string, decltype(entries)::iterator> index;
};

Cache& cache() {
    static Cache c;
    return c;
}

#ifdef ENABLE_GTK_SOURCEVIEW
std::string resolveLocked(const std::string& language) {
    if (language.empty()) {
        return {};
    }
    static const std::unordered_map<std::string, std::string> aliases = {
            {"py", "python3"},      {"python", "python3"},  {"js", "js"},         {"javascript", "js"},
            {"ts", "typescript"},   {"c++", "cpp"},         {"cc", "cpp"},        {"hpp", "cpp"},
            {"h", "c"},             {"cs", "c-sharp"},      {"csharp", "c-sharp"}, {"sh", "sh"},
            {"bash", "sh"},         {"shell", "sh"},        {"zsh", "sh"},        {"ps1", "powershell"},
            {"rs", "rust"},         {"rb", "ruby"},         {"kt", "kotlin"},     {"yml", "yaml"},
            {"md", "markdown"},     {"tex", "latex"},       {"html", "html"},     {"xml", "xml"},
            {"golang", "go"},       {"objc", "objc"},       {"gdscript", "gdscript"},
    };
    auto* lm = gtk_source_language_manager_get_default();
    std::string id = language;
    if (auto it = aliases.find(language); it != aliases.end()) {
        id = it->second;
    }
    if (gtk_source_language_manager_get_language(lm, id.c_str())) {
        return id;
    }
    if (gtk_source_language_manager_get_language(lm, language.c_str())) {
        return language;
    }
    return {};
}
#endif
}  // namespace

std::string resolveLanguage(const std::string& language) {
#ifdef ENABLE_GTK_SOURCEVIEW
    std::lock_guard lock(gtkSourceMutex());
    return resolveLocked(language);
#else
    return {};
#endif
}

std::string languageName(const std::string& language) {
#ifdef ENABLE_GTK_SOURCEVIEW
    std::lock_guard lock(gtkSourceMutex());
    std::string id = resolveLocked(language);
    if (!id.empty()) {
        auto* lang = gtk_source_language_manager_get_language(gtk_source_language_manager_get_default(), id.c_str());
        if (const char* name = gtk_source_language_get_name(lang)) {
            return name;
        }
    }
#endif
    return language;
}

std::vector<std::pair<std::string, std::string>> availableLanguages() {
    std::vector<std::pair<std::string, std::string>> res;
#ifdef ENABLE_GTK_SOURCEVIEW
    std::lock_guard lock(gtkSourceMutex());
    auto* lm = gtk_source_language_manager_get_default();
    if (const gchar* const* ids = gtk_source_language_manager_get_language_ids(lm)) {
        for (; *ids; ids++) {
            auto* lang = gtk_source_language_manager_get_language(lm, *ids);
            if (gtk_source_language_get_hidden(lang)) {
                continue;
            }
            res.emplace_back(*ids, gtk_source_language_get_name(lang));
        }
    }
#endif
    std::sort(res.begin(), res.end(), [](const auto& a, const auto& b) { return a.second < b.second; });
    return res;
}

std::vector<std::string> availableSchemes() {
    std::vector<std::string> res;
#ifdef ENABLE_GTK_SOURCEVIEW
    std::lock_guard lock(gtkSourceMutex());
    auto* sm = gtk_source_style_scheme_manager_get_default();
    if (const gchar* const* ids = gtk_source_style_scheme_manager_get_scheme_ids(sm)) {
        for (; *ids; ids++) {
            res.emplace_back(*ids);
        }
    }
#endif
    return res;
}

SchemeColors schemeColors(const std::string& scheme) {
#ifdef ENABLE_GTK_SOURCEVIEW
    std::lock_guard lock(gtkSourceMutex());
    static std::unordered_map<std::string, SchemeColors> known;
    if (auto it = known.find(scheme); it != known.end()) {
        return it->second;
    }
    SchemeColors res;
    auto* sm = gtk_source_style_scheme_manager_get_default();
    if (auto* sch = gtk_source_style_scheme_manager_get_scheme(sm, scheme.c_str())) {
        if (auto* style = gtk_source_style_scheme_get_style(sch, "text")) {  // Owned by the scheme
            auto read = [style](const char* prop, const char* setProp) -> std::optional<RgbColor> {
                gchar* value = nullptr;
                gboolean set = false;
                g_object_get(style, prop, &value, setProp, &set, nullptr);
                auto owned = xoj::util::OwnedCString::assumeOwnership(value);
                GdkRGBA c;
                if (set && owned.get() && gdk_rgba_parse(&c, owned.get())) {
                    return RgbColor{c.red, c.green, c.blue};
                }
                return std::nullopt;
            };
            res.foreground = read("foreground", "foreground-set");
            res.background = read("background", "background-set");
        }
    }
    known.emplace(scheme, res);
    return res;
#else
    (void)scheme;
    return {};
#endif
}

std::vector<HlSpan> highlight(const std::string& language, const std::string& code, const std::string& scheme) {
#ifdef ENABLE_GTK_SOURCEVIEW
    if (code.empty() || language.empty()) {
        return {};
    }
    std::lock_guard lock(gtkSourceMutex());
    std::string key = language + '\x1f' + scheme + '\x1f' + code;
    auto& c = cache();
    if (auto it = c.index.find(key); it != c.index.end()) {
        c.entries.splice(c.entries.begin(), c.entries, it->second);
        return it->second->second;
    }

    std::vector<HlSpan> spans;
    std::string id = resolveLocked(language);
    if (!id.empty()) {
        auto* lang = gtk_source_language_manager_get_language(gtk_source_language_manager_get_default(), id.c_str());
        auto* sm = gtk_source_style_scheme_manager_get_default();
        auto* style = gtk_source_style_scheme_manager_get_scheme(sm, scheme.c_str());
        if (!style) {
            style = gtk_source_style_scheme_manager_get_scheme(sm, "classic");
        }
        xoj::util::GObjectSPtr<GtkSourceBuffer> bufPtr(gtk_source_buffer_new_with_language(lang), xoj::util::adopt);
        GtkSourceBuffer* buf = bufPtr.get();
        if (style) {
            gtk_source_buffer_set_style_scheme(buf, style);
        }
        auto* tb = GTK_TEXT_BUFFER(buf);
        gtk_text_buffer_set_text(tb, code.c_str(), static_cast<int>(code.size()));
        GtkTextIter start;
        GtkTextIter end;
        gtk_text_buffer_get_bounds(tb, &start, &end);
        gtk_source_buffer_ensure_highlight(buf, &start, &end);

        GtkTextIter it = start;
        while (!gtk_text_iter_is_end(&it)) {
            GtkTextIter next = it;
            if (!gtk_text_iter_forward_to_tag_toggle(&next, nullptr)) {
                gtk_text_buffer_get_end_iter(tb, &next);
            }
            HlSpan span{};
            bool any = false;
            GSList* tags = gtk_text_iter_get_tags(&it);
            for (GSList* l = tags; l; l = l->next) {  // Later tags have higher priority
                GdkRGBA* fg = nullptr;
                gboolean fgSet = false;
                gboolean weightSet = false;
                gboolean styleSet = false;
                int weight = 0;
                PangoStyle pstyle = PANGO_STYLE_NORMAL;
                g_object_get(l->data, "foreground-rgba", &fg, "foreground-set", &fgSet, "weight", &weight,
                             "weight-set", &weightSet, "style", &pstyle, "style-set", &styleSet, nullptr);
                if (fgSet && fg) {
                    span.hasForeground = true;
                    span.r = fg->red;
                    span.g = fg->green;
                    span.b = fg->blue;
                    any = true;
                }
                if (fg) {
                    gdk_rgba_free(fg);
                }
                if (weightSet) {
                    span.bold = weight >= PANGO_WEIGHT_BOLD;
                    any = true;
                }
                if (styleSet) {
                    span.italic = pstyle != PANGO_STYLE_NORMAL;
                    any = true;
                }
            }
            g_slist_free(tags);
            if (any) {
                // Byte offsets: GtkTextIter offsets are in characters
                GtkTextIter s0 = start;
                auto before = xoj::util::OwnedCString::assumeOwnership(gtk_text_buffer_get_text(tb, &s0, &it, true));
                auto inside = xoj::util::OwnedCString::assumeOwnership(gtk_text_buffer_get_text(tb, &it, &next, true));
                span.start = strlen(before.get());
                span.end = span.start + strlen(inside.get());
                spans.push_back(span);
            }
            it = next;
        }
    }

    c.entries.emplace_front(key, spans);
    c.index[key] = c.entries.begin();
    if (c.entries.size() > CACHE_SIZE) {
        c.index.erase(c.entries.back().first);
        c.entries.pop_back();
    }
    return spans;
#else
    (void)language;
    (void)code;
    (void)scheme;
    return {};
#endif
}

}  // namespace xoj::markdown
