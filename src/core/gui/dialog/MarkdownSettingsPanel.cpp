#include "MarkdownSettingsPanel.h"

#include <string>  // for string

#include "config-features.h"  // for ENABLE_GTK_SOURCEVIEW
#ifdef ENABLE_GTK_SOURCEVIEW
#include <gtksourceview/gtksource.h>
#endif

#include "model/CodeHighlighter.h"  // for availableLanguages
#include "model/MathRenderer.h"     // for pdflatexPath
#include "model/MediaRenderer.h"    // for manimProgramPath
#include "util/Color.h"
#include "util/gtk4_helper.h"
#include "util/i18n.h"
#include "util/raii/CStringWrapper.h"

namespace {
enum ShortcutColumns { COL_LABEL, COL_ID, COL_KEY, COL_MODS, N_COLS };

GtkWidget* sectionTitle(const char* text) {
    GtkWidget* label = gtk_label_new(nullptr);
    std::string markup = std::string("<b>") + text + "</b>";
    gtk_label_set_markup(GTK_LABEL(label), markup.c_str());
    gtk_widget_set_halign(label, GTK_ALIGN_START);
    gtk_widget_set_margin_top(label, 12);
    return label;
}

GtkWidget* rowLabel(const char* text) {
    GtkWidget* label = gtk_label_new(text);
    gtk_widget_set_halign(label, GTK_ALIGN_START);
    return label;
}

GtkWidget* newGrid() {
    GtkWidget* grid = gtk_grid_new();
    gtk_grid_set_row_spacing(GTK_GRID(grid), 6);
    gtk_grid_set_column_spacing(GTK_GRID(grid), 12);
    gtk_widget_set_margin_start(grid, 12);
    return grid;
}
}  // namespace

MarkdownSettingsPanel::MarkdownSettingsPanel() {
    GtkWidget* scrolled = gtk_scrolled_window_new();
    panel = xoj::util::WidgetSPtr(scrolled, xoj::util::refsink);

    GtkWidget* vbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_widget_set_margin_start(vbox, 12);
    gtk_widget_set_margin_end(vbox, 12);
    gtk_widget_set_margin_top(vbox, 6);
    gtk_widget_set_margin_bottom(vbox, 12);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scrolled), vbox);
    GtkBox* box = GTK_BOX(vbox);

    // General
    gtk_box_append(box, sectionTitle(_("Markdown")));
    GtkWidget* general = newGrid();
    cbEnabled = gtk_check_button_new_with_label(_("Render text boxes as Markdown"));
    gtk_grid_attach(GTK_GRID(general), cbEnabled, 0, 0, 2, 1);
    comboMode = gtk_combo_box_text_new();
    gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(comboMode), "live", _("Live Preview (markup shown on the cursor's line)"));
    gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(comboMode), "source", _("Source (markup always shown while editing)"));
    gtk_grid_attach(GTK_GRID(general), rowLabel(_("Editing")), 0, 1, 1, 1);
    gtk_grid_attach(GTK_GRID(general), comboMode, 1, 1, 1, 1);
    gtk_box_append(box, general);

    // Appearance
    gtk_box_append(box, sectionTitle(_("Appearance")));
    GtkWidget* look = newGrid();
    colorAccent = gtk_color_button_new();
    gtk_widget_set_halign(colorAccent, GTK_ALIGN_START);
    gtk_grid_attach(GTK_GRID(look), rowLabel(_("Accent color (links, quotes, checkboxes)")), 0, 0, 1, 1);
    gtk_grid_attach(GTK_GRID(look), colorAccent, 1, 0, 1, 1);
    scaleQuote = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, 0, 100, 5);
    gtk_scale_set_value_pos(GTK_SCALE(scaleQuote), GTK_POS_RIGHT);
    gtk_widget_set_hexpand(scaleQuote, true);
    gtk_grid_attach(GTK_GRID(look), rowLabel(_("Quote desaturation (%)")), 0, 1, 1, 1);
    gtk_grid_attach(GTK_GRID(look), scaleQuote, 1, 1, 1, 1);
    cbStrikeTasks = gtk_check_button_new_with_label(_("Strike through completed tasks"));
    gtk_grid_attach(GTK_GRID(look), cbStrikeTasks, 0, 2, 2, 1);
    gtk_box_append(box, look);

    // Code
    gtk_box_append(box, sectionTitle(_("Code")));
    GtkWidget* code = newGrid();
    fontCode = gtk_font_button_new();
    gtk_font_chooser_set_level(GTK_FONT_CHOOSER(fontCode), GTK_FONT_CHOOSER_LEVEL_FAMILY);
    gtk_widget_set_halign(fontCode, GTK_ALIGN_START);
    gtk_grid_attach(GTK_GRID(code), rowLabel(_("Code font")), 0, 0, 1, 1);
    gtk_grid_attach(GTK_GRID(code), fontCode, 1, 0, 1, 1);
