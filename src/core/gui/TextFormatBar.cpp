#include "TextFormatBar.h"

#include <algorithm>  // for sort
#include <cmath>      // for abs, round
#include <string>     // for string
#include <string_view>  // for string_view
#include <vector>     // for vector

#include <glib-object.h>  // for g_signal_connect

#include "control/Control.h"
#include "control/actions/ActionDatabase.h"
#include "control/tools/TextEditor.h"
#include "enums/Action.enum.h"
#include "gui/FlyingClickableIcon.h"
#include "gui/MainWindow.h"
#include "gui/XournalView.h"
#include "model/Font.h"
#include "model/Text.h"
#include "model/TextAlignment.h"
#include "util/GVariantTemplate.h"
#include "util/GtkUtil.h"
#include "util/gtk4_helper.h"
#include "util/i18n.h"
#include "util/raii/CStringWrapper.h"

static constexpr auto FAMILY_KEY = "xopp-font-family";

static GtkWidget* makeToggle(const char* iconName, const std::string& tooltip, Action action, GVariant* target) {
    GtkWidget* btn = gtk_toggle_button_new();
    gtk_widget_set_can_focus(btn, false);  // Keep the keyboard focus on the text
    gtk_widget_add_css_class(btn, "flat");
    gtk_button_set_child(GTK_BUTTON(btn), gtk_image_new_from_icon_name(iconName));
    gtk_widget_set_tooltip_text(btn, tooltip.c_str());
    gtk_actionable_set_action_name(GTK_ACTIONABLE(btn), (std::string("win.") + Action_toString(action)).c_str());
    if (target) {
        gtk_actionable_set_action_target_value(GTK_ACTIONABLE(btn), target);
        xoj::util::gtk::setToggleButtonUnreleasable(GTK_TOGGLE_BUTTON(btn));
    }
    return btn;
}

static GtkWidget* makeSeparator() {
    GtkWidget* sep = gtk_separator_new(GTK_ORIENTATION_VERTICAL);
    gtk_widget_set_margin_start(sep, 3);
    gtk_widget_set_margin_end(sep, 3);
    return sep;
}

TextFormatBar::TextFormatBar(Control* control, TextEditor* editor): control(control), editor(editor) {
    GtkWidget* box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 1);
    gtk_widget_add_css_class(box, "text-format-bar");

    // Font family drop down
    GtkWidget* familyButton = gtk_menu_button_new();
    gtk_widget_set_can_focus(familyButton, false);
    gtk_widget_add_css_class(familyButton, "flat");
    gtk_widget_add_css_class(familyButton, "font-family");
    gtk_widget_set_tooltip_text(familyButton, _("Font"));
    {
        GtkWidget* inner = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
        GtkWidget* label = gtk_label_new("");
        this->familyLabel = GTK_LABEL(label);
        gtk_label_set_ellipsize(familyLabel, PANGO_ELLIPSIZE_END);
        gtk_label_set_width_chars(familyLabel, 12);
        gtk_label_set_max_width_chars(familyLabel, 12);
        gtk_label_set_xalign(familyLabel, 0);
        gtk_box_append(GTK_BOX(inner), label);
        gtk_box_append(GTK_BOX(inner), gtk_image_new_from_icon_name("pan-down-symbolic"));
#if GTK_MAJOR_VERSION == 3
        gtk_container_add(GTK_CONTAINER(familyButton), inner);
#else
        gtk_menu_button_set_child(GTK_MENU_BUTTON(familyButton), inner);
#endif
    }
    {
        GtkWidget* content = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
        gtk_widget_set_margin_start(content, 4);
        gtk_widget_set_margin_end(content, 4);
        gtk_widget_set_margin_top(content, 4);
        gtk_widget_set_margin_bottom(content, 4);

        GtkWidget* search = gtk_search_entry_new();
        this->familySearch = GTK_SEARCH_ENTRY(search);
        gtk_box_append(GTK_BOX(content), search);

        GtkWidget* scroll = gtk_scrolled_window_new();
        gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
        gtk_scrolled_window_set_min_content_height(GTK_SCROLLED_WINDOW(scroll), 320);
        gtk_scrolled_window_set_min_content_width(GTK_SCROLLED_WINDOW(scroll), 240);
        GtkWidget* list = gtk_list_box_new();
        this->familyList = GTK_LIST_BOX(list);
        gtk_list_box_set_selection_mode(familyList, GTK_SELECTION_SINGLE);
        gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), list);
        gtk_box_append(GTK_BOX(content), scroll);

        GtkWidget* popover = gtk_popover_new();
        this->familyPopover = GTK_POPOVER(popover);
        gtk_popover_set_child(familyPopover, content);
