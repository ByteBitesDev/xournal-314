#include "ShortcutsDialog.h"

#include <algorithm>    // for remove, remove_if
#include <string_view>  // for string_view
#include <vector>       // for vector

#include "control/Control.h"
#include "control/actions/ActionDatabase.h"
#include "control/shortcuts/ShortcutManager.h"
#include "enums/Action.enum.h"
#include "gui/MainWindow.h"
#include "util/XojMsgBox.h"
#include "util/gtk4_helper.h"
#include "util/i18n.h"
#include "util/raii/CStringWrapper.h"
#include "util/raii/GVariantSPtr.h"
#include "util/safe_casts.h"  // for to_underlying

using namespace xoj::popup;

namespace {
enum Column {
    COL_LABEL,     ///< Display label of the action, or of the group
    COL_ACTION,    ///< Detailed action name ("" for group rows)
    COL_KEY,       ///< Key of the primary shortcut
    COL_MODS,      ///< Modifiers of the primary shortcut
    COL_WEIGHT,    ///< Bold if the shortcuts differ from the defaults
    COL_EXTRA,     ///< Additional shortcuts
    COL_IS_ACTION, ///< false for group rows
    N_COLUMNS
};

/// Actions of dynamically generated menu entries which make no sense to bind
bool isIgnoredAction(std::string_view action) {
    for (std::string_view prefix: {"win.open-file-at", "win.remove-file-at", "always-disabled-action"}) {
        if (action.substr(0, prefix.size()) == prefix) {
            return true;
        }
    }
    return false;
}

/// Remove the mnemonic underscores ("_File" -> "File", "a__b" -> "a_b")
std::string stripMnemonic(std::string_view label) {
    std::string res;
    for (size_t i = 0; i < label.size(); ++i) {
        if (label[i] == '_') {
            if (i + 1 < label.size() && label[i + 1] == '_') {
                res += '_';
                ++i;
            }
            continue;
        }
        res += label[i];
    }
    return res;
}

std::string getStringAttribute(GMenuModel* model, int n, const char* attribute) {
    xoj::util::GVariantSPtr v(g_menu_model_get_item_attribute_value(model, n, attribute, G_VARIANT_TYPE_STRING),
                              xoj::util::adopt);
    return v ? std::string(g_variant_get_string(v.get(), nullptr)) : std::string();
}

std::string casefold(const std::string& s) {
    auto f = xoj::util::OwnedCString::assumeOwnership(g_utf8_casefold(s.c_str(), -1));
    return f ? std::string(f.get()) : s;
}
}  // namespace