#ifdef ENABLE_GTK_SOURCEVIEW
    schemeChooser = gtk_source_style_scheme_chooser_button_new();
    gtk_widget_set_halign(schemeChooser, GTK_ALIGN_START);
    gtk_grid_attach(GTK_GRID(code), rowLabel(_("Syntax highlighting theme")), 0, 1, 1, 1);
    gtk_grid_attach(GTK_GRID(code), schemeChooser, 1, 1, 1, 1);
#endif
    comboLanguage = gtk_combo_box_text_new_with_entry();
    for (const auto& [id, name]: xoj::markdown::availableLanguages()) {
        gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(comboLanguage), id.c_str(), name.c_str());
    }
    gtk_grid_attach(GTK_GRID(code), rowLabel(_("Default language of new code blocks")), 0, 2, 1, 1);
    gtk_grid_attach(GTK_GRID(code), comboLanguage, 1, 2, 1, 1);
    cbLanguageLabel = gtk_check_button_new_with_label(_("Show the language in the corner of code blocks"));
    gtk_grid_attach(GTK_GRID(code), cbLanguageLabel, 0, 3, 2, 1);
    GtkWidget* codeHint = gtk_label_new(_("Write ```python (or any language) to start a code block. "
                                          "Ctrl+click the language label of a block to change it."));
    gtk_label_set_wrap(GTK_LABEL(codeHint), true);
    gtk_label_set_xalign(GTK_LABEL(codeHint), 0);
    gtk_widget_add_css_class(codeHint, "dim-label");
    gtk_grid_attach(GTK_GRID(code), codeHint, 0, 4, 2, 1);
    gtk_box_append(box, code);

    // Math
    gtk_box_append(box, sectionTitle(_("Math (LaTeX)")));
    GtkWidget* mathGrid = newGrid();
    cbMath = gtk_check_button_new_with_label(_("Render $inline$ and $$display$$ math"));
    gtk_grid_attach(GTK_GRID(mathGrid), cbMath, 0, 0, 2, 1);
    spinMathScale = gtk_spin_button_new_with_range(25, 400, 5);
    gtk_widget_set_halign(spinMathScale, GTK_ALIGN_START);
    gtk_grid_attach(GTK_GRID(mathGrid), rowLabel(_("Formula size (% of the text)")), 0, 1, 1, 1);
    gtk_grid_attach(GTK_GRID(mathGrid), spinMathScale, 1, 1, 1, 1);
    gtk_grid_attach(GTK_GRID(mathGrid), rowLabel(_("Preamble (packages, \\newcommand...)")), 0, 2, 2, 1);
    textPreamble = gtk_text_view_new();
    gtk_text_view_set_monospace(GTK_TEXT_VIEW(textPreamble), true);
    GtkWidget* preambleScroll = gtk_scrolled_window_new();
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(preambleScroll), textPreamble);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(preambleScroll), GTK_POLICY_AUTOMATIC, GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_shadow_type(GTK_SCROLLED_WINDOW(preambleScroll), GTK_SHADOW_IN);
    gtk_widget_set_size_request(preambleScroll, -1, 80);
    gtk_widget_set_hexpand(preambleScroll, true);
    gtk_grid_attach(GTK_GRID(mathGrid), preambleScroll, 0, 3, 2, 1);
    const std::string pdflatex = xoj::markdown::math::pdflatexPath();
    const std::string status =
            pdflatex.empty() ? std::string(_("pdflatex was not found in PATH: formulas are shown as source. "
                                             "Install a TeX distribution (e.g. MiKTeX or TeX Live)."))
                             : FS(_F("Formulas are compiled with {1}. Use aligned instead of align for multi-line "
                                     "equations.") %
                                  pdflatex);
    GtkWidget* mathHint = gtk_label_new(status.c_str());
    gtk_label_set_wrap(GTK_LABEL(mathHint), true);
    gtk_label_set_xalign(GTK_LABEL(mathHint), 0);
    gtk_widget_add_css_class(mathHint, "dim-label");
    gtk_grid_attach(GTK_GRID(mathGrid), mathHint, 0, 4, 2, 1);
    gtk_box_append(box, mathGrid);

    // Videos and Manim
    gtk_box_append(box, sectionTitle(_("Videos and Manim")));
    GtkWidget* mediaGrid = newGrid();
    cbMedia = gtk_check_button_new_with_label(_("Show ![](clip.mp4) embeds and ```manim blocks as videos"));
    gtk_grid_attach(GTK_GRID(mediaGrid), cbMedia, 0, 0, 2, 1);
    gtk_grid_attach(GTK_GRID(mediaGrid), rowLabel(_("Manim command")), 0, 1, 1, 1);
    entryManimCommand = gtk_entry_new();
    gtk_widget_set_hexpand(entryManimCommand, true);
    gtk_widget_set_tooltip_text(entryManimCommand,
                                _("{file} {scene} {media} {quality} are replaced. The newest .mp4 written under {media} "
                                  "is used. For ManimGL, e.g.: manimgl {file} {scene} -w --video_dir {media}"));
    gtk_grid_attach(GTK_GRID(mediaGrid), entryManimCommand, 1, 1, 1, 1);
    gtk_grid_attach(GTK_GRID(mediaGrid), rowLabel(_("Manim quality")), 0, 2, 1, 1);
    comboManimQuality = gtk_combo_box_text_new();
    gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(comboManimQuality), "l", _("Low (480p, fast)"));
    gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(comboManimQuality), "m", _("Medium (720p)"));
    gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(comboManimQuality), "h", _("High (1080p)"));
    gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(comboManimQuality), "p", _("2K"));
    gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(comboManimQuality), "k", _("4K"));
    gtk_widget_set_halign(comboManimQuality, GTK_ALIGN_START);
    gtk_grid_attach(GTK_GRID(mediaGrid), comboManimQuality, 1, 2, 1, 1);
    labelManimStatus = gtk_label_new("");
    gtk_label_set_wrap(GTK_LABEL(labelManimStatus), true);
    gtk_label_set_xalign(GTK_LABEL(labelManimStatus), 0);
    gtk_widget_add_css_class(labelManimStatus, "dim-label");
    gtk_grid_attach(GTK_GRID(mediaGrid), labelManimStatus, 0, 3, 2, 1);
    gtk_box_append(box, mediaGrid);

    // Shortcuts
    gtk_box_append(box, sectionTitle(_("Shortcuts (while editing a text box)")));
    buildShortcutList(box);

    // Fill the notebook page (GTK3: widgets built in code are hidden until shown)
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scrolled), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_widget_set_vexpand(scrolled, true);
    gtk_widget_set_hexpand(scrolled, true);
    gtk_widget_show_all(scrolled);
}

