/*
 * Xournal++
 *
 * Dialog to remap keyboard shortcuts
 *
 * @license GNU GPLv2 or later
 */

#pragma once

#include <map>     // for map
#include <string>  // for string

#include <gtk/gtk.h>

#include "util/raii/GObjectSPtr.h"
#include "util/raii/GtkWindowUPtr.h"

class Control;
class ShortcutManager;

namespace xoj::popup {
class ShortcutsDialog {
public:
    ShortcutsDialog(Control* control, ShortcutManager* shortcuts);
    ~ShortcutsDialog();

public:
    inline GtkWindow* getWindow() const { return window.get(); }

private:
    void populate(Control* control);
    void addMenuItems(GMenuModel* model, GtkTreeIter* group, const std::string& prefix);
    void addRow(GtkTreeIter* group, const std::string& label, const std::string& action);

    /// Recompute the shortcut columns of every row
    void refreshAll();
    void refreshRow(GtkTreeIter* it);

    /// @return the action of the row designated by a path of the filter model ("" for group rows)
    std::string actionFromFilterPath(const char* path) const;
    std::string labelOf(const std::string& action) const;

    void onAccelEdited(const char* path, guint key, GdkModifierType mods);
    void assign(const std::string& action, const std::string& accel);
    void onResetSelected();
    void onResetAll();

    static gboolean isRowVisible(GtkTreeModel* model, GtkTreeIter* it, ShortcutsDialog* self);
    bool rowMatches(GtkTreeModel* model, GtkTreeIter* it) const;

private:
    xoj::util::GtkWindowUPtr window;
    ShortcutManager* shortcuts;

    xoj::util::GObjectSPtr<GtkTreeStore> store;
    xoj::util::GObjectSPtr<GtkTreeModel> filter;
    GtkTreeView* treeView = nullptr;
    GtkWidget* searchEntry = nullptr;

    /// Display label of each listed action
    std::map<std::string, std::string> labels;
};
};  // namespace xoj::popup
