/*
 * Xournal++
 *
 * "Markdown" tab of the preferences dialog
 *
 * @license GNU GPLv2 or later
 */

#pragma once

#include <gtk/gtk.h>

#include "control/settings/MarkdownSettings.h"
#include "util/raii/GObjectSPtr.h"

class MarkdownSettingsPanel {
public:
    MarkdownSettingsPanel();
    MarkdownSettingsPanel(const MarkdownSettingsPanel&) = delete;
    MarkdownSettingsPanel& operator=(const MarkdownSettingsPanel&) = delete;

    GtkWidget* getPanel() const { return panel.get(); }

    void load(const MarkdownSettings& settings);
    void save(MarkdownSettings& settings) const;

private:
    void buildShortcutList(GtkBox* box);
    void loadShortcuts(const std::map<std::string, std::string>& shortcuts);
    void onAccelEdited(const gchar* path, guint key, GdkModifierType mods);
    void onAccelCleared(const gchar* path);

    xoj::util::WidgetSPtr panel;

    GtkWidget* cbEnabled = nullptr;
    GtkWidget* comboMode = nullptr;
    GtkWidget* colorAccent = nullptr;
    GtkWidget* scaleQuote = nullptr;
    GtkWidget* cbStrikeTasks = nullptr;
    GtkWidget* fontCode = nullptr;
    GtkWidget* schemeChooser = nullptr;
    GtkWidget* comboLanguage = nullptr;
    GtkWidget* cbLanguageLabel = nullptr;
    GtkWidget* cbMath = nullptr;
    GtkWidget* spinMathScale = nullptr;
    GtkWidget* textPreamble = nullptr;  ///< GtkTextView
    GtkWidget* cbMedia = nullptr;
    GtkWidget* entryManimCommand = nullptr;
    GtkWidget* comboManimQuality = nullptr;
    GtkWidget* labelManimStatus = nullptr;

    xoj::util::GObjectSPtr<GtkListStore> shortcutStore;
};