void MarkdownSettingsPanel::buildShortcutList(GtkBox* box) {
    shortcutStore = xoj::util::GObjectSPtr<GtkListStore>(
            gtk_list_store_new(N_COLS, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_UINT, GDK_TYPE_MODIFIER_TYPE),
            xoj::util::adopt);
    GtkWidget* view = gtk_tree_view_new_with_model(GTK_TREE_MODEL(shortcutStore.get()));
    gtk_widget_set_margin_start(view, 12);

    GtkCellRenderer* textRenderer = gtk_cell_renderer_text_new();
    gtk_tree_view_insert_column_with_attributes(GTK_TREE_VIEW(view), -1, _("Action"), textRenderer, "text",
                                                COL_LABEL, nullptr);
    GtkCellRenderer* accelRenderer = gtk_cell_renderer_accel_new();
    g_object_set(accelRenderer, "accel-mode", GTK_CELL_RENDERER_ACCEL_MODE_OTHER, "editable", true, nullptr);
    gtk_tree_view_insert_column_with_attributes(GTK_TREE_VIEW(view), -1, _("Shortcut"), accelRenderer, "accel-key",
                                                COL_KEY, "accel-mods", COL_MODS, nullptr);
    g_signal_connect(accelRenderer, "accel-edited",
                     G_CALLBACK(+[](GtkCellRendererAccel*, const gchar* path, guint key, GdkModifierType mods, guint,
                                    MarkdownSettingsPanel* self) { self->onAccelEdited(path, key, mods); }),
                     this);
    g_signal_connect(accelRenderer, "accel-cleared",
                     G_CALLBACK(+[](GtkCellRendererAccel*, const gchar* path, MarkdownSettingsPanel* self) {
                         self->onAccelCleared(path);
                     }),
                     this);
    gtk_box_append(box, view);

    GtkWidget* hint = gtk_label_new(_("Click a shortcut, then press the new key combination (Backspace clears it)."));
    gtk_label_set_xalign(GTK_LABEL(hint), 0);
    gtk_widget_set_margin_start(hint, 12);
    gtk_widget_add_css_class(hint, "dim-label");
    gtk_box_append(box, hint);

    GtkWidget* reset = gtk_button_new_with_label(_("Reset shortcuts to defaults"));
    gtk_widget_set_halign(reset, GTK_ALIGN_START);
    gtk_widget_set_margin_start(reset, 12);
    g_signal_connect(reset, "clicked", G_CALLBACK(+[](GtkButton*, MarkdownSettingsPanel* self) {
                         self->loadShortcuts(xoj::markdown::defaultShortcuts());
                     }),
                     this);
    gtk_box_append(box, reset);
}

