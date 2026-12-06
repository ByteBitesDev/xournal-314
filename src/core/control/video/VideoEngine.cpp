#include "VideoEngine.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstring>
#include <mutex>
#include <string_view>

#include <glib.h>

#include "util/StringUtils.h"
#include "util/Util.h"
#include "util/i18n.h"

#include "config-features.h"

#ifdef ENABLE_VIDEO
#include <gst/app/gstappsink.h>
#include <gst/gst.h>
#include <gst/video/video.h>
#endif

namespace xoj::video {

bool isVideoFile(const fs::path& path) {
    static constexpr std::array<std::string_view, 9> EXT = {".mp4", ".m4v", ".webm", ".mkv", ".mov",
                                                            ".avi", ".ogv", ".gif", ".mpg"};
    auto ext = StringUtils::toLowerCase(std::string(char_cast(path.extension().u8string())));
    return std::find(EXT.begin(), EXT.end(), ext) != EXT.end();
}

std::string encodePng(cairo_surface_t* surface) {
    std::string out;
    cairo_surface_write_to_png_stream(
            surface,
            [](void* closure, const unsigned char* data, unsigned int length) -> cairo_status_t {
                static_cast<std::string*>(closure)->append(reinterpret_cast<const char*>(data), length);
                return CAIRO_STATUS_SUCCESS;
            },
            &out);
    return out;
}

#ifdef ENABLE_VIDEO

namespace {
std::once_flag initFlag;
bool initOk = false;

constexpr const char* FRAME_CAPS = "video/x-raw,format=BGRx";

std::string toUri(const fs::path& path, std::string& error) {
    GError* err = nullptr;
    gchar* uri = gst_filename_to_uri(char_cast(path.u8string().c_str()), &err);
    if (!uri) {
        error = err ? err->message : "invalid path";
        g_clear_error(&err);
        return {};
    }
    std::string res(uri);
    g_free(uri);
    return res;
}

struct DecodedFrame {
    xoj::util::CairoSurfaceSPtr surface;
    int parN = 1;
    int parD = 1;
};

/// Copies a BGRx sample into a cairo RGB24 surface
DecodedFrame sampleToSurface(GstSample* sample) {
    DecodedFrame res;
    GstCaps* caps = gst_sample_get_caps(sample);
    GstBuffer* buffer = gst_sample_get_buffer(sample);
    GstVideoInfo info;
    if (!caps || !buffer || !gst_video_info_from_caps(&info, caps)) {
        return res;
    }
    GstVideoFrame frame;
    if (!gst_video_frame_map(&frame, &info, buffer, GST_MAP_READ)) {
        return res;
    }
    const int w = GST_VIDEO_FRAME_WIDTH(&frame);
    const int h = GST_VIDEO_FRAME_HEIGHT(&frame);
    xoj::util::CairoSurfaceSPtr surface(cairo_image_surface_create(CAIRO_FORMAT_RGB24, w, h), xoj::util::adopt);
    if (cairo_surface_status(surface.get()) == CAIRO_STATUS_SUCCESS) {
        cairo_surface_flush(surface.get());
        auto* dst = cairo_image_surface_get_data(surface.get());
        const int dstStride = cairo_image_surface_get_stride(surface.get());
        const auto* src = static_cast<const unsigned char*>(GST_VIDEO_FRAME_PLANE_DATA(&frame, 0));
        const int srcStride = GST_VIDEO_FRAME_PLANE_STRIDE(&frame, 0);
        const size_t rowBytes = static_cast<size_t>(w) * 4;
        for (int y = 0; y < h; y++) {
            std::memcpy(dst + static_cast<ptrdiff_t>(y) * dstStride, src + static_cast<ptrdiff_t>(y) * srcStride,
                        rowBytes);
        }
        cairo_surface_mark_dirty(surface.get());
        res.surface = std::move(surface);
        res.parN = std::max(1, GST_VIDEO_INFO_PAR_N(&info));
        res.parD = std::max(1, GST_VIDEO_INFO_PAR_D(&info));
    }
    gst_video_frame_unmap(&frame);
    return res;
}

std::string busError(GstElement* pipeline) {
    GstBus* bus = gst_element_get_bus(pipeline);
    std::string msg;
    if (GstMessage* m = gst_bus_pop_filtered(bus, GST_MESSAGE_ERROR); m) {
        GError* err = nullptr;
        gchar* dbg = nullptr;
        gst_message_parse_error(m, &err, &dbg);
        msg = err ? err->message : "unknown error";
        if (dbg) {
            g_debug("GStreamer: %s", dbg);
        }
        g_clear_error(&err);
        g_free(dbg);
        gst_message_unref(m);
    }
    gst_object_unref(bus);
    return msg;
}

GstElement* makeAppSink(bool forPlayback) {
    GstElement* sink = gst_element_factory_make("appsink", nullptr);
    if (!sink) {
        return nullptr;
    }
    GstCaps* caps = gst_caps_from_string(FRAME_CAPS);
    g_object_set(sink, "caps", caps, "max-buffers", 1, "drop", TRUE, "sync", forPlayback ? TRUE : FALSE, nullptr);
    gst_caps_unref(caps);
    return sink;
}
}  // namespace

bool available() {
    std::call_once(initFlag, [] {
        GError* err = nullptr;
        initOk = gst_init_check(nullptr, nullptr, &err);
        if (!initOk) {
            g_warning("GStreamer could not be initialised: %s", err ? err->message : "?");
            g_clear_error(&err);
        } else if (!gst_element_factory_find("playbin")) {
            g_warning("GStreamer 'playbin' not found (gst-plugins-base missing?): video playback disabled");
            initOk = false;
        }
    });
    return initOk;
}

std::optional<Frame> extractFrame(const fs::path& path, double seconds, std::string& error) {
    if (!available()) {
        error = _("Video support is not available (GStreamer missing)");
        return std::nullopt;
    }
    std::string uri = toUri(path, error);
    if (uri.empty()) {
        return std::nullopt;
    }

    GstElement* pipeline = gst_element_factory_make("playbin", nullptr);
    GstElement* sink = makeAppSink(false);
    GstElement* audio = gst_element_factory_make("fakesink", nullptr);
    if (!pipeline || !sink || !audio) {
        error = "GStreamer: playbin/appsink missing";
        if (pipeline) {
            gst_object_unref(pipeline);
        }
        if (sink) {
            gst_object_unref(sink);
        }
        if (audio) {
            gst_object_unref(audio);
        }
        return std::nullopt;
    }
    g_object_set(pipeline, "uri", uri.c_str(), "video-sink", sink, "audio-sink", audio, nullptr);

    auto cleanup = [&]() {
        gst_element_set_state(pipeline, GST_STATE_NULL);
        gst_object_unref(pipeline);
    };

    gst_element_set_state(pipeline, GST_STATE_PAUSED);
    if (gst_element_get_state(pipeline, nullptr, nullptr, 20 * GST_SECOND) == GST_STATE_CHANGE_FAILURE) {
        error = busError(pipeline);
        if (error.empty()) {
            error = _("The video could not be opened");
        }
        cleanup();
        return std::nullopt;
    }

    Frame result;
    gint64 dur = 0;
    if (gst_element_query_duration(pipeline, GST_FORMAT_TIME, &dur) && dur > 0) {
        result.duration = static_cast<double>(dur) / GST_SECOND;
    }

    gint64 target = 0;
    if (seconds < 0) {
        // Last frame: a little before the end (seeking exactly to the end yields no frame)
        target = dur > 0 ? std::max<gint64>(0, dur - GST_SECOND / 20) : 0;
    } else {
        target = static_cast<gint64>(seconds * GST_SECOND);
        if (dur > 0) {
            target = std::min(target, std::max<gint64>(0, dur - GST_SECOND / 20));
        }
    }
    if (target > 0) {
        gst_element_seek_simple(pipeline, GST_FORMAT_TIME,
                                static_cast<GstSeekFlags>(GST_SEEK_FLAG_FLUSH | GST_SEEK_FLAG_ACCURATE), target);
        gst_element_get_state(pipeline, nullptr, nullptr, 20 * GST_SECOND);
    }

    GstSample* sample = gst_app_sink_try_pull_preroll(GST_APP_SINK(sink), 10 * GST_SECOND);
    if (!sample) {
        error = busError(pipeline);
        if (error.empty()) {
            error = _("The video has no picture");
        }
        cleanup();
        return std::nullopt;
    }
    DecodedFrame decoded = sampleToSurface(sample);
    gst_sample_unref(sample);
    cleanup();

    if (!decoded.surface) {
        error = _("The video frame could not be decoded");
        return std::nullopt;
    }

    if (decoded.parN != decoded.parD) {
        // Apply the pixel aspect ratio so that the poster has the display size
        const int w = cairo_image_surface_get_width(decoded.surface.get());
        const int h = cairo_image_surface_get_height(decoded.surface.get());
        const int dw = std::max(1, static_cast<int>(static_cast<double>(w) * decoded.parN / decoded.parD + 0.5));
        xoj::util::CairoSurfaceSPtr scaled(cairo_image_surface_create(CAIRO_FORMAT_RGB24, dw, h), xoj::util::adopt);
        cairo_t* cr = cairo_create(scaled.get());
        cairo_scale(cr, static_cast<double>(dw) / w, 1.0);
        cairo_set_source_surface(cr, decoded.surface.get(), 0, 0);
        cairo_paint(cr);
        cairo_destroy(cr);
        decoded.surface = std::move(scaled);
    }
    result.surface = std::move(decoded.surface);
    return result;
}

struct Player::Impl {
    Player* owner = nullptr;
    GstElement* pipeline = nullptr;
    GstElement* sink = nullptr;
    guint busWatch = 0;

