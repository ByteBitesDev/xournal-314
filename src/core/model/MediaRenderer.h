/*
 * Xournal++
 *
 * Videos of Markdown Text elements: ![alt](clip.mp4) embeds and ```manim code blocks.
 *
 * Both are shown as a poster frame (the first frames of a video, the last frame of a Manim scene) and play in place on
 * Ctrl+click. Posters are produced in the background (one worker thread for video posters, one for Manim renders), then
 * kept in a memory cache and in a disk cache (<cache>/xournalpp/video and <cache>/xournalpp/manim, which also holds the
 * rendered .mp4 files). Same design as MathRenderer.h.
 *
 * @license GNU GPLv2 or later
 */

#pragma once

#include <functional>  // for function
#include <memory>      // for shared_ptr
#include <string>      // for string

#include "util/raii/CairoWrappers.h"

#include "filesystem.h"

class Document;

namespace xoj::markdown {
struct Style;
}

namespace xoj::markdown::media {

struct Media {
    xoj::util::CairoSurfaceSPtr poster;  ///< CAIRO_FORMAT_RGB24, display aspect ratio
    int width = 0;                       ///< Of the poster, in pixels
    int height = 0;
    fs::path video;  ///< The file to play
};

struct Result {
    enum class State { READY, PENDING, ERROR } state = State::PENDING;
    std::shared_ptr<const Media> media;  ///< READY
    std::string error;                   ///< ERROR
};

/**
 * The poster of a video file. `path` is absolute or relative to the document's folder. If it is not ready, the poster
 * is queued and PENDING is returned: the onReady callback is called (in the UI thread) when it is done. Thread safe.
 */
Result lookupVideo(const std::string& path);

/// The rendered Manim scene of the source of a ```manim block. Same behaviour as lookupVideo(). Thread safe.
Result lookupManim(const std::string& source, const Style& style);

/// Renders (synchronously, on the calling thread) all the posters and Manim scenes of the document that are missing
void prefetch(const Document& doc);

/// Called in the UI thread after posters or scenes are ready
void setOnReady(std::function<void()> callback);

/// Folder of the current document: relative video paths are resolved against it. Thread safe.
void setDocumentDirectory(const fs::path& dir);
fs::path resolve(const std::string& path);

/// Path of the program of the Manim command (its first word, searched in PATH), or an empty string if not found
std::string manimProgramPath(const std::string& command);

/// Is the block info of a code block the Manim language?
inline bool isManimLanguage(const std::string& info) { return info == "manim" || info == "manim-scene"; }

/// Stops the worker threads (and running Manim renders)
void shutdown();

}  // namespace xoj::markdown::media