void MarkdownSettingsPanel::loadShortcuts(const std::map<std::string, std::string>& shortcuts) {
    GtkListStore* store = shortcutStore.get();
    gtk_list_store_clear(store);
    for (const auto& action: xoj::markdown::shortcutActions()) {
        guint key = 0;
        GdkModifierType mods = static_cast<GdkModifierType>(0);
        if (auto it = shortcuts.find(action.id); it != shortcuts.end() && !it->second.empty()) {
            gtk_accelerator_parse(it->second.c_str(), &key, &mods);
        }
        GtkTreeIter iter;
        gtk_list_store_append(store, &iter);
        gtk_list_store_set(store, &iter, COL_LABEL, _(action.label), COL_ID, action.id, COL_KEY, key, COL_MODS, mods,
                           -1);
    }
}

void MarkdownSettingsPanel::onAccelEdited(const gchar* path, guint key, GdkModifierType mods) {
    GtkTreeModel* model = GTK_TREE_MODEL(shortcutStore.get());
    key = gdk_keyval_to_lower(key);
    // A shortcut can only be used by one action: remove it from the others
    GtkTreeIter it;
    for (bool valid = gtk_tree_model_get_iter_first(model, &it); valid; valid = gtk_tree_model_iter_next(model, &it)) {
        guint k = 0;
        GdkModifierType m{};
        gtk_tree_model_get(model, &it, COL_KEY, &k, COL_MODS, &m, -1);
        if (k == key && m == mods) {
            gtk_list_store_set(shortcutStore.get(), &it, COL_KEY, 0u, COL_MODS, static_cast<GdkModifierType>(0), -1);
        }
    }
    if (gtk_tree_model_get_iter_from_string(model, &it, path)) {
        gtk_list_store_set(shortcutStore.get(), &it, COL_KEY, key, COL_MODS, mods, -1);
    }
}

