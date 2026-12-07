/*
 * Xournal++
 *
 * Draws the frame and the navigation bar of a live web box (the page itself is a native window over the canvas)
 *
 * @license GNU GPLv2 or later
 */

#pragma once

#include <cairo.h>

#include "view/overlays/OverlayView.h"

class OverlayBase;
class WebLiveHandler;

namespace xoj::view {
class Repaintable;

class WebLiveView final: public OverlayView {
public:
    WebLiveView(const WebLiveHandler* handler, Repaintable* parent);
    ~WebLiveView() noexcept override;

    void draw(cairo_t* cr) const override;
    bool isViewOf(const OverlayBase* overlay) const override;

private:
    const WebLiveHandler* handler;
};
}  // namespace xoj::view