ShortcutsDialog::ShortcutsDialog(Control* control, ShortcutManager* shortcuts): shortcuts(shortcuts) {
    window.reset(GTK_WINDOW(gtk_window_new(GTK_WINDOW_TOPLEVEL)));
    gtk_window_set_title(window.get(), _("Keyboard Shortcuts"));
    gtk_window_set_default_size(window.get(), 640, 600);

    store.reset(gtk_tree_store_new(N_COLUMNS, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_UINT, GDK_TYPE_MODIFIER_TYPE,
                                   G_TYPE_INT, G_TYPE_STRING, G_TYPE_BOOLEAN),
                xoj::util::adopt);
    populate(control);
    refreshAll();

    filter.reset(gtk_tree_model_filter_new(GTK_TREE_MODEL(store.get()), nullptr), xoj::util::adopt);
    gtk_tree_model_filter_set_visible_func(GTK_TREE_MODEL_FILTER(filter.get()),
                                           reinterpret_cast<GtkTreeModelFilterVisibleFunc>(isRowVisible), this,
                                           nullptr);

    GtkWidget* vbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    g_object_set(vbox, "margin", 10, nullptr);
    gtk_container_add(GTK_CONTAINER(window.get()), vbox);

    GtkWidget* hint = gtk_label_new(_("Double-click a shortcut and press the new key combination. "
                                      "Press Backspace to remove the shortcut, Escape to cancel."));
    gtk_label_set_wrap(GTK_LABEL(hint), true);
    gtk_label_set_xalign(GTK_LABEL(hint), 0.0f);
    gtk_box_append(GTK_BOX(vbox), hint);

    searchEntry = gtk_search_entry_new();
    gtk_box_append(GTK_BOX(vbox), searchEntry);
    g_signal_connect(searchEntry, "search-changed", G_CALLBACK(+[](GtkSearchEntry*, ShortcutsDialog* self) {
                         gtk_tree_model_filter_refilter(GTK_TREE_MODEL_FILTER(self->filter.get()));
                         gtk_tree_view_expand_all(self->treeView);
                     }),
                     this);

    treeView = GTK_TREE_VIEW(gtk_tree_view_new_with_model(filter.get()));
    gtk_tree_view_set_search_column(treeView, COL_LABEL);

    auto* labelRenderer = gtk_cell_renderer_text_new();
    auto* labelColumn = gtk_tree_view_column_new_with_attributes(_("Action"), labelRenderer, "text", COL_LABEL,
                                                                 "weight", COL_WEIGHT, nullptr);
    gtk_tree_view_column_set_expand(labelColumn, true);
    gtk_tree_view_column_set_resizable(labelColumn, true);
    gtk_tree_view_append_column(treeView, labelColumn);

    auto* accelRenderer = gtk_cell_renderer_accel_new();
    g_object_set(accelRenderer, "accel-mode", GTK_CELL_RENDERER_ACCEL_MODE_OTHER, nullptr);
    auto* accelColumn = gtk_tree_view_column_new_with_attributes(
            _("Shortcut"), accelRenderer, "accel-key", COL_KEY, "accel-mods", COL_MODS, "weight", COL_WEIGHT,
            "visible", COL_IS_ACTION, "editable", COL_IS_ACTION, nullptr);
    gtk_tree_view_column_set_resizable(accelColumn, true);
    gtk_tree_view_append_column(treeView, accelColumn);
    g_signal_connect(accelRenderer, "accel-edited",
                     G_CALLBACK(+[](GtkCellRendererAccel*, const char* path, guint key, GdkModifierType mods, guint,
                                    ShortcutsDialog* self) { self->onAccelEdited(path, key, mods); }),
                     this);
    g_signal_connect(accelRenderer, "accel-cleared",
                     G_CALLBACK(+[](GtkCellRendererAccel*, const char* path, ShortcutsDialog* self) {
                         if (auto action = self->actionFromFilterPath(path); !action.empty()) {
                             self->shortcuts->set(action, {});
                             self->refreshAll();
                         }
                     }),
                     this);

    auto* extraRenderer = gtk_cell_renderer_text_new();
    auto* extraColumn = gtk_tree_view_column_new_with_attributes(_("Also"), extraRenderer, "text", COL_EXTRA,
                                                                 "weight", COL_WEIGHT, nullptr);
    gtk_tree_view_append_column(treeView, extraColumn);

    GtkWidget* scroll = gtk_scrolled_window_new();
    gtk_widget_set_vexpand(scroll, true);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), GTK_WIDGET(treeView));
    gtk_box_append(GTK_BOX(vbox), scroll);

    GtkWidget* buttons = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_box_append(GTK_BOX(vbox), buttons);

    GtkWidget* btResetSelected = gtk_button_new_with_mnemonic(_("_Reset selected"));
    gtk_box_append(GTK_BOX(buttons), btResetSelected);
    g_signal_connect_swapped(btResetSelected, "clicked",
                             G_CALLBACK(+[](ShortcutsDialog* self) { self->onResetSelected(); }), this);

    GtkWidget* btResetAll = gtk_button_new_with_mnemonic(_("Reset _all"));
    gtk_box_append(GTK_BOX(buttons), btResetAll);
    g_signal_connect_swapped(btResetAll, "clicked", G_CALLBACK(+[](ShortcutsDialog* self) { self->onResetAll(); }),
                             this);

    GtkWidget* btClose = gtk_button_new_with_mnemonic(_("_Close"));
    gtk_widget_set_hexpand(btClose, true);
    gtk_widget_set_halign(btClose, GTK_ALIGN_END);
    gtk_box_append(GTK_BOX(buttons), btClose);
    g_signal_connect_swapped(btClose, "clicked", G_CALLBACK(gtk_window_close), window.get());

    gtk_tree_view_expand_all(treeView);
    gtk_widget_show_all(vbox);
    gtk_widget_grab_focus(searchEntry);
}