void MarkdownSettingsPanel::onAccelCleared(const gchar* path) {
    GtkTreeIter it;
    if (gtk_tree_model_get_iter_from_string(GTK_TREE_MODEL(shortcutStore.get()), &it, path)) {
        gtk_list_store_set(shortcutStore.get(), &it, COL_KEY, 0u, COL_MODS, static_cast<GdkModifierType>(0), -1);
    }
}

void MarkdownSettingsPanel::load(const MarkdownSettings& s) {
    gtk_check_button_set_active(GTK_CHECK_BUTTON(cbEnabled), s.enabled);
    gtk_combo_box_set_active_id(GTK_COMBO_BOX(comboMode), s.sourceMode ? "source" : "live");
    GdkRGBA accent = Util::argb_to_GdkRGBA(s.accentColor);
    gtk_color_chooser_set_rgba(GTK_COLOR_CHOOSER(colorAccent), &accent);
    gtk_range_set_value(GTK_RANGE(scaleQuote), s.quoteDesaturation);
    gtk_check_button_set_active(GTK_CHECK_BUTTON(cbStrikeTasks), s.strikeDoneTasks);
    std::string font = s.codeFont + " 12";
    gtk_font_chooser_set_font(GTK_FONT_CHOOSER(fontCode), font.c_str());
#ifdef ENABLE_GTK_SOURCEVIEW
    if (auto* scheme = gtk_source_style_scheme_manager_get_scheme(gtk_source_style_scheme_manager_get_default(),
                                                                  s.codeScheme.c_str())) {
        gtk_source_style_scheme_chooser_set_style_scheme(GTK_SOURCE_STYLE_SCHEME_CHOOSER(schemeChooser), scheme);
    }
#endif
    if (!gtk_combo_box_set_active_id(GTK_COMBO_BOX(comboLanguage), s.defaultCodeLanguage.c_str())) {
        GtkWidget* entry = gtk_bin_get_child(GTK_BIN(comboLanguage));
        gtk_entry_set_text(GTK_ENTRY(entry), s.defaultCodeLanguage.c_str());
    }
    gtk_check_button_set_active(GTK_CHECK_BUTTON(cbLanguageLabel), s.showCodeLanguageLabel);
    gtk_check_button_set_active(GTK_CHECK_BUTTON(cbMath), s.mathEnabled);
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(spinMathScale), s.mathScale);
    gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(textPreamble)), s.mathPreamble.c_str(), -1);
    gtk_check_button_set_active(GTK_CHECK_BUTTON(cbMedia), s.mediaEnabled);
    gtk_entry_set_text(GTK_ENTRY(entryManimCommand), s.manimCommand.c_str());
    const std::string manim = xoj::markdown::media::manimProgramPath(s.manimCommand);
    const std::string mediaStatus =
            manim.empty() ? std::string(_("Manim was not found: install it with \"pip install manim\" (Python), or "
                                          "change the command."))
                          : FS(_F("Manim scenes are rendered with {1}. Ctrl+click a video to play it in place.") %
                               manim);
    gtk_label_set_text(GTK_LABEL(labelManimStatus), mediaStatus.c_str());
    if (!gtk_combo_box_set_active_id(GTK_COMBO_BOX(comboManimQuality), s.manimQuality.c_str())) {
        gtk_combo_box_set_active_id(GTK_COMBO_BOX(comboManimQuality), "l");
    }
    loadShortcuts(s.shortcuts);
}