#if GTK_MAJOR_VERSION == 3
        gtk_widget_show_all(content);
#endif
        gtk_menu_button_set_popover(GTK_MENU_BUTTON(familyButton), popover);
    }
    gtk_box_append(GTK_BOX(box), familyButton);
    gtk_box_append(GTK_BOX(box), makeSeparator());

    // Alignment
    auto alignTarget = [](TextAlignment::Value v) { return makeGVariant<TextAlignment::Value>(v); };
    gtk_box_append(GTK_BOX(box), makeToggle("format-justify-left", _("Align text to the left"),
                                            Action::TEXT_ALIGNMENT, alignTarget(TextAlignment::LEFT)));
    gtk_box_append(GTK_BOX(box), makeToggle("format-justify-center", _("Center text"), Action::TEXT_ALIGNMENT,
                                            alignTarget(TextAlignment::CENTER)));
    gtk_box_append(GTK_BOX(box), makeToggle("format-justify-right", _("Align text to the right"),
                                            Action::TEXT_ALIGNMENT, alignTarget(TextAlignment::RIGHT)));
    gtk_box_append(GTK_BOX(box), makeToggle("format-justify-fill", _("Justify text"), Action::TEXT_JUSTIFY, nullptr));
    gtk_box_append(GTK_BOX(box), makeSeparator());

    // Font size
    GtkWidget* spin = gtk_spin_button_new_with_range(1, 500, 1);
    this->sizeSpin = GTK_SPIN_BUTTON(spin);
    gtk_spin_button_set_digits(sizeSpin, 1);
    gtk_widget_set_tooltip_text(spin, _("Font size"));
#if GTK_MAJOR_VERSION == 3
    gtk_entry_set_width_chars(GTK_ENTRY(spin), 4);
#else
    gtk_editable_set_width_chars(GTK_EDITABLE(spin), 4);
