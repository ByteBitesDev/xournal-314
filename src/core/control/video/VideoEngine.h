/*
 * Xournal++
 *
 * Video decoding and playback (GStreamer), used for videos placed on pages.
 *
 * Without ENABLE_VIDEO everything compiles, available() returns false and the functions fail gracefully, so posters
 * are still shown but videos cannot be played or inserted.
 *
 * @license GNU GPLv2 or later
 */

#pragma once

#include <functional>
#include <memory>
#include <optional>
#include <string>

#include <cairo.h>

#include "util/raii/CairoWrappers.h"

#include "filesystem.h"

namespace xoj::video {

/// Whether video support is compiled in and GStreamer could be initialised (initialises it on first call)
bool available();

/// File extensions treated as videos (lower case, with the dot)
bool isVideoFile(const fs::path& path);

struct Frame {
    xoj::util::CairoSurfaceSPtr surface;  ///< CAIRO_FORMAT_RGB24, with the display aspect ratio applied
    double duration = 0;                  ///< in seconds, 0 if unknown
};

/**
 * Decodes one frame of the video, synchronously (may be called from any thread).
 * @param seconds Position of the frame. Negative: the last frame.
 * @param error Set to a message on failure.
 */
std::optional<Frame> extractFrame(const fs::path& path, double seconds, std::string& error);

/// PNG encoding of a cairo surface
std::string encodePng(cairo_surface_t* surface);

/**
 * Plays a video with sound. Decoded frames are kept as cairo surfaces; the callbacks are called in the UI thread.
 * Must be created and destroyed in the UI thread.
 */
class Player {
public:
    explicit Player(const fs::path& path);
    ~Player();
    Player(const Player&) = delete;
    Player& operator=(const Player&) = delete;

    /// Empty if the pipeline could be created
    const std::string& getError() const { return error; }

    void play();
    void pause();
    bool isPlaying() const { return playing; }

    /// Seeks to the given position in seconds
    void seek(double seconds);
    double getPosition() const;
    double getDuration() const;

    void setLoop(bool loop) { this->loop = loop; }
    bool getLoop() const { return loop; }

    void setMuted(bool muted);
    bool isMuted() const { return muted; }

    /// The latest decoded frame (may be null before the first frame)
    xoj::util::CairoSurfaceSPtr getFrame() const;

    /// Called (in the UI thread) when a new frame is available
    std::function<void()> onFrame;
    /// Called (in the UI thread) when play/pause/end/loop state changed
    std::function<void()> onStateChanged;
    /// Called (in the UI thread) on a playback error. The player must not be destroyed within the callback.
    std::function<void(const std::string&)> onError;

    struct Impl;

private:
    std::shared_ptr<Impl> impl;
    std::string error;
    bool playing = false;
    bool loop = false;
    bool muted = false;
    bool ended = false;

    friend struct Impl;
};

}  // namespace xoj::video