ShortcutsDialog::~ShortcutsDialog() = default;

void ShortcutsDialog::populate(Control* control) {
    GMenuModel* menu = control->getWindow()->getMenuModel();

    // One group per top-level menu
    int n = g_menu_model_get_n_items(menu);
    for (int i = 0; i < n; ++i) {
        xoj::util::GObjectSPtr<GMenuModel> sub(g_menu_model_get_item_link(menu, i, G_MENU_LINK_SUBMENU),
                                               xoj::util::adopt);
        if (!sub) {
            continue;
        }
        GtkTreeIter group;
        gtk_tree_store_append(store.get(), &group, nullptr);
        gtk_tree_store_set(store.get(), &group, COL_LABEL, stripMnemonic(getStringAttribute(menu, i, "label")).c_str(),
                           COL_ACTION, "", COL_IS_ACTION, false, -1);
        addMenuItems(sub.get(), &group, "");
        if (!gtk_tree_model_iter_has_child(GTK_TREE_MODEL(store.get()), &group)) {
            gtk_tree_store_remove(store.get(), &group);
        }
    }

    // Everything else: actions without parameter and actions with a shortcut which are not in the menu
    GtkTreeIter other;
    gtk_tree_store_append(store.get(), &other, nullptr);
    gtk_tree_store_set(store.get(), &other, COL_LABEL, _("Other"), COL_ACTION, "", COL_IS_ACTION, false, -1);

    GActionMap* winActions = G_ACTION_MAP(control->getGtkWindow());
    auto* db = control->getActionDatabase();
    for (size_t i = 0; i < xoj::to_underlying(Action::ENUMERATOR_COUNT); ++i) {
        auto a = static_cast<Action>(i);
        GAction* ga = G_ACTION(db->getAction(a).get());
        if (!ga || g_action_get_parameter_type(ga)) {
            continue;
        }
        if (const GVariantType* stateType = g_action_get_state_type(ga);
            stateType && !g_variant_type_equal(stateType, G_VARIANT_TYPE_BOOLEAN)) {
            continue;  // Cannot be activated without parameter
        }
        std::string name = Action_toString(a);
        std::string detailed = (g_action_map_lookup_action(winActions, name.c_str()) == ga ? "win." : "app.") + name;
        if (labels.find(detailed) == labels.end()) {
            addRow(&other, name, detailed);
        }
    }
    for (const auto& action: shortcuts->listActionsWithShortcuts()) {
        if (labels.find(action) == labels.end() && !isIgnoredAction(action)) {
            addRow(&other, action, action);
        }
    }
    if (!gtk_tree_model_iter_has_child(GTK_TREE_MODEL(store.get()), &other)) {
        gtk_tree_store_remove(store.get(), &other);
    }
}

