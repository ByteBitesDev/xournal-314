/*
 * Xournal++
 *
 * Editing of the colour rack (the palette colours shown in the toolbar): change, rename, add and remove colours.
 * Edits are written to <config>/palettes/my-colors.gpl, which then becomes the active palette.
 *
 * @license GNU GPLv2 or later
 */

#pragma once

#include <cstddef>     // for size_t
#include <functional>  // for function
#include <string>      // for string
#include <vector>      // for vector

#include <gtk/gtk.h>  // for GdkEventButton

#include "util/Color.h"             // for Color
#include "util/raii/GObjectSPtr.h"  // for WidgetSPtr

class Control;

class ColorRack final {
public:
    explicit ColorRack(Control* control);
    ~ColorRack();
    ColorRack(const ColorRack&) = delete;
    ColorRack& operator=(const ColorRack&) = delete;

    /// Right-click menu for the rack colour at palette index `index`
    void showContextMenu(size_t index, GdkEventButton* ev);

    /// Append a colour at the end of the rack
    void append(Color c);

    /// Modal dialog with a colour wheel. `cb` is called with the chosen colour if the user presses OK.
    void pickColorDialog(Color initial, const std::string& title, std::function<void(Color)> cb);

private:
    struct Entry {
        Color color;
        std::string name;
    };

    std::vector<Entry> entries() const;
    void commit(const std::vector<Entry>& list);
    void commitText(const std::string& gpl);

    void changeColor(size_t index);
    void renameColor(size_t index);
    void addColorAfter(size_t index);
    void removeColor(size_t index);
    void resetToDefault();

    Control* control;
    xoj::util::WidgetSPtr menu;  ///< The last context menu shown
};