void MarkdownSettingsPanel::save(MarkdownSettings& s) const {
    s.enabled = gtk_check_button_get_active(GTK_CHECK_BUTTON(cbEnabled));
    const gchar* mode = gtk_combo_box_get_active_id(GTK_COMBO_BOX(comboMode));
    s.sourceMode = mode && std::string(mode) == "source";
    GdkRGBA accent;
    gtk_color_chooser_get_rgba(GTK_COLOR_CHOOSER(colorAccent), &accent);
    s.accentColor = Util::GdkRGBA_to_argb(accent);
    s.quoteDesaturation = static_cast<int>(gtk_range_get_value(GTK_RANGE(scaleQuote)));
    s.strikeDoneTasks = gtk_check_button_get_active(GTK_CHECK_BUTTON(cbStrikeTasks));
    if (auto family = xoj::util::OwnedCString::assumeOwnership(gtk_font_chooser_get_font(GTK_FONT_CHOOSER(fontCode)));
        family.get()) {
        // "Family Size": keep the family only
        PangoFontDescription* desc = pango_font_description_from_string(family.get());
        if (const char* f = pango_font_description_get_family(desc)) {
            s.codeFont = f;
        }
        pango_font_description_free(desc);
    }
#ifdef ENABLE_GTK_SOURCEVIEW
    if (auto* scheme = gtk_source_style_scheme_chooser_get_style_scheme(GTK_SOURCE_STYLE_SCHEME_CHOOSER(schemeChooser))) {
        s.codeScheme = gtk_source_style_scheme_get_id(scheme);
    }
#endif
    if (const gchar* id = gtk_combo_box_get_active_id(GTK_COMBO_BOX(comboLanguage)); id) {
        s.defaultCodeLanguage = id;
    } else {
        GtkWidget* entry = gtk_bin_get_child(GTK_BIN(comboLanguage));
        std::string lang = gtk_entry_get_text(GTK_ENTRY(entry));
        if (!lang.empty()) {
            s.defaultCodeLanguage = lang;
        }
    }
    s.showCodeLanguageLabel = gtk_check_button_get_active(GTK_CHECK_BUTTON(cbLanguageLabel));
    s.mathEnabled = gtk_check_button_get_active(GTK_CHECK_BUTTON(cbMath));
    s.mathScale = gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(spinMathScale));
    {
        GtkTextBuffer* buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(textPreamble));
        GtkTextIter start;
        GtkTextIter end;
        gtk_text_buffer_get_bounds(buffer, &start, &end);
        auto text = xoj::util::OwnedCString::assumeOwnership(gtk_text_buffer_get_text(buffer, &start, &end, false));
        s.mathPreamble = text.get() ? text.get() : "";
    }
    s.mediaEnabled = gtk_check_button_get_active(GTK_CHECK_BUTTON(cbMedia));
    if (std::string cmd = gtk_entry_get_text(GTK_ENTRY(entryManimCommand)); !cmd.empty()) {
        s.manimCommand = cmd;
    }
    if (const gchar* q = gtk_combo_box_get_active_id(GTK_COMBO_BOX(comboManimQuality)); q) {
        s.manimQuality = q;
    }

    s.shortcuts.clear();
    GtkTreeModel* model = GTK_TREE_MODEL(shortcutStore.get());
    GtkTreeIter it;
    for (bool valid = gtk_tree_model_get_iter_first(model, &it); valid; valid = gtk_tree_model_iter_next(model, &it)) {
        gchar* id = nullptr;
        guint key = 0;
        GdkModifierType mods{};
        gtk_tree_model_get(model, &it, COL_ID, &id, COL_KEY, &key, COL_MODS, &mods, -1);
        auto idStr = xoj::util::OwnedCString::assumeOwnership(id);
        std::string accel;
        if (key != 0) {
            accel = xoj::util::OwnedCString::assumeOwnership(gtk_accelerator_name(key, mods)).get();
        }
        s.shortcuts[idStr.get()] = accel;
    }
}
