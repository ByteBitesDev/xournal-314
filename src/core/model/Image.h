/*
 * Xournal++
 *
 * An Image on the document
 *
 * @author Xournal++ Team
 * https://github.com/xournalpp/xournalpp
 *
 * @license GNU GPLv2 or later
 */

#pragma once

#include <cstddef>      // for size_t
#include <optional>     // for optional
#include <string>       // for string
#include <string_view>  // for string_view
#include <utility>      // for pair, make_pair

#include <cairo.h>                  // for cairo_surface_t, cairo_status_t
#include <gdk-pixbuf/gdk-pixbuf.h>  // for GdkPixbufFormat, GdkPixbuf

#include "util/raii/CairoWrappers.h"

#include "filesystem.h"

#include "RectangularElement.h"

class ObjectInputStream;
class ObjectOutputStream;


class Image: public RectangularElement {
public:
    Image();
    Image(const Image&) = delete;
    Image& operator=(const Image&) = delete;
    Image(Image&&) = delete;
    Image& operator=(Image&&) = delete;
    virtual ~Image();

public:
    /// Set the image data by copying the data from the provided string_view.
    void setImage(std::string_view data);

    /// Set the image data by moving the data.
    void setImage(std::string&& data);

    /// Set the image data by copying the data from the provided pixbuf.
    ///
    /// \deprecated Pass the raw image data instead.
    ///
    /// FIXME: remove this method. Currently, it is used by Control::clipboardPasteImage.
    [[deprecated]] void setImage(GdkPixbuf* img);

    /// The image is rendered lazily by default; call this method to render it.
    /// Returns std::nullopt on success, an error message on failure
    std::optional<std::string> renderBuffer() const;

    /// Returns the internal surface that contains the rendered image data.
    cairo_surface_t* getImage() const;

    auto clone() const -> ElementPtr override;

    bool hasData() const;

    /// Return a pointer to the raw data. Note that the pointer will be invalidated if the data is changed.
    const unsigned char* getRawData() const;

    /// Return the length of the raw data.
    size_t getRawDataLength() const;

    /// Returns the raw data
    inline const std::string& getBinaryData() const { return data; }

    [[maybe_unused]] GdkPixbufFormat* getImageFormat() const;

    /// Linked video: the image is then the video's poster frame (fork extension, saved as `video="..."`)
    inline const std::optional<fs::path>& getVideoPath() const { return videoPath; }
    inline bool hasVideo() const { return videoPath.has_value(); }
    void setVideoPath(std::optional<fs::path> path) { videoPath = std::move(path); }

    /// Linked web page: the image is a screenshot of it, made live in place on activation (fork extension, saved as
    /// `web="..."` and `web-width="..."`)
    inline const std::optional<std::string>& getWebUrl() const { return webUrl; }
    inline bool hasWeb() const { return webUrl.has_value(); }
    void setWebUrl(std::optional<std::string> url) { webUrl = std::move(url); }
    /// Width of the web page's layout viewport, in CSS pixels: the live page is zoomed so it fills the box
    inline int getWebWidth() const { return webWidth; }
    void setWebWidth(int w) { webWidth = w; }
    static constexpr int DEFAULT_WEB_WIDTH = 1024;
    /// What was done in the web page (JSON: scroll position, form fields, media time, Desmos graph...), restored when
    /// it is shown live again. Empty = none. Saved as `web-state="..."`.
    inline const std::string& getWebState() const { return webState; }
    void setWebState(std::string state) { webState = std::move(state); }

public:
    // Serialize interface
    void serialize(ObjectOutputStream& out) const override;
    void readSerialized(ObjectInputStream& in) override;

private:
    void calcSize() const override;

private:
    /// Temporary surface used as a render buffer.
    mutable xoj::util::raii::CairoSurfaceSPtr image;

    /// Image format information.
    mutable GdkPixbufFormat* format = nullptr;

    std::string data;

    /// Absolute path of the linked video, if this image is a video poster
    std::optional<fs::path> videoPath;

    /// URL of the linked web page, if this image is a web box
    std::optional<std::string> webUrl;
    int webWidth = DEFAULT_WEB_WIDTH;
    std::string webState;
};
