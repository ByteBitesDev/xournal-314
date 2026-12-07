/*
 * Xournal++
 *
 * Displays a Image Element
 *
 * @author Xournal++ Team
 * https://github.com/xournalpp/xournalpp
 *
 * @license GNU GPLv2 or later
 */

#pragma once

#include <cairo.h>

#include "util/Rectangle.h"

#include "View.h"

class Image;

class xoj::view::ImageView: public xoj::view::ElementView {
public:
    ImageView(const Image* image);
    virtual ~ImageView();

    /**
     * Draws an Image element
     */
    void draw(const Context& ctx) const override;

    /// Round "play" badge centered in the given rectangle (page coordinates)
    static void drawPlayBadge(cairo_t* cr, const xoj::util::Rectangle<double>& rect);
    /// Small globe in the top right corner of a web box
    static void drawWebBadge(cairo_t* cr, const xoj::util::Rectangle<double>& rect);

private:
    const Image* image;
};
