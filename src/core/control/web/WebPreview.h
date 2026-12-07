/*
 * Xournal++
 *
 * Preview pictures of web boxes: the page is loaded in a hidden browser, given a moment to settle, and photographed.
 * The picture replaces the box's placeholder in place (no undo step: it is not an edit, and the insertion's undo
 * action keeps pointing at the same element).
 *
 * @license GNU GPLv2 or later
 */

#pragma once

#include <functional>
#include <string>

#include <gtk/gtk.h>

#include "model/PageRef.h"

class Control;
class Image;

namespace xoj::web {

/**
 * Loads `url` in a hidden browser with a cssWidth × cssHeight viewport and takes a screenshot once it has loaded and
 * settled. `done` gets the PNG data (empty on failure or timeout), on the UI thread.
 * @param widget Any widget of the main window
 */
void takePreview(GtkWidget* widget, const std::string& url, int cssWidth, int cssHeight,
                 std::function<void(std::string png)> done);

/// Takes a preview of the web box `img` (on `page`) and puts it in the box, if it is still there then
void updatePreview(Control* control, PageRef page, Image* img);

}  // namespace xoj::web
