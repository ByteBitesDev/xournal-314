#include "Menubar.h"

#include <algorithm>  // for find
#include <map>        // for map
#include <string>     // for string
#include <vector>     // for vector

#include "control/Control.h"
#include "gui/GladeSearchpath.h"
#include "gui/MainWindow.h"
#include "util/Assert.h"
#include "util/XojMsgBox.h"
#include "util/i18n.h"
#include "util/raii/CStringWrapper.h"
#include "util/raii/GLibGuards.h"
#include "util/raii/GVariantSPtr.h"

#include "PageTypeSubmenu.h"
#include "PluginsSubmenu.h"
#include "RecentDocumentsSubmenu.h"
#include "ToolbarSelectionSubmenu.h"
#include "config-features.h"  // for ENABLE_PLUGINS

constexpr auto MENU_XML_FILE = "mainmenubar.xml";
constexpr auto MENU_ID = "menubar";
constexpr auto UNDO_REDO_SECTION_ID = "sectionUndoRedo";

Menubar::Menubar() = default;
Menubar::~Menubar() noexcept = default;

/// @brief Recursively removes all items with attribute "class" with value classname
static void removeItemsWithClass(GMenu* menu, const char* classname) {
    int N = g_menu_model_get_n_items(G_MENU_MODEL(menu));
    for (int n = 0; n < N; ++n) {
        xoj::util::GVariantSPtr c(
                g_menu_model_get_item_attribute_value(G_MENU_MODEL(menu), n, "class", G_VARIANT_TYPE_STRING),
                xoj::util::adopt);
        if (c && std::string_view(g_variant_get_string(c.get(), nullptr)) == classname) {
            g_menu_remove(menu, n--);
            N--;
        } else {
            xoj::util::GObjectSPtr<GMenuLinkIter> it(g_menu_model_iterate_item_links(G_MENU_MODEL(menu), n),
                                                     xoj::util::adopt);
            while (g_menu_link_iter_next(it.get())) {
                xoj::util::GObjectSPtr<GMenuModel> sub(g_menu_link_iter_get_value(it.get()), xoj::util::adopt);
                if (sub && G_IS_MENU(sub.get())) {
                    removeItemsWithClass(G_MENU(sub.get()), classname);
                }
            }
        }
    }
}

/**
 * @brief Recursively removes the "accel" attribute of every item and collects the accelerators per detailed action.
 * Without a static "accel" attribute, GTK displays the live primary accelerator of the action, so remapped shortcuts
 * show up correctly in the menu.
 */
static void stripAccels(GMenu* menu, std::map<std::string, std::vector<std::string>>& accels) {
    int N = g_menu_model_get_n_items(G_MENU_MODEL(menu));
    for (int n = 0; n < N; ++n) {
        xoj::util::GVariantSPtr accel(
                g_menu_model_get_item_attribute_value(G_MENU_MODEL(menu), n, "accel", G_VARIANT_TYPE_STRING),
                xoj::util::adopt);
        xoj::util::GVariantSPtr action(
                g_menu_model_get_item_attribute_value(G_MENU_MODEL(menu), n, "action", G_VARIANT_TYPE_STRING),
                xoj::util::adopt);
        if (accel && action) {
            xoj::util::GVariantSPtr target(g_menu_model_get_item_attribute_value(G_MENU_MODEL(menu), n, "target", nullptr),
                                           xoj::util::adopt);
            auto detailed = xoj::util::OwnedCString::assumeOwnership(
                    g_action_print_detailed_name(g_variant_get_string(action.get(), nullptr), target.get()));
            accels[detailed.get()].emplace_back(g_variant_get_string(accel.get(), nullptr));

            xoj::util::GObjectSPtr<GMenuItem> item(g_menu_item_new_from_model(G_MENU_MODEL(menu), n), xoj::util::adopt);
            g_menu_item_set_attribute_value(item.get(), "accel", nullptr);
            g_menu_remove(menu, n);
            g_menu_insert_item(menu, n, item.get());
        }

        xoj::util::GObjectSPtr<GMenuLinkIter> it(g_menu_model_iterate_item_links(G_MENU_MODEL(menu), n),
                                                 xoj::util::adopt);
        while (g_menu_link_iter_next(it.get())) {
            xoj::util::GObjectSPtr<GMenuModel> sub(g_menu_link_iter_get_value(it.get()), xoj::util::adopt);
            if (sub && G_IS_MENU(sub.get())) {
                stripAccels(G_MENU(sub.get()), accels);
            }
        }
    }
}

