/*
 * Xournal++
 *
 * Keeps track of the user's keyboard shortcut remappings
 *
 * @license GNU GPLv2 or later
 */

#pragma once

#include <map>     // for map
#include <string>  // for string
#include <vector>  // for vector

#include <gtk/gtk.h>  // for GtkApplication

/**
 * @brief Manages the keyboard shortcuts (accelerators) of the application's actions.
 *
 * The default shortcuts (from mainmenubar.xml, ActionProperties.h and plugins) are registered in the GtkApplication
 * before init() is called. init() takes a snapshot of those defaults and applies the user's overrides, which are stored
 * in the config file shortcuts.ini (only the differences to the defaults are stored).
 *
 * Actions are identified by their detailed action name, e.g. "win.save" or "win.select-tool(uint64 1)".
 * Accelerators are stored in the normalized form returned by gtk_accelerator_name().
 */
class ShortcutManager final {
public:
    explicit ShortcutManager(GtkApplication* app);
    ~ShortcutManager();

    /// Snapshot the default shortcuts and load + apply the user's overrides
    void init();

    std::vector<std::string> getCurrent(const std::string& action) const;
    std::vector<std::string> getDefault(const std::string& action) const;
    bool isModified(const std::string& action) const;

    /// Set the shortcuts of an action (an empty list disables all shortcuts of the action) and save
    void set(const std::string& action, const std::vector<std::string>& accels);
    void reset(const std::string& action);
    void resetAll();

    /// Detailed names of the actions currently triggered by the accelerator
    std::vector<std::string> findActionsUsing(const std::string& accel) const;

    /// Detailed names of the actions that currently have at least one shortcut
    std::vector<std::string> listActionsWithShortcuts() const;

    /// @return the normalized accelerator name, or "" if the accelerator is invalid
    static std::string normalize(const std::string& accel);
    /// @return a human-readable label, e.g. "Ctrl+Shift+S"
    static std::string toLabel(const std::string& accel);

private:
    void apply(const std::string& action, const std::vector<std::string>& accels) const;
    void load();
    void save() const;

private:
    GtkApplication* app;
    std::map<std::string, std::vector<std::string>> defaults;
    std::map<std::string, std::vector<std::string>> overrides;
};
