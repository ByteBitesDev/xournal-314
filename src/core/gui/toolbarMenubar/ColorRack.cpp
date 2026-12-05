#include "ColorRack.h"

#include <algorithm>  // for replace, min
#include <fstream>    // for ofstream
#include <sstream>    // for ostringstream
#include <utility>    // for move

#include "control/Control.h"                        // for Control
#include "control/ToolHandler.h"                    // for ToolHandler
#include "control/settings/Settings.h"              // for Settings
#include "gui/MainWindow.h"                         // for MainWindow
#include "gui/toolbarMenubar/model/ColorPalette.h"  // for Palette
#include "gui/widgets/ColorWheel.h"                 // for ColorWheel
#include "util/PathUtil.h"                          // for getCustomPaletteDirectoryPath
#include "util/StringUtils.h"                       // for trim
#include "util/Util.h"                              // for execInUiThread
#include "util/XojMsgBox.h"                         // for XojMsgBox
#include "util/i18n.h"                              // for _
#include "util/serdesstream.h"                      // for serdes_stream

#include "filesystem.h"  // for path

namespace {
constexpr const char* RACK_FILE_NAME = "my-colors.gpl";

using Callback = std::function<void()>;

void addMenuItem(GtkWidget* menu, const char* label, Callback fn, bool sensitive = true) {
    GtkWidget* item = gtk_menu_item_new_with_mnemonic(label);
    gtk_widget_set_sensitive(item, sensitive);
    g_signal_connect_data(
            item, "activate", G_CALLBACK(+[](GtkMenuItem*, gpointer d) { (*static_cast<Callback*>(d))(); }),
            new Callback(std::move(fn)), +[](gpointer d, GClosure*) { delete static_cast<Callback*>(d); },
            GConnectFlags(0));
    gtk_menu_shell_append(GTK_MENU_SHELL(menu), item);
}

/// Shows `dialog` and calls `onOk` when OK is pressed. The dialog is destroyed afterwards.
void runDialog(GtkWidget* dialog, Callback onOk) {
    gtk_dialog_set_default_response(GTK_DIALOG(dialog), GTK_RESPONSE_OK);
    g_signal_connect_data(dialog, "response", G_CALLBACK(+[](GtkDialog* dlg, int response, gpointer d) {
                              if (response == GTK_RESPONSE_OK) {
                                  (*static_cast<Callback*>(d))();
                              }
                              gtk_widget_destroy(GTK_WIDGET(dlg));
                          }),
                          new Callback(std::move(onOk)),
                          +[](gpointer d, GClosure*) { delete static_cast<Callback*>(d); }, GConnectFlags(0));
    gtk_widget_show_all(dialog);
}

auto newOkCancelDialog(GtkWindow* parent, const std::string& title) -> GtkWidget* {
    return gtk_dialog_new_with_buttons(title.c_str(), parent,
                                       GtkDialogFlags(GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT),
                                       _("_Cancel"), GTK_RESPONSE_CANCEL, _("_OK"), GTK_RESPONSE_OK, nullptr);
}

/// Palette names are one-line, non-empty strings
auto sanitizeName(std::string name, const std::string& fallback) -> std::string {
    std::replace(name.begin(), name.end(), '\n', ' ');
    std::replace(name.begin(), name.end(), '\r', ' ');
    name = StringUtils::trim(name);
    return name.empty() ? fallback : name;
}
}  // namespace

ColorRack::ColorRack(Control* control): control(control) {}

ColorRack::~ColorRack() {
    if (menu) {
        gtk_widget_destroy(menu.get());
    }
}

auto ColorRack::entries() const -> std::vector<Entry> {
    const Palette& palette = control->getPalette();
    std::vector<Entry> list;
    list.reserve(palette.size());
    for (size_t i = 0; i < palette.size(); i++) {
        const auto& c = palette.getColorAt(i);
        list.push_back({c.getColor(), c.getName()});
    }
    return list;
}

void ColorRack::commit(const std::vector<Entry>& list) {
    auto s = serdes_stream<std::ostringstream>();
    s << "GIMP Palette\n"
      << "Name: My colors\n"
      << "#\n";
    for (const auto& e: list) {
        s << int(e.color.red) << " " << int(e.color.green) << " " << int(e.color.blue) << " "
          << sanitizeName(e.name, Util::rgb_to_hex_string(e.color)) << "\n";
    }
    commitText(s.str());
}

void ColorRack::commitText(const std::string& gpl) {
    const fs::path path = Util::getCustomPaletteDirectoryPath() / RACK_FILE_NAME;
    try {
        auto file = serdes_stream<std::ofstream>(path);
        file.exceptions(std::ios::failbit | std::ios::badbit);
        file << gpl;
    } catch (const std::exception& e) {
        XojMsgBox::showErrorToUser(control->getGtkWindow(),
                                   FS(_F("Could not save the colour palette to {1}:\n{2}") % path.u8string() %
                                      e.what()));
        return;
    }

    Settings* settings = control->getSettings();
    settings->setColorPaletteSetting(path);
    settings->save();
    control->loadPaletteFromSettings();

    // Rebuild the toolbars later: we are probably inside a callback of one of the widgets that will be destroyed
    Util::execInUiThread([ctrl = control]() {
        if (auto* win = ctrl->getWindow()) {
            win->reloadToolbars();
        }
    });
}