void ShortcutsDialog::addMenuItems(GMenuModel* model, GtkTreeIter* group, const std::string& prefix) {
    int n = g_menu_model_get_n_items(model);
    for (int i = 0; i < n; ++i) {
        std::string label = stripMnemonic(getStringAttribute(model, i, "label"));

        if (xoj::util::GObjectSPtr<GMenuModel> section(g_menu_model_get_item_link(model, i, G_MENU_LINK_SECTION),
                                                       xoj::util::adopt);
            section) {
            addMenuItems(section.get(), group, prefix);
        }
        if (xoj::util::GObjectSPtr<GMenuModel> sub(g_menu_model_get_item_link(model, i, G_MENU_LINK_SUBMENU),
                                                   xoj::util::adopt);
            sub) {
            addMenuItems(sub.get(), group, prefix + label + " › ");
        }

        std::string action = getStringAttribute(model, i, "action");
        if (action.empty()) {
            continue;
        }
        xoj::util::GVariantSPtr target(g_menu_model_get_item_attribute_value(model, i, "target", nullptr),
                                       xoj::util::adopt);
        auto detailed =
                xoj::util::OwnedCString::assumeOwnership(g_action_print_detailed_name(action.c_str(), target.get()));
        std::string detailedName = detailed.get();
        if (isIgnoredAction(detailedName) || labels.find(detailedName) != labels.end()) {
            continue;
        }
        addRow(group, prefix + label, detailedName);
    }
}

void ShortcutsDialog::addRow(GtkTreeIter* group, const std::string& label, const std::string& action) {
    labels[action] = label;
    GtkTreeIter it;
    gtk_tree_store_append(store.get(), &it, group);
    gtk_tree_store_set(store.get(), &it, COL_LABEL, label.c_str(), COL_ACTION, action.c_str(), COL_IS_ACTION, true,
                       -1);
}

void ShortcutsDialog::refreshAll() {
    auto* model = GTK_TREE_MODEL(store.get());
    GtkTreeIter group;
    for (bool g = gtk_tree_model_get_iter_first(model, &group); g; g = gtk_tree_model_iter_next(model, &group)) {
        GtkTreeIter it;
        for (bool c = gtk_tree_model_iter_children(model, &it, &group); c; c = gtk_tree_model_iter_next(model, &it)) {
            refreshRow(&it);
        }
    }
}

void ShortcutsDialog::refreshRow(GtkTreeIter* it) {
    gchar* actionC = nullptr;
    gtk_tree_model_get(GTK_TREE_MODEL(store.get()), it, COL_ACTION, &actionC, -1);
    auto actionOwned = xoj::util::OwnedCString::assumeOwnership(actionC);
    std::string action = actionOwned ? actionOwned.get() : "";

    auto accels = shortcuts->getCurrent(action);
    guint key = 0;
    GdkModifierType mods{};
    std::string extra;
    for (size_t i = 0; i < accels.size(); ++i) {
        if (i == 0) {
            gtk_accelerator_parse(accels[i].c_str(), &key, &mods);
        } else {
            if (!extra.empty()) {
                extra += ", ";
            }
            extra += ShortcutManager::toLabel(accels[i]);
        }
    }
    gtk_tree_store_set(store.get(), it, COL_KEY, key, COL_MODS, mods, COL_EXTRA, extra.c_str(), COL_WEIGHT,
                       shortcuts->isModified(action) ? PANGO_WEIGHT_BOLD : PANGO_WEIGHT_NORMAL, -1);
}

std::string ShortcutsDialog::actionFromFilterPath(const char* path) const {
    GtkTreeIter fit;
    if (!gtk_tree_model_get_iter_from_string(filter.get(), &fit, path)) {
        return {};
    }
    gchar* action = nullptr;
    gtk_tree_model_get(filter.get(), &fit, COL_ACTION, &action, -1);
    auto owned = xoj::util::OwnedCString::assumeOwnership(action);
    return owned ? std::string(owned.get()) : std::string();
}

std::string ShortcutsDialog::labelOf(const std::string& action) const {
    auto it = labels.find(action);
    return it == labels.end() ? action : it->second;
}

