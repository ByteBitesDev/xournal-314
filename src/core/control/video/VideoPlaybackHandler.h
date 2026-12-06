/*
 * Xournal++
 *
 * Plays a video in place on a page: the frames are drawn by an overlay view over the video's poster, with a control
 * bar (play/pause, scrub bar, time, mute, loop). Only one video plays at a time in the whole application.
 *
 * @license GNU GPLv2 or later
 */

#pragma once

#include <functional>
#include <memory>
#include <string>

#include "control/video/VideoEngine.h"
#include "model/OverlayBase.h"
#include "util/Rectangle.h"
#include "util/raii/CairoWrappers.h"
#include "view/View.h"

#include "filesystem.h"

class Element;
class XojPageView;
struct KeyEvent;

namespace xoj::view {
class OverlayView;
class Repaintable;
}  // namespace xoj::view

class VideoPlaybackHandler final: public OverlayBase {
public:
    /// @param rect Where the video is shown, in page coordinates
    /// @param host The element showing the poster (a video Image, or a Text with a video embed). Elements stacked
    ///             above it stay drawn over the playing video. Only compared by address, never dereferenced unless
    ///             it is still on the page.
    VideoPlaybackHandler(XojPageView* pageView, const fs::path& path, const xoj::util::Rectangle<double>& rect,
                         const Element* host);
    ~VideoPlaybackHandler() override;

    /// Non-empty if the video cannot be played
    const std::string& getError() const;

    bool contains(double x, double y) const;
    /// True if (x, y) is on the control bar (play/pause, scrub bar, mute, loop)
    bool isOnControls(double x, double y, double zoom) const;
    void onButtonPress(double x, double y, double zoom);
    void onMotion(double x, double y, double zoom);
    void onButtonRelease(double x, double y, double zoom);
    bool isDragging() const { return dragging; }
    /// Space: play/pause, Left/Right: -/+ 5 s. Returns true if the key was used.
    bool onKeyPress(const KeyEvent& event);

    auto createView(xoj::view::Repaintable* parent) const -> std::unique_ptr<xoj::view::OverlayView>;

    // Read by the view
    const xoj::util::Rectangle<double>& getRect() const { return rect; }
    xoj::util::CairoSurfaceSPtr getFrame() const;
    double getPosition() const;
    double getDuration() const;
    bool isPlaying() const;
    bool getLoop() const;
    bool isMuted() const;

    struct Layout {
        xoj::util::Rectangle<double> bar;
        xoj::util::Rectangle<double> play;
        xoj::util::Rectangle<double> track;  ///< width 0 if there is no room
        xoj::util::Rectangle<double> time;   ///< width 0 if there is no room
        xoj::util::Rectangle<double> mute;
        xoj::util::Rectangle<double> loop;
        double unit;  ///< One screen pixel, in page coordinates
    };
    Layout layout(double zoom) const;

    /**
     * Calls `f` (with the document read-locked) for every visible element stacked above the host element that
     * overlaps the video, bottom to top.
     * @return false if the host element is no longer on the page (deleted, moved into a selection...): the video should
     *         then not be drawn, and playback is stopped
     */
    bool forEachElementAbove(const std::function<void(const Element*)>& f) const;
    /// How the page draws its elements (Play tool fading, highlighter operator), so the covering elements match it
    xoj::view::Context renderContext(cairo_t* cr) const;

    /// Stops the video playing anywhere in the application, if any
    static void stopActive();

private:
    void repaint() const;
    void seekToTrack(double x, const Layout& l);
    void togglePlay();

private:
    XojPageView* pageView;
    fs::path path;
    xoj::util::Rectangle<double> rect;
    const Element* host;
    std::unique_ptr<xoj::video::Player> player;
    bool dragging = false;
    mutable bool stopScheduled = false;
    std::shared_ptr<bool> alive = std::make_shared<bool>(true);

    static VideoPlaybackHandler* active;
};