void ColorRack::showContextMenu(size_t index, GdkEventButton* ev) {
    if (menu) {
        gtk_widget_destroy(menu.get());
    }
    menu.reset(gtk_menu_new(), xoj::util::refsink);
    GtkWidget* m = menu.get();

    const size_t count = control->getPalette().size();
    addMenuItem(m, _("_Change colour…"), [this, index]() { changeColor(index); });
    addMenuItem(m, _("_Rename…"), [this, index]() { renameColor(index); });
    addMenuItem(m, _("_Add colour after this one…"), [this, index]() { addColorAfter(index); });
    addMenuItem(m, _("Re_move from rack"), [this, index]() { removeColor(index); }, count > 1);
    gtk_menu_shell_append(GTK_MENU_SHELL(m), gtk_separator_menu_item_new());
    addMenuItem(m, _("Reset rack to _default colours"), [this]() { resetToDefault(); });

    gtk_widget_show_all(m);
    gtk_menu_popup_at_pointer(GTK_MENU(m), reinterpret_cast<GdkEvent*>(ev));
}

void ColorRack::pickColorDialog(Color initial, const std::string& title, std::function<void(Color)> cb) {
    GtkWidget* dialog = newOkCancelDialog(control->getGtkWindow(), title);
    ColorWheel* wheel = ColorWheel::create(initial);
    gtk_box_append(GTK_BOX(gtk_dialog_get_content_area(GTK_DIALOG(dialog))), wheel->getWidget());
    // The wheel is owned by its widget, which lives as long as the dialog
    runDialog(dialog, [wheel, cb = std::move(cb)]() {
        ColorWheel::addToHistory(wheel->getColor());
        cb(wheel->getColor());
    });
}

void ColorRack::changeColor(size_t index) {
    auto list = entries();
    if (index >= list.size()) {
        return;
    }
    pickColorDialog(list[index].color, _("Change rack colour"), [this, index](Color c) {
        auto list = entries();
        if (index >= list.size()) {
            return;
        }
        list[index].color = c;
        commit(list);
    });
}

void ColorRack::renameColor(size_t index) {
    auto list = entries();
    if (index >= list.size()) {
        return;
    }
    GtkWidget* dialog = newOkCancelDialog(control->getGtkWindow(), _("Rename rack colour"));
    GtkWidget* entry = gtk_entry_new();
    gtk_entry_set_text(GTK_ENTRY(entry), list[index].name.c_str());
    gtk_entry_set_activates_default(GTK_ENTRY(entry), true);
    gtk_widget_set_margin_start(entry, 12);
    gtk_widget_set_margin_end(entry, 12);
    gtk_widget_set_margin_top(entry, 12);
    gtk_widget_set_margin_bottom(entry, 12);
    gtk_box_append(GTK_BOX(gtk_dialog_get_content_area(GTK_DIALOG(dialog))), entry);
    runDialog(dialog, [this, index, entry]() {
        auto list = entries();
        if (index >= list.size()) {
            return;
        }
        list[index].name = sanitizeName(gtk_entry_get_text(GTK_ENTRY(entry)), list[index].name);
        commit(list);
    });
}

void ColorRack::addColorAfter(size_t index) {
    pickColorDialog(control->getToolHandler()->getColor(), _("Add colour to rack"), [this, index](Color c) {
        auto list = entries();
        const size_t pos = std::min(index + 1, list.size());
        list.insert(list.begin() + static_cast<std::ptrdiff_t>(pos), Entry{c, Util::rgb_to_hex_string(c)});
        commit(list);
    });
}

void ColorRack::append(Color c) {
    auto list = entries();
    list.push_back({c, Util::rgb_to_hex_string(c)});
    commit(list);
}

void ColorRack::removeColor(size_t index) {
    auto list = entries();
    if (index >= list.size() || list.size() <= 1) {
        return;
    }
    list.erase(list.begin() + static_cast<std::ptrdiff_t>(index));
    commit(list);
}

void ColorRack::resetToDefault() {
    XojMsgBox::askQuestion(control->getGtkWindow(), _("Reset the colour rack?"),
                           _("All your rack colours will be replaced by the default Xournal++ colours."),
                           {{_("Cancel"), GTK_RESPONSE_CANCEL}, {_("Reset"), GTK_RESPONSE_OK}}, [this](int response) {
                               if (response == GTK_RESPONSE_OK) {
                                   commitText(Palette::default_palette());
                               }
                           });
}