#endif
    gtk_box_append(GTK_BOX(box), spin);

    this->bar = std::make_unique<FlyingClickableIcon>(control->getWindow(), box,
                                                      FlyingClickableIcon::Anchor::SOUTH_WEST);

    // Show "12" rather than "12.0" (fractional sizes, e.g. from Ctrl+drag sizing, keep their decimal)
    bar->addSignal(G_OBJECT(spin), g_signal_connect(spin, "output", G_CALLBACK(+[](GtkSpinButton* s, gpointer) {
                                                        double v = gtk_spin_button_get_value(s);
                                                        char buf[32];
                                                        g_snprintf(buf, sizeof(buf),
                                                                   std::abs(v - std::round(v)) < 0.05 ? "%.0f" : "%.1f",
                                                                   v);
                                                        gtk_editable_set_text(GTK_EDITABLE(s), buf);
                                                        return TRUE;
                                                    }),
                                                    nullptr));
    bar->addSignal(G_OBJECT(spin),
                   g_signal_connect(spin, "value-changed", G_CALLBACK(+[](GtkSpinButton*, gpointer self) {
                                        static_cast<TextFormatBar*>(self)->onSizeChanged();
                                    }),
                                    this));
    // After typing a size and pressing Enter, give the keyboard back to the text
    bar->addSignal(G_OBJECT(spin), g_signal_connect(spin, "activate", G_CALLBACK(+[](GtkSpinButton*, gpointer self) {
                                                        static_cast<TextFormatBar*>(self)->returnFocus();
                                                    }),
                                                    this));

    // Font family popover
    auto* pop = G_OBJECT(familyPopover);
    bar->addSignal(pop, g_signal_connect(pop, "show", G_CALLBACK(+[](GtkWidget*, gpointer p) {
                                             auto* self = static_cast<TextFormatBar*>(p);
                                             self->fillFontList();
                                             self->updating = true;
                                             gtk_editable_set_text(GTK_EDITABLE(self->familySearch), "");
                                             self->updating = false;
                                             gtk_list_box_invalidate_filter(self->familyList);
                                             gtk_widget_grab_focus(GTK_WIDGET(self->familySearch));
                                         }),
                                         this));
    bar->addSignal(pop, g_signal_connect(pop, "closed", G_CALLBACK(+[](GtkPopover*, gpointer self) {
                                             static_cast<TextFormatBar*>(self)->returnFocus();
                                         }),
                                         this));
    auto* se = G_OBJECT(familySearch);
    bar->addSignal(se, g_signal_connect(se, "search-changed", G_CALLBACK(+[](GtkSearchEntry*, gpointer self) {
                                            gtk_list_box_invalidate_filter(static_cast<TextFormatBar*>(self)->familyList);
                                        }),
                                        this));
    // Enter in the search field picks the first matching font
    bar->addSignal(se, g_signal_connect(se, "activate", G_CALLBACK(+[](GtkSearchEntry*, gpointer p) {
                                            auto* self = static_cast<TextFormatBar*>(p);
                                            for (int i = 0;; i++) {
                                                GtkListBoxRow* row = gtk_list_box_get_row_at_index(self->familyList, i);
                                                if (!row) {
                                                    break;
                                                }
                                                if (gtk_widget_get_child_visible(GTK_WIDGET(row))) {
                                                    g_signal_emit_by_name(self->familyList, "row-activated", row);
                                                    break;
                                                }
                                            }
                                        }),
                                        this));
    auto* li = G_OBJECT(familyList);
    bar->addSignal(li, g_signal_connect(li, "row-activated", G_CALLBACK(+[](GtkListBox*, GtkListBoxRow* row, gpointer p) {
                                            auto* self = static_cast<TextFormatBar*>(p);
                                            const auto* family =
                                                    static_cast<const char*>(g_object_get_data(G_OBJECT(row), FAMILY_KEY));
                                            gtk_popover_popdown(self->familyPopover);
                                            if (family) {
                                                self->applyFamily(family);
                                            }
                                        }),
                                        this));
    gtk_list_box_set_filter_func(
            familyList,
            +[](GtkListBoxRow* row, gpointer p) -> gboolean {
                auto* self = static_cast<TextFormatBar*>(p);
                const char* query = gtk_editable_get_text(GTK_EDITABLE(self->familySearch));
                if (!query || !*query) {
                    return true;
                }
                const auto* family = static_cast<const char*>(g_object_get_data(G_OBJECT(row), FAMILY_KEY));
                if (!family) {
                    return false;
                }
                auto f = xoj::util::OwnedCString::assumeOwnership(g_utf8_casefold(family, -1));
                auto q = xoj::util::OwnedCString::assumeOwnership(g_utf8_casefold(query, -1));
                return std::string_view(f.get()).find(q.get()) != std::string_view::npos;
            },
            this, nullptr);

    showFont(editor->getTextElement()->getFont());
    gtk_spin_button_update(sizeSpin);  // Apply the "output" formatting to the initial value
}

TextFormatBar::~TextFormatBar() {
    // Removing the bar may commit a pending value of the spin button (focus-out): don't apply it to a dying editor
    this->updating = true;
}