/// Register the accelerators collected from the menu model, keeping those already set (e.g. by the ActionDatabase)
static void registerAccels(GtkApplication* app, const std::map<std::string, std::vector<std::string>>& accels) {
    for (const auto& [detailedAction, newAccels]: accels) {
        std::vector<std::string> all;
        xoj::util::GStrvGuard current(gtk_application_get_accels_for_action(app, detailedAction.c_str()));
        for (auto** a = current.get(); a && *a; ++a) {
            all.emplace_back(*a);
        }
        for (const auto& a: newAccels) {
            if (std::find(all.begin(), all.end(), a) == all.end()) {
                all.push_back(a);
            }
        }
        std::vector<const char*> cstrs;
        for (const auto& a: all) {
            cstrs.push_back(a.c_str());
        }
        cstrs.push_back(nullptr);
        gtk_application_set_accels_for_action(app, detailedAction.c_str(), cstrs.data());
    }
}

void Menubar::populate(const GladeSearchpath* gladeSearchPath, MainWindow* win) {
    builder.reset(gtk_builder_new(), xoj::util::adopt);

    auto filepath = gladeSearchPath->findFile("", MENU_XML_FILE);
    GError* error = nullptr;

    if (auto u8fp = filepath.u8string(); !gtk_builder_add_from_file(builder.get(), char_cast(u8fp.c_str()), &error)) {
        std::string msg = FS(_F("Error loading menubar XML file (try to load \"{1}\")") % u8fp);

        if (error != nullptr) {
            msg += "\n";
            msg += error->message;
            g_error_free(error);
        }
        XojMsgBox::showErrorToUser(nullptr, msg);
        return;
    }

    menu = G_MENU_MODEL(gtk_builder_get_object(builder.get(), MENU_ID));

    {
        std::map<std::string, std::vector<std::string>> accels;
        stripAccels(G_MENU(menu), accels);
        registerAccels(gtk_window_get_application(GTK_WINDOW(win->getWindow())), accels);
    }

    Control* ctrl = win->getControl();

    recentDocumentsSubmenu = std::make_unique<RecentDocumentsSubmenu>(ctrl, GTK_APPLICATION_WINDOW(win->getWindow()));
    toolbarSelectionSubmenu =
            std::make_unique<ToolbarSelectionSubmenu>(win, ctrl->getSettings(), win->getToolMenuHandler());
    pageTypeSubmenu = std::make_unique<PageTypeSubmenu>(ctrl->getPageTypes(), ctrl->getPageBackgroundChangeController(),
                                                        ctrl->getSettings(), GTK_APPLICATION_WINDOW(win->getWindow()));
#ifdef ENABLE_PLUGINS
    pluginsSubmenu =
            std::make_unique<PluginsSubmenu>(ctrl->getPluginController(), GTK_APPLICATION_WINDOW(win->getWindow()));
#endif

    forEachSubmenu([&](auto& subm) { subm.addToMenubar(*this); });

    if (!ctrl->getAudioController()) {
        removeItemsWithClass(G_MENU(menu), "audio");
    }

    undoRedoSection = G_MENU(gtk_builder_get_object(builder.get(), UNDO_REDO_SECTION_ID));
}

void Menubar::setUndoDescription(const std::string& description) {
    xoj_assert(undoRedoSection);
    g_menu_remove(undoRedoSection, 0);
    g_menu_prepend(undoRedoSection, description.c_str(), "win.undo");
}

void Menubar::setRedoDescription(const std::string& description) {
    xoj_assert(undoRedoSection);
    g_menu_remove(undoRedoSection, 1);
    g_menu_append(undoRedoSection, description.c_str(), "win.redo");
}

void Menubar::setDisabled(bool disabled) {
    forEachSubmenu([&](auto& subm) { subm.setDisabled(disabled); });
}
