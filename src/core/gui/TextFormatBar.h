/*
 * Xournal++
 *
 * Floating format bar shown above the text box under edition (right of the move handle):
 * font family, text alignment, justification and font size.
 *
 * @license GNU GPLv2 or later
 */

#pragma once

#include <memory>  // for unique_ptr
#include <string>  // for string

#include <gdk/gdk.h>  // for GdkRectangle
#include <gtk/gtk.h>  // for GtkSpinButton

#include "util/Point.h"

class Control;
class TextEditor;
class FlyingClickableIcon;
class XojFont;

class TextFormatBar {
public:
    TextFormatBar(Control* control, TextEditor* editor);
    ~TextFormatBar();

    /**
     * Places the bar right of the move handle, a little above the top-left corner of the text box.
     * If the bar would cover `avoid` (the wrap handle), it is lifted above it.
     * All coordinates are widget coordinates.
     */
    void setPosition(xoj::util::Point<int> textTopLeft, const GdkRectangle& avoid);

    /// Shows the family and size of `font` (does not change the font)
    void showFont(const XojFont& font);

private:
    void onSizeChanged();
    void applyFamily(const std::string& family);
    void fillFontList();  ///< Lazily fills the font family popover
    void returnFocus();   ///< Gives the keyboard back to the text

    Control* control;
    TextEditor* editor;
    std::unique_ptr<FlyingClickableIcon> bar;
    GtkSpinButton* sizeSpin = nullptr;
    GtkLabel* familyLabel = nullptr;
    GtkPopover* familyPopover = nullptr;
    GtkListBox* familyList = nullptr;
    GtkSearchEntry* familySearch = nullptr;
    std::string shownFamily;
    bool updating = false;  ///< True while the widgets are set programmatically

    static constexpr int GAP = 10;     ///< Gap between the move handle and the bar, in pixels
    static constexpr int LIFT = 10;    ///< Space between the bar and the top of the text box, in pixels
};