    mutable std::mutex frameMutex;
    xoj::util::CairoSurfaceSPtr frame;
    std::atomic<bool> repaintPending{false};

    std::weak_ptr<Impl> self;

    /// Streaming thread
    void storeSample(GstSample* sample) {
        DecodedFrame decoded = sampleToSurface(sample);
        if (!decoded.surface) {
            return;
        }
        {
            std::lock_guard lock(frameMutex);
            frame = std::move(decoded.surface);
        }
        if (!repaintPending.exchange(true)) {
            Util::execInUiThread(
                    [weak = self]() {
                        if (auto impl = weak.lock(); impl && impl->owner) {
                            impl->repaintPending = false;
                            if (impl->owner->onFrame) {
                                impl->owner->onFrame();
                            }
                        }
                    },
                    G_PRIORITY_HIGH_IDLE);
        }
    }

    static GstFlowReturn onNewSample(GstAppSink* appsink, gpointer data) {
        if (GstSample* s = gst_app_sink_pull_sample(appsink); s) {
            static_cast<Impl*>(data)->storeSample(s);
            gst_sample_unref(s);
        }
        return GST_FLOW_OK;
    }

    static GstFlowReturn onNewPreroll(GstAppSink* appsink, gpointer data) {
        if (GstSample* s = gst_app_sink_pull_preroll(appsink); s) {
            static_cast<Impl*>(data)->storeSample(s);
            gst_sample_unref(s);
        }
        return GST_FLOW_OK;
    }

