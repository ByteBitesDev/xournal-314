/*
 * Xournal++
 *
 * Searchable popover listing the programming languages of Markdown code blocks
 *
 * @license GNU GPLv2 or later
 */

#pragma once

#include <functional>  // for function
#include <string>      // for string

#include <gtk/gtk.h>

namespace CodeLanguagePicker {
/**
 * Shows the picker pointing at `rect` (in `relativeTo` coordinates). `onChosen` receives the language id.
 * The popover destroys itself when closed.
 */
void show(GtkWidget* relativeTo, const GdkRectangle& rect, const std::string& current,
          std::function<void(const std::string&)> onChosen);
}  // namespace CodeLanguagePicker