void ShortcutsDialog::onAccelEdited(const char* path, guint key, GdkModifierType mods) {
    std::string action = actionFromFilterPath(path);
    if (action.empty()) {
        return;
    }
    auto name = xoj::util::OwnedCString::assumeOwnership(gtk_accelerator_name(key, mods));
    std::string accel = ShortcutManager::normalize(name ? name.get() : "");
    if (accel.empty()) {
        return;
    }

    auto users = shortcuts->findActionsUsing(accel);
    users.erase(std::remove(users.begin(), users.end(), action), users.end());
    if (users.empty()) {
        assign(action, accel);
        return;
    }

    std::string names;
    for (const auto& u: users) {
        if (!names.empty()) {
            names += ", ";
        }
        names += "\"" + labelOf(u) + "\"";
    }
    enum { REASSIGN = 1, CANCEL };
    XojMsgBox::askQuestion(
            getWindow(), FS(_F("{1} is already used by {2}.") % ShortcutManager::toLabel(accel) % names),
            FS(_F("Reassign it to \"{1}\"? It will be removed from the other action.") % labelOf(action)),
            {{_("Reassign"), REASSIGN}, {_("Cancel"), CANCEL}},
            [self = this, action, accel, users](int response) {
                if (response != REASSIGN) {
                    return;
                }
                for (const auto& u: users) {
                    auto accels = self->shortcuts->getCurrent(u);
                    accels.erase(std::remove_if(accels.begin(), accels.end(),
                                                [&](const std::string& a) {
                                                    return ShortcutManager::normalize(a) == accel;
                                                }),
                                 accels.end());
                    self->shortcuts->set(u, accels);
                }
                self->assign(action, accel);
            });
}

void ShortcutsDialog::assign(const std::string& action, const std::string& accel) {
    shortcuts->set(action, {accel});
    refreshAll();
}

void ShortcutsDialog::onResetAll() {
    enum { RESET = 1, CANCEL };
    XojMsgBox::askQuestion(getWindow(), _("Reset all keyboard shortcuts to their defaults?"), std::string(),
                           {{_("Reset all"), RESET}, {_("Cancel"), CANCEL}}, [self = this](int response) {
                               if (response == RESET) {
                                   self->shortcuts->resetAll();
                                   self->refreshAll();
                               }
                           });
}

void ShortcutsDialog::onResetSelected() {
    GtkTreeModel* model = nullptr;
    GtkTreeIter fit;
    if (!gtk_tree_selection_get_selected(gtk_tree_view_get_selection(treeView), &model, &fit)) {
        return;
    }
    gchar* action = nullptr;
    gtk_tree_model_get(model, &fit, COL_ACTION, &action, -1);
    auto owned = xoj::util::OwnedCString::assumeOwnership(action);
    if (owned && *owned.get() != '\0') {
        shortcuts->reset(owned.get());
        refreshAll();
    }
}

gboolean ShortcutsDialog::isRowVisible(GtkTreeModel* model, GtkTreeIter* it, ShortcutsDialog* self) {
    gboolean isAction = false;
    gtk_tree_model_get(model, it, COL_IS_ACTION, &isAction, -1);
    if (isAction) {
        return self->rowMatches(model, it);
    }
    GtkTreeIter child;
    for (bool c = gtk_tree_model_iter_children(model, &child, it); c; c = gtk_tree_model_iter_next(model, &child)) {
        if (self->rowMatches(model, &child)) {
            return true;
        }
    }
    return false;
}

bool ShortcutsDialog::rowMatches(GtkTreeModel* model, GtkTreeIter* it) const {
    const char* query = searchEntry ? gtk_editable_get_text(GTK_EDITABLE(searchEntry)) : nullptr;
    if (!query || *query == '\0') {
        return true;
    }
    gchar* labelC = nullptr;
    gchar* actionC = nullptr;
    gtk_tree_model_get(model, it, COL_LABEL, &labelC, COL_ACTION, &actionC, -1);
    auto label = xoj::util::OwnedCString::assumeOwnership(labelC);
    auto action = xoj::util::OwnedCString::assumeOwnership(actionC);

    std::string haystack = label ? label.get() : "";
    if (action) {
        for (const auto& a: shortcuts->getCurrent(action.get())) {
            haystack += ' ';
            haystack += ShortcutManager::toLabel(a);
        }
    }
    return casefold(haystack).find(casefold(query)) != std::string::npos;
}
