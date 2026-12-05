#include "CodeLanguagePicker.h"

#include <algorithm>  // for transform
#include <cctype>     // for tolower
#include <utility>    // for move

#include "model/CodeHighlighter.h"  // for availableLanguages, resolveLanguage
#include "util/i18n.h"

namespace {
struct PickerData {
    std::function<void(const std::string&)> onChosen;
    GtkWidget* popover = nullptr;
    GtkWidget* entry = nullptr;
    GtkWidget* list = nullptr;
    bool chosen = false;
};

std::string lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

bool rowMatches(GtkListBoxRow* row, PickerData* d) {
    std::string filter = lower(gtk_entry_get_text(GTK_ENTRY(d->entry)));
    if (filter.empty()) {
        return true;
    }
    const auto* key = static_cast<const char*>(g_object_get_data(G_OBJECT(row), "search-key"));
    return key && std::string(key).find(filter) != std::string::npos;
}

void choose(GtkListBoxRow* row, PickerData* d) {
    if (!row || d->chosen) {
        return;
    }
    const auto* id = static_cast<const char*>(g_object_get_data(G_OBJECT(row), "lang-id"));
    if (!id) {
        return;
    }
    d->chosen = true;
    std::string lang = id;
    auto cb = d->onChosen;
    gtk_popover_popdown(GTK_POPOVER(d->popover));
    cb(lang);
}
}  // namespace

void CodeLanguagePicker::show(GtkWidget* relativeTo, const GdkRectangle& rect, const std::string& current,
                              std::function<void(const std::string&)> onChosen) {
    auto* d = new PickerData{std::move(onChosen)};
    d->popover = gtk_popover_new(relativeTo);
    gtk_popover_set_pointing_to(GTK_POPOVER(d->popover), &rect);
    gtk_popover_set_position(GTK_POPOVER(d->popover), GTK_POS_BOTTOM);

    GtkWidget* box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_container_set_border_width(GTK_CONTAINER(box), 6);
    d->entry = gtk_search_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(d->entry), _("Search languages"));
    gtk_box_pack_start(GTK_BOX(box), d->entry, false, false, 0);

    GtkWidget* scrolled = gtk_scrolled_window_new(nullptr, nullptr);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scrolled), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_widget_set_size_request(scrolled, 240, 300);
    d->list = gtk_list_box_new();
    gtk_list_box_set_selection_mode(GTK_LIST_BOX(d->list), GTK_SELECTION_SINGLE);
    gtk_list_box_set_activate_on_single_click(GTK_LIST_BOX(d->list), true);
    gtk_container_add(GTK_CONTAINER(scrolled), d->list);
    gtk_box_pack_start(GTK_BOX(box), scrolled, true, true, 0);

    const std::string currentId = xoj::markdown::resolveLanguage(current);
    GtkWidget* currentRow = nullptr;
    for (const auto& [id, name]: xoj::markdown::availableLanguages()) {
        GtkWidget* row = gtk_list_box_row_new();
        GtkWidget* label = gtk_label_new(name.c_str());
        gtk_widget_set_halign(label, GTK_ALIGN_START);
        gtk_widget_set_margin_start(label, 6);
        gtk_container_add(GTK_CONTAINER(row), label);
        g_object_set_data_full(G_OBJECT(row), "lang-id", g_strdup(id.c_str()), g_free);
        g_object_set_data_full(G_OBJECT(row), "search-key", g_strdup(lower(name + " " + id).c_str()), g_free);
        gtk_container_add(GTK_CONTAINER(d->list), row);
        if (id == currentId) {
            currentRow = row;
        }
    }

    gtk_list_box_set_filter_func(
            GTK_LIST_BOX(d->list),
            +[](GtkListBoxRow* row, gpointer data) -> gboolean { return rowMatches(row, static_cast<PickerData*>(data)); },
            d, nullptr);
    g_signal_connect(d->entry, "search-changed", G_CALLBACK(+[](GtkSearchEntry*, PickerData* d) {
                         gtk_list_box_invalidate_filter(GTK_LIST_BOX(d->list));
                     }),
                     d);
    // Enter picks the first matching language
    g_signal_connect(d->entry, "activate", G_CALLBACK(+[](GtkEntry*, PickerData* d) {
                         for (int i = 0;; i++) {
                             GtkListBoxRow* row = gtk_list_box_get_row_at_index(GTK_LIST_BOX(d->list), i);
                             if (!row) {
                                 break;
                             }
                             if (rowMatches(row, d)) {
                                 choose(row, d);
                                 break;
                             }
                         }
                     }),
                     d);
    g_signal_connect(d->list, "row-activated",
                     G_CALLBACK(+[](GtkListBox*, GtkListBoxRow* row, PickerData* d) { choose(row, d); }), d);
    g_signal_connect(d->popover, "closed", G_CALLBACK(+[](GtkPopover* p, gpointer) { gtk_widget_destroy(GTK_WIDGET(p)); }),
                     nullptr);
    g_signal_connect(d->popover, "destroy", G_CALLBACK(+[](GtkWidget*, PickerData* d) { delete d; }), d);

    gtk_container_add(GTK_CONTAINER(d->popover), box);
    gtk_widget_show_all(box);
    if (currentRow) {
        gtk_list_box_select_row(GTK_LIST_BOX(d->list), GTK_LIST_BOX_ROW(currentRow));
    }
    gtk_popover_popup(GTK_POPOVER(d->popover));
    gtk_widget_grab_focus(d->entry);
}
