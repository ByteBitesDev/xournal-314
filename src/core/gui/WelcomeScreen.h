/*
 * Xournal++ (fork)
 *
 * Start screen shown over the main window when the app starts without a file (Fresh UI theme):
 * a dark-teal hero card on top of the canvas backdrop image, with New / Open / Annotate PDF and recent files.
 *
 * @license GNU GPLv2 or later
 */

#pragma once

#include <gtk/gtk.h>  // for GtkOverlay

class Control;

namespace WelcomeScreen {
/// Show the welcome screen in `overlay`. It removes and frees itself when dismissed.
void show(Control* control, GtkOverlay* overlay);
}  // namespace WelcomeScreen
