#include "ShortcutManager.h"

#include <memory>       // for unique_ptr
#include <string_view>  // for string_view

#include "util/PathUtil.h"             // for getConfigFile, toGFilename
#include "util/StringUtils.h"          // for char_cast
#include "util/raii/CStringWrapper.h"  // for OwnedCString
#include "util/raii/GLibGuards.h"      // for GStrvGuard, GErrorGuard

constexpr auto SHORTCUTS_FILE = "shortcuts.ini";
constexpr auto GROUP = "Shortcuts";
constexpr char SEPARATOR = ';';

namespace {
struct KeyFileDeleter {
    void operator()(GKeyFile* f) const { g_key_file_free(f); }
};
using KeyFilePtr = std::unique_ptr<GKeyFile, KeyFileDeleter>;

std::vector<std::string> toVector(gchar** strv) {
    std::vector<std::string> res;
    for (auto** s = strv; s && *s; ++s) {
        res.emplace_back(*s);
    }
    return res;
}

/// GKeyFile rejects key names containing '=', '[' or ']'
bool isValidKeyName(std::string_view key) { return !key.empty() && key.find_first_of("=[]\n") == std::string_view::npos; }

bool isValidDetailedName(const std::string& action) {
    // The out-parameters are not optional: GLib writes to them unconditionally on success.
    xoj::util::OwnedCString name;
    GVariant* target = nullptr;
    const bool ok = g_action_parse_detailed_name(action.c_str(), name.contentReplacer(), &target, nullptr);
    if (target) {
        g_variant_unref(target);
    }
    return ok;
}
}  // namespace

ShortcutManager::ShortcutManager(GtkApplication* app): app(app) {}
ShortcutManager::~ShortcutManager() = default;

void ShortcutManager::init() {
    defaults.clear();
    for (const auto& action: listActionsWithShortcuts()) {
        auto& d = defaults[action];
        for (const auto& a: getCurrent(action)) {
            if (auto n = normalize(a); !n.empty()) {
                d.push_back(std::move(n));
            }
        }
    }
    load();
    for (const auto& [action, accels]: overrides) {
        apply(action, accels);
    }
}

auto ShortcutManager::getCurrent(const std::string& action) const -> std::vector<std::string> {
    xoj::util::GStrvGuard accels(gtk_application_get_accels_for_action(app, action.c_str()));
    return toVector(accels.get());
}

auto ShortcutManager::getDefault(const std::string& action) const -> std::vector<std::string> {
    auto it = defaults.find(action);
    return it == defaults.end() ? std::vector<std::string>{} : it->second;
}

bool ShortcutManager::isModified(const std::string& action) const { return overrides.count(action) != 0; }

void ShortcutManager::set(const std::string& action, const std::vector<std::string>& accels) {
    std::vector<std::string> normalized;
    for (const auto& a: accels) {
        if (auto n = normalize(a); !n.empty()) {
            normalized.push_back(std::move(n));
        }
    }
    apply(action, normalized);
    if (normalized == getDefault(action)) {
        overrides.erase(action);
    } else {
        overrides[action] = normalized;
    }
    save();
}

void ShortcutManager::reset(const std::string& action) { set(action, getDefault(action)); }

void ShortcutManager::resetAll() {
    for (const auto& [action, accels]: overrides) {
        apply(action, getDefault(action));
    }
    overrides.clear();
    save();
}

auto ShortcutManager::findActionsUsing(const std::string& accel) const -> std::vector<std::string> {
    auto n = normalize(accel);
    if (n.empty()) {
        return {};
    }
    xoj::util::GStrvGuard actions(gtk_application_get_actions_for_accel(app, n.c_str()));
    return toVector(actions.get());
}

auto ShortcutManager::listActionsWithShortcuts() const -> std::vector<std::string> {
    xoj::util::GStrvGuard actions(gtk_application_list_action_descriptions(app));
    return toVector(actions.get());
}

