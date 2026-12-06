/*
 * Xournal++
 *
 * Draws the frames and the control bar of a video playing in place on a page
 *
 * @license GNU GPLv2 or later
 */

#pragma once

#include <cairo.h>

#include "view/overlays/OverlayView.h"

class OverlayBase;
class VideoPlaybackHandler;

namespace xoj::view {
class Repaintable;

class VideoPlaybackView final: public OverlayView {
public:
    VideoPlaybackView(const VideoPlaybackHandler* handler, Repaintable* parent);
    ~VideoPlaybackView() noexcept override;

    void draw(cairo_t* cr) const override;
    bool isViewOf(const OverlayBase* overlay) const override;

private:
    const VideoPlaybackHandler* handler;
};
}  // namespace xoj::view