    /// UI thread (default main context)
    static gboolean onBusMessage(GstBus*, GstMessage* msg, gpointer data) {
        auto* impl = static_cast<Impl*>(data);
        Player* p = impl->owner;
        if (!p) {
            return G_SOURCE_CONTINUE;
        }
        switch (GST_MESSAGE_TYPE(msg)) {
            case GST_MESSAGE_EOS:
                if (p->loop) {
                    gst_element_seek_simple(impl->pipeline, GST_FORMAT_TIME,
                                            static_cast<GstSeekFlags>(GST_SEEK_FLAG_FLUSH | GST_SEEK_FLAG_ACCURATE), 0);
                } else {
                    p->playing = false;
                    p->ended = true;
                    gst_element_set_state(impl->pipeline, GST_STATE_PAUSED);
                    if (p->onStateChanged) {
                        p->onStateChanged();
                    }
                }
                break;
            case GST_MESSAGE_ERROR: {
                GError* err = nullptr;
                gchar* dbg = nullptr;
                gst_message_parse_error(msg, &err, &dbg);
                std::string text = err ? err->message : "unknown error";
                if (dbg) {
                    g_debug("GStreamer: %s", dbg);
                }
                g_clear_error(&err);
                g_free(dbg);
                p->playing = false;
                gst_element_set_state(impl->pipeline, GST_STATE_PAUSED);
                if (p->onError) {
                    p->onError(text);
                }
                break;
            }
            case GST_MESSAGE_DURATION_CHANGED:
            case GST_MESSAGE_ASYNC_DONE:
                if (p->onStateChanged) {
                    p->onStateChanged();
                }
                break;
            default:
                break;
        }
        return G_SOURCE_CONTINUE;
    }
};

Player::Player(const fs::path& path) {
    if (!available()) {
        error = _("Video support is not available (GStreamer missing)");
        return;
    }
    if (!fs::exists(path)) {
        error = FS(_F("Video not found: {1}") % path.u8string());
        return;
    }
    std::string uri = toUri(path, error);
    if (uri.empty()) {
        return;
    }

    impl = std::make_shared<Impl>();
    impl->self = impl;
    impl->owner = this;
    impl->pipeline = gst_element_factory_make("playbin", nullptr);
    impl->sink = makeAppSink(true);
    if (!impl->pipeline || !impl->sink) {
        error = "GStreamer: playbin/appsink missing";
        if (impl->sink) {
            gst_object_unref(impl->sink);
        }
        if (impl->pipeline) {
            gst_object_unref(impl->pipeline);
        }
        impl.reset();
        return;
    }

    GstAppSinkCallbacks callbacks{};
    callbacks.new_sample = &Impl::onNewSample;
    callbacks.new_preroll = &Impl::onNewPreroll;
    gst_app_sink_set_callbacks(GST_APP_SINK(impl->sink), &callbacks, impl.get(), nullptr);

    g_object_set(impl->pipeline, "uri", uri.c_str(), "video-sink", impl->sink, nullptr);

    GstBus* bus = gst_element_get_bus(impl->pipeline);
    impl->busWatch = gst_bus_add_watch(bus, &Impl::onBusMessage, impl.get());
    gst_object_unref(bus);

    if (gst_element_set_state(impl->pipeline, GST_STATE_PAUSED) == GST_STATE_CHANGE_FAILURE) {
        error = busError(impl->pipeline);
        if (error.empty()) {
            error = _("The video could not be opened");
        }
    }
}

Player::~Player() {
    if (!impl) {
        return;
    }
    impl->owner = nullptr;
    if (impl->busWatch) {
        g_source_remove(impl->busWatch);
    }
    // Stops the streaming threads: no appsink callback is called after this
    gst_element_set_state(impl->pipeline, GST_STATE_NULL);
    gst_object_unref(impl->pipeline);  // also owns the sink
}

void Player::play() {
    if (!impl) {
        return;
    }
    if (ended) {
        ended = false;
        seek(0);
    }
    gst_element_set_state(impl->pipeline, GST_STATE_PLAYING);
    playing = true;
    if (onStateChanged) {
        onStateChanged();
    }
}

void Player::pause() {
    if (!impl) {
        return;
    }
    gst_element_set_state(impl->pipeline, GST_STATE_PAUSED);
    playing = false;
    if (onStateChanged) {
        onStateChanged();
    }
}

void Player::seek(double seconds) {
    if (!impl) {
        return;
    }
    ended = false;
    const auto t = static_cast<gint64>(std::max(0.0, seconds) * GST_SECOND);
    gst_element_seek_simple(impl->pipeline, GST_FORMAT_TIME,
                            static_cast<GstSeekFlags>(GST_SEEK_FLAG_FLUSH | GST_SEEK_FLAG_ACCURATE), t);
}

double Player::getPosition() const {
    gint64 pos = 0;
    if (impl && gst_element_query_position(impl->pipeline, GST_FORMAT_TIME, &pos) && pos >= 0) {
        return static_cast<double>(pos) / GST_SECOND;
    }
    return 0;
}

double Player::getDuration() const {
    gint64 dur = 0;
    if (impl && gst_element_query_duration(impl->pipeline, GST_FORMAT_TIME, &dur) && dur > 0) {
        return static_cast<double>(dur) / GST_SECOND;
    }
    return 0;
}

void Player::setMuted(bool m) {
    muted = m;
    if (impl) {
        g_object_set(impl->pipeline, "mute", m ? TRUE : FALSE, nullptr);
    }
}

xoj::util::CairoSurfaceSPtr Player::getFrame() const {
    if (!impl) {
        return {};
    }
    std::lock_guard lock(impl->frameMutex);
    return impl->frame;
}

#else  // ENABLE_VIDEO

bool available() { return false; }

std::optional<Frame> extractFrame(const fs::path&, double, std::string& error) {
    error = _("This build of Xournal++ has no video support");
    return std::nullopt;
}

struct Player::Impl {};

Player::Player(const fs::path&) { error = _("This build of Xournal++ has no video support"); }
Player::~Player() = default;
void Player::play() {}
void Player::pause() {}
void Player::seek(double) {}
double Player::getPosition() const { return 0; }
double Player::getDuration() const { return 0; }
void Player::setMuted(bool m) { muted = m; }
xoj::util::CairoSurfaceSPtr Player::getFrame() const { return {}; }

#endif  // ENABLE_VIDEO

}  // namespace xoj::video