void TextFormatBar::fillFontList() {
    if (gtk_list_box_get_row_at_index(familyList, 0)) {
        return;  // Already filled
    }
    PangoFontFamily** families = nullptr;
    int n = 0;
    pango_context_list_families(gtk_widget_get_pango_context(GTK_WIDGET(familyList)), &families, &n);
    std::vector<std::string> names;
    names.reserve(static_cast<size_t>(n));
    for (int i = 0; i < n; i++) {
        const char* name = pango_font_family_get_name(families[i]);
        if (name && *name && name[0] != '@') {  // '@' fonts are the vertical variants on Windows
            names.emplace_back(name);
        }
    }
    g_free(families);  // The families themselves are owned by Pango
    std::sort(names.begin(), names.end(),
              [](const std::string& a, const std::string& b) { return g_utf8_collate(a.c_str(), b.c_str()) < 0; });

    for (const auto& name: names) {
        GtkWidget* label = gtk_label_new(name.c_str());
        gtk_label_set_xalign(GTK_LABEL(label), 0);
        gtk_label_set_ellipsize(GTK_LABEL(label), PANGO_ELLIPSIZE_END);
        gtk_widget_set_margin_start(label, 6);
        gtk_widget_set_margin_end(label, 6);
        gtk_widget_set_margin_top(label, 3);
        gtk_widget_set_margin_bottom(label, 3);
        // Preview each font in itself
        PangoAttrList* attrs = pango_attr_list_new();
        pango_attr_list_insert(attrs, pango_attr_family_new(name.c_str()));
        pango_attr_list_insert(attrs, pango_attr_scale_new(1.15));
        gtk_label_set_attributes(GTK_LABEL(label), attrs);
        pango_attr_list_unref(attrs);

        GtkWidget* row = gtk_list_box_row_new();
        gtk_list_box_row_set_child(GTK_LIST_BOX_ROW(row), label);
        g_object_set_data_full(G_OBJECT(row), FAMILY_KEY, g_strdup(name.c_str()), g_free);
        gtk_list_box_append(familyList, row);
        if (name == shownFamily) {
            gtk_list_box_select_row(familyList, GTK_LIST_BOX_ROW(row));
        }
    }
#if GTK_MAJOR_VERSION == 3
    gtk_widget_show_all(GTK_WIDGET(familyList));
#endif
}

void TextFormatBar::setPosition(xoj::util::Point<int> textTopLeft, const GdkRectangle& avoid) {
    GtkRequisition natural;
    gtk_widget_get_preferred_size(bar->getWidget(), nullptr, &natural);

    int x = textTopLeft.x + GAP;
    int bottom = textTopLeft.y - LIFT;
    GdkRectangle area = {x, bottom - natural.height, natural.width + GAP, natural.height};
    if (gdk_rectangle_intersect(&area, &avoid, nullptr)) {
        // The text box is too narrow: lift the bar above the wrap handle
        bottom = std::min(bottom, avoid.y - GAP / 2);
    }
    bar->setPosition({x, bottom});
}

void TextFormatBar::showFont(const XojFont& font) {
    this->updating = true;
    if (std::abs(gtk_spin_button_get_value(sizeSpin) - font.getSize()) > 1e-6) {
        gtk_spin_button_set_value(sizeSpin, font.getSize());
    }
    if (font.getName() != shownFamily) {
        shownFamily = font.getName();
        gtk_label_set_text(familyLabel, shownFamily.c_str());
        gtk_widget_set_tooltip_text(gtk_widget_get_parent(gtk_widget_get_parent(GTK_WIDGET(familyLabel))),
                                    shownFamily.c_str());
        // Keep the selection of the list (if already filled) in sync
        for (int i = 0;; i++) {
            GtkListBoxRow* row = gtk_list_box_get_row_at_index(familyList, i);
            if (!row) {
                break;
            }
            const auto* family = static_cast<const char*>(g_object_get_data(G_OBJECT(row), FAMILY_KEY));
            if (family && shownFamily == family) {
                gtk_list_box_select_row(familyList, row);
                break;
            }
        }
    }
    this->updating = false;
}

void TextFormatBar::onSizeChanged() {
    if (updating) {
        return;
    }
    XojFont font = editor->getTextElement()->getFont();
    font.setSize(gtk_spin_button_get_value(sizeSpin));
    // Same path as the toolbar's font button: the size becomes the text tool's default and is applied to the editor
    control->getActionDatabase()->fireChangeActionState(Action::FONT, font.asString().c_str());
}

void TextFormatBar::applyFamily(const std::string& family) {
    if (updating) {
        return;
    }
    XojFont font = editor->getTextElement()->getFont();
    font.setName(family);
    control->getActionDatabase()->fireChangeActionState(Action::FONT, font.asString().c_str());
}

void TextFormatBar::returnFocus() {
    if (!updating) {
        control->getWindow()->getXournal()->requestFocus();
    }
}