auto ShortcutManager::normalize(const std::string& accel) -> std::string {
    guint key = 0;
    GdkModifierType mods{};
    gtk_accelerator_parse(accel.c_str(), &key, &mods);
    if (key == 0 && mods == 0) {
        return {};
    }
    auto name = xoj::util::OwnedCString::assumeOwnership(gtk_accelerator_name(key, mods));
    return name ? std::string(name.get()) : std::string{};
}

auto ShortcutManager::toLabel(const std::string& accel) -> std::string {
    guint key = 0;
    GdkModifierType mods{};
    gtk_accelerator_parse(accel.c_str(), &key, &mods);
    if (key == 0 && mods == 0) {
        return {};
    }
    auto label = xoj::util::OwnedCString::assumeOwnership(gtk_accelerator_get_label(key, mods));
    return label ? std::string(label.get()) : std::string{};
}

void ShortcutManager::apply(const std::string& action, const std::vector<std::string>& accels) const {
    std::vector<const char*> cstrs;
    cstrs.reserve(accels.size() + 1);
    for (const auto& a: accels) {
        cstrs.push_back(a.c_str());
    }
    cstrs.push_back(nullptr);
    gtk_application_set_accels_for_action(app, action.c_str(), cstrs.data());
}

void ShortcutManager::load() {
    overrides.clear();
    auto path = Util::getConfigFile(SHORTCUTS_FILE);
    KeyFilePtr file(g_key_file_new());
    if (!g_key_file_load_from_file(file.get(), Util::toGFilename(path).c_str(), G_KEY_FILE_NONE, nullptr)) {
        return;  // No overrides yet
    }
    xoj::util::GStrvGuard keys(g_key_file_get_keys(file.get(), GROUP, nullptr, nullptr));
    for (const auto& action: toVector(keys.get())) {
        if (!isValidDetailedName(action)) {
            g_warning("shortcuts.ini: ignoring invalid action name \"%s\"", action.c_str());
            continue;
        }
        auto value =
                xoj::util::OwnedCString::assumeOwnership(g_key_file_get_string(file.get(), GROUP, action.c_str(), nullptr));
        std::vector<std::string> accels;
        std::string_view rest = value ? std::string_view(value) : std::string_view();
        while (!rest.empty()) {
            auto pos = rest.find(SEPARATOR);
            std::string piece(rest.substr(0, pos));
            rest = pos == std::string_view::npos ? std::string_view() : rest.substr(pos + 1);
            if (piece.empty()) {
                continue;
            }
            if (auto n = normalize(piece); !n.empty()) {
                accels.push_back(std::move(n));
            } else {
                g_warning("shortcuts.ini: ignoring invalid shortcut \"%s\" for action \"%s\"", piece.c_str(),
                          action.c_str());
            }
        }
        overrides[action] = std::move(accels);
    }
}

void ShortcutManager::save() const {
    KeyFilePtr file(g_key_file_new());
    g_key_file_set_comment(file.get(), nullptr, nullptr,
                           " Xournal++ keyboard shortcuts which differ from the defaults.\n"
                           " Format: <detailed action name>=<accelerator>;<accelerator>...\n"
                           " An empty value disables all shortcuts of the action.",
                           nullptr);
    for (const auto& [action, accels]: overrides) {
        if (!isValidKeyName(action)) {
            g_warning("Cannot save shortcut for action \"%s\"", action.c_str());
            continue;
        }
        std::string value;
        for (const auto& a: accels) {
            if (!value.empty()) {
                value += SEPARATOR;
            }
            value += a;
        }
        g_key_file_set_string(file.get(), GROUP, action.c_str(), value.c_str());
    }
    xoj::util::GErrorGuard err;
    auto path = Util::getConfigFile(SHORTCUTS_FILE);
    if (!g_key_file_save_to_file(file.get(), Util::toGFilename(path).c_str(), xoj::util::out_ptr(err))) {
        g_warning("Could not save keyboard shortcuts to %s: %s", char_cast(path.u8string().c_str()),
                  err ? err->message : "");
    }
}
