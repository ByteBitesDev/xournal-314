#include "MediaRenderer.h"

#include <algorithm>           // for max, min
#include <condition_variable>  // for condition_variable
#include <deque>               // for deque
#include <fstream>             // for ofstream
#include <list>                // for list
#include <optional>            // for optional
#include <regex>               // for regex_search
#include <sstream>             // for istringstream
#include <thread>              // for thread
#include <unordered_map>       // for unordered_map
#include <unordered_set>       // for unordered_set
#include <utility>             // for move, pair
#include <vector>              // for vector

#include <gio/gio.h>
#include <glib.h>

#include "control/video/VideoEngine.h"
#include "model/Document.h"
#include "model/Layer.h"
#include "model/Text.h"
#include "model/XojPage.h"
#include "util/PathUtil.h"
#include "util/StringUtils.h"
#include "util/Util.h"
#include "util/i18n.h"
#include "util/raii/CStringWrapper.h"
#include "util/raii/GLibGuards.h"
#include "util/raii/GObjectSPtr.h"

#include "MarkdownRender.h"
#include "MarkdownText.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>  // for GetLongPathNameW
#undef ERROR          // wingdi.h macro, clashes with Result::State::ERROR
#endif

namespace xoj::markdown::media {

namespace {

/// Expands Windows 8.3 short names (C:/Users/PERMUT~1/...): TeX treats `~` as an active character, so Manim's
/// MathTex/Tex compile fails ("latex failed but did not produce a log file") in such a folder.
fs::path longPath(const fs::path& p) {
#ifdef _WIN32
    const std::wstring in = p.wstring();
    const DWORD n = GetLongPathNameW(in.c_str(), nullptr, 0);
    if (n > 0) {
        std::wstring out(n, L'\0');
        const DWORD len = GetLongPathNameW(in.c_str(), out.data(), n);
        if (len > 0 && len < n) {
            out.resize(len);
            return fs::path(out);
        }
    }
#endif
    return p;
}

constexpr size_t CACHE_SIZE = 64;
constexpr int MAX_POSTER_WIDTH = 1280;
constexpr double VIDEO_POSTER_TIME = 0.5;  ///< Seconds into the video
constexpr const char* CACHE_VERSION = "xpp-media-1";

struct Job {
    std::string key;
    std::function<Result()> run;
};

struct Worker {
    std::deque<Job> jobs;
    std::thread thread;
};

struct Engine {
    std::mutex mutex;
    std::list<std::pair<std::string, Result>> lru;  ///< Most recently used first
    std::unordered_map<std::string, std::list<std::pair<std::string, Result>>::iterator> index;

    Worker videoWorker;
    Worker manimWorker;
    std::condition_variable wakeUp;
    bool stopping = false;
    xoj::util::GObjectSPtr<GCancellable> cancellable{g_cancellable_new(), xoj::util::adopt};

    std::function<void()> onReady;
    fs::path documentDir;

    /// Requires the mutex
    void store(const std::string& key, Result r) {
        if (auto it = index.find(key); it != index.end()) {
            it->second->second = std::move(r);
            lru.splice(lru.begin(), lru, it->second);
            return;
        }
        lru.emplace_front(key, std::move(r));
        index[key] = lru.begin();
        while (lru.size() > CACHE_SIZE && lru.back().second.state != Result::State::PENDING) {
            index.erase(lru.back().first);
            lru.pop_back();
        }
    }

    /// Requires the mutex
    std::optional<Result> find(const std::string& key) {
        auto it = index.find(key);
        if (it == index.end()) {
            return std::nullopt;
        }
        lru.splice(lru.begin(), lru, it->second);
        return it->second->second;
    }
};

/// Never destroyed: the worker threads may still be running when the program exits
Engine& engine() {
    static auto* e = new Engine;
    return *e;
}

fs::path diskCacheBase(const char* folder, const std::string& key) {
    std::string salted = std::string(CACHE_VERSION) + '\x1f' + key;
    auto hash = xoj::util::OwnedCString::assumeOwnership(
            g_compute_checksum_for_string(G_CHECKSUM_SHA256, salted.c_str(), static_cast<gssize>(salted.size())));
    return Util::getCacheSubfolder(folder) / std::string(hash.get());
}

std::string pathString(const fs::path& p) { return std::string(char_cast(p.u8string())); }

/// A poster from a decoded frame (downscaled if it is very large)
std::shared_ptr<Media> makeMedia(xoj::util::CairoSurfaceSPtr surface, const fs::path& video) {
    int w = cairo_image_surface_get_width(surface.get());
    int h = cairo_image_surface_get_height(surface.get());
    if (w <= 0 || h <= 0) {
        return nullptr;
    }
    if (w > MAX_POSTER_WIDTH) {
        const int nh = std::max(1, h * MAX_POSTER_WIDTH / w);
        xoj::util::CairoSurfaceSPtr scaled(cairo_image_surface_create(CAIRO_FORMAT_RGB24, MAX_POSTER_WIDTH, nh),
                                           xoj::util::adopt);
        cairo_t* cr = cairo_create(scaled.get());
        cairo_scale(cr, static_cast<double>(MAX_POSTER_WIDTH) / w, static_cast<double>(nh) / h);
        cairo_set_source_surface(cr, surface.get(), 0, 0);
        cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_GOOD);
        cairo_paint(cr);
        cairo_destroy(cr);
        surface = std::move(scaled);
        w = MAX_POSTER_WIDTH;
        h = nh;
    }
    auto m = std::make_shared<Media>();
    m->poster = std::move(surface);
    m->width = w;
    m->height = h;
    m->video = video;
    return m;
}

std::shared_ptr<Media> loadPoster(const fs::path& png, const fs::path& video) {
    std::error_code ec;
    if (!fs::exists(png, ec) || !fs::exists(video, ec)) {
        return nullptr;
    }
    xoj::util::CairoSurfaceSPtr s(cairo_image_surface_create_from_png(pathString(png).c_str()), xoj::util::adopt);
    if (cairo_surface_status(s.get()) != CAIRO_STATUS_SUCCESS) {
        return nullptr;
    }
    return makeMedia(std::move(s), video);
}

void savePoster(const fs::path& png, cairo_surface_t* poster) {
    const std::string data = xoj::video::encodePng(poster);
    try {
        const fs::path tmp = fs::path(png).replace_extension(".tmp");
        {
            std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
            out.write(data.data(), static_cast<std::streamsize>(data.size()));
        }
        fs::rename(tmp, png);  // A complete .png only
    } catch (const fs::filesystem_error& e) {
        g_warning("Could not cache a video poster: %s", e.what());
    }
}

// ----------------------------------------------------------------------------------------------------------------
// Video files

struct VideoKey {
    std::string key;
    fs::path path;
    bool exists = false;
};

VideoKey videoKey(const std::string& rawPath) {
    VideoKey k;
    k.path = resolve(rawPath);
    std::error_code ec;
    auto size = fs::file_size(k.path, ec);
    if (ec) {
        return k;
    }
    auto mtime = fs::last_write_time(k.path, ec);
    k.exists = true;
    k.key = "V\x1f" + pathString(k.path) + '\x1f' + std::to_string(size) + '\x1f' +
            std::to_string(mtime.time_since_epoch().count());
    return k;
}

Result renderVideoPoster(const std::string& key, const fs::path& path) {
    std::string error;
    auto frame = xoj::video::extractFrame(path, VIDEO_POSTER_TIME, error);
    if (!frame) {
        return Result{Result::State::ERROR, nullptr, error};
    }
    auto m = makeMedia(std::move(frame->surface), path);
    if (!m) {
        return Result{Result::State::ERROR, nullptr, _("The video has no picture")};
    }
    savePoster(fs::path(diskCacheBase("video", key)).replace_extension(".png"), m->poster.get());
    return Result{Result::State::READY, std::move(m), {}};
}

// ----------------------------------------------------------------------------------------------------------------
// Manim scenes

std::string manimKey(const std::string& source, const Style& style) {
    return "M\x1f" + style.manimCommand + '\x1f' + style.manimQuality + '\x1f' + source;
}

/// The name of the first Scene class of the source, or an empty string
std::string findSceneName(const std::string& source) {
    static const std::regex re(R"(class\s+([A-Za-z_][A-Za-z0-9_]*)\s*\(([^)]*)\))");
    for (auto it = std::sregex_iterator(source.begin(), source.end(), re); it != std::sregex_iterator(); ++it) {
        if ((*it)[2].str().find("Scene") != std::string::npos) {
            return (*it)[1].str();
        }
    }
    return {};
}

std::string replaceAll(std::string s, const std::string& from, const std::string& to) {
    for (size_t pos = 0; (pos = s.find(from, pos)) != std::string::npos; pos += to.size()) {
        s.replace(pos, from.size(), to);
    }
    return s;
}

std::string shellQuote(const std::string& s) {
    auto q = xoj::util::OwnedCString::assumeOwnership(g_shell_quote(s.c_str()));
    return q.get();
}

/// The last meaningful line of the Manim output (without terminal escape sequences)
std::string lastErrorLine(const std::string& log) {
    static const std::regex ansi(R"(\x1b\[[0-9;?]*[A-Za-z])");
    const std::string clean = std::regex_replace(log, ansi, "");
    std::istringstream in(clean);
    std::string line;
    std::string last;
    std::string lastError;
    while (std::getline(in, line)) {
        // Strip the box drawing of rich tracebacks and blanks
        size_t a = line.find_first_not_of(" \t\r\xe2\x94\x82\xe2\x95\xad\xe2\x95\xb0\xe2\x94\x80");
        if (a == std::string::npos) {
            continue;
        }
        line = line.substr(a);
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) {
            line.pop_back();
        }
        if (line.empty()) {
            continue;
        }
        last = line;
        if (line.find("Error") != std::string::npos || line.find("error:") != std::string::npos) {
            lastError = line;
        }
    }
    std::string res = lastError.empty() ? last : lastError;
    if (res.size() > 300) {
        res = res.substr(0, 300) + "…";
    }
    return res.empty() ? std::string(_("Manim failed")) : res;
}

/**
 * Splits a command into arguments. A first argument "manim" that is not in PATH (pip often installs the script in a
 * per-user folder that is not in PATH) is replaced by "py -m manim" (Windows Python launcher) or "python3 -m manim".
 */
std::vector<std::string> commandArgs(const std::string& command) {
    std::vector<std::string> args;
    gint argc = 0;
    gchar** argv = nullptr;
    if (!g_shell_parse_argv(command.c_str(), &argc, &argv, nullptr)) {
        return args;
    }
    for (gint i = 0; i < argc; i++) {
        args.emplace_back(argv[i]);
    }
    g_strfreev(argv);
    auto inPath = [](const std::string& prog) {
        auto p = xoj::util::OwnedCString::assumeOwnership(g_find_program_in_path(prog.c_str()));
        return p ? std::string(p.get()) : std::string();
    };
    if (!args.empty() && (args[0] == "manim" || args[0] == "manimce") && inPath(args[0]).empty()) {
        for (const char* python: {"py", "python3"}) {
            if (!inPath(python).empty()) {
                args[0] = "manim";
                args.insert(args.begin(), {python, "-m"});
                break;
            }
        }
    }
    return args;
}

/// The rendered video in the media folder (the most recent .mp4, without the partial movie files)
std::optional<fs::path> findRenderedVideo(const fs::path& mediaDir) {
    std::optional<fs::path> best;
    fs::file_time_type bestTime{};
    std::error_code ec;
    for (auto it = fs::recursive_directory_iterator(mediaDir, ec); !ec && it != fs::recursive_directory_iterator();
         it.increment(ec)) {
        const auto& p = it->path();
        if (p.extension() != ".mp4" || pathString(p).find("partial_movie_files") != std::string::npos) {
            continue;
        }
        auto t = fs::last_write_time(p, ec);
        if (!best || t > bestTime) {
            best = p;
            bestTime = t;
        }
    }
    return best;
}

Result renderManim(const std::string& key, const std::string& source, const std::string& command,
                   const std::string& quality, GCancellable* cancellable) {
    auto fail = [](std::string msg) { return Result{Result::State::ERROR, nullptr, std::move(msg)}; };

    const std::string scene = findSceneName(source);
    if (scene.empty()) {
        return fail(_("No Scene class found (e.g. class Demo(Scene): ...)"));
    }

    const fs::path base = diskCacheBase("manim", key);
    const std::string hash = pathString(base.filename());
    const fs::path dir = longPath(Util::getTmpDirSubfolder(fs::path("md-manim") / hash));
    const fs::path mediaDir = dir / "media";
    std::error_code ec;
    fs::remove_all(mediaDir, ec);
    const fs::path file = dir / "scene.py";
    {
        std::ofstream out(file, std::ios::binary | std::ios::trunc);
        if (source.find("import") == std::string::npos) {
            out << "from manim import *\n\n";
        }
        out << source << '\n';
    }

    std::string cmd = command;
    cmd = replaceAll(cmd, "{file}", shellQuote(file.generic_string()));
    cmd = replaceAll(cmd, "{scene}", shellQuote(scene));
    cmd = replaceAll(cmd, "{media}", shellQuote(mediaDir.generic_string()));
    cmd = replaceAll(cmd, "{quality}", quality);

    std::vector<std::string> args = commandArgs(cmd);
    if (args.empty()) {
        return fail(FS(_F("Invalid Manim command: {1}") % cmd));
    }
    std::vector<const gchar*> argv;
    for (const auto& a: args) {
        argv.push_back(a.c_str());
    }
    argv.push_back(nullptr);
    xoj::util::GErrorGuard err{};
    xoj::util::GObjectSPtr<GSubprocessLauncher> launcher(
            g_subprocess_launcher_new(
                    static_cast<GSubprocessFlags>(G_SUBPROCESS_FLAGS_STDOUT_PIPE | G_SUBPROCESS_FLAGS_STDERR_PIPE)),
            xoj::util::adopt);
    g_subprocess_launcher_set_cwd(launcher.get(), pathString(dir).c_str());
    g_subprocess_launcher_setenv(launcher.get(), "PYTHONIOENCODING", "utf-8", true);
    g_subprocess_launcher_setenv(launcher.get(), "NO_COLOR", "1", true);
    g_subprocess_launcher_setenv(launcher.get(), "TERM", "dumb", true);
    xoj::util::GObjectSPtr<GSubprocess> proc(
            g_subprocess_launcher_spawnv(launcher.get(), argv.data(), xoj::util::out_ptr(err)), xoj::util::adopt);
    const std::string program = args[0];
    if (!proc) {
        return fail(FS(_F("Could not run Manim ({1}): {2}. Install it with \"pip install manim\" or change the command "
                          "in the Markdown preferences.") %
                       program % (err ? err->message : "?")));
    }

    GBytes* out = nullptr;
    GBytes* errOut = nullptr;
    const bool communicated =
            g_subprocess_communicate(proc.get(), nullptr, cancellable, &out, &errOut, xoj::util::out_ptr(err));
    std::string log;
    for (GBytes* bytes: {out, errOut}) {  // stdout, then stderr (where Python writes its tracebacks)
        if (bytes) {
            gsize size = 0;
            const auto* data = static_cast<const char*>(g_bytes_get_data(bytes, &size));
            log.append(data ? data : "", size);
            g_bytes_unref(bytes);
        }
    }
    if (!communicated) {
        g_subprocess_force_exit(proc.get());
        if (cancellable && g_cancellable_is_cancelled(cancellable)) {
            return Result{};  // PENDING: not stored
        }
        return fail(err ? err->message : "Manim failed");
    }
    g_debug("Manim output (scene %s):\n%s", scene.c_str(), log.c_str());
    if (!g_subprocess_get_successful(proc.get())) {
        return fail(lastErrorLine(log));
    }

    auto rendered = findRenderedVideo(mediaDir);
    if (!rendered) {
        return fail(_("Manim produced no video"));
    }
    const fs::path mp4 = fs::path(base).replace_extension(".mp4");
    fs::copy_file(*rendered, mp4, fs::copy_options::overwrite_existing, ec);
    if (ec) {
        return fail(FS(_F("Could not store the rendered video: {1}") % ec.message()));
    }
    fs::remove_all(mediaDir, ec);

    std::string error;
    auto frame = xoj::video::extractFrame(mp4, -1, error);  // The last frame
    if (!frame) {
        return fail(error);
    }
    auto m = makeMedia(std::move(frame->surface), mp4);
    if (!m) {
        return fail(_("The video has no picture"));
    }
    savePoster(fs::path(base).replace_extension(".png"), m->poster.get());
    return Result{Result::State::READY, std::move(m), {}};
}

// ----------------------------------------------------------------------------------------------------------------
// Workers

void notifyReady() {
    std::function<void()> callback;
    {
        std::lock_guard lock(engine().mutex);
        callback = engine().onReady;
    }
    if (callback) {
        callback();
    }
}

void workerLoop(Worker* w) {
    Engine& e = engine();
    while (true) {
        Job job;
        {
            std::unique_lock lock(e.mutex);
            e.wakeUp.wait(lock, [&e, w] { return e.stopping || !w->jobs.empty(); });
            if (e.stopping) {
                return;
            }
            job = std::move(w->jobs.front());
            w->jobs.pop_front();
            // Skip jobs done meanwhile (by prefetch())
            if (auto known = e.index.find(job.key);
                known != e.index.end() && known->second->second.state != Result::State::PENDING) {
                continue;
            }
        }
        Result r = job.run();
        {
            std::lock_guard lock(e.mutex);
            if (e.stopping) {
                return;
            }
            if (r.state != Result::State::PENDING) {
                e.store(job.key, std::move(r));
            }
        }
        Util::execInUiThread([]() { notifyReady(); });
    }
}

/// Memory cache, then disk cache, then queue the job
Result lookup(Worker& w, const std::string& key, const std::function<std::shared_ptr<Media>()>& fromDisk,
              std::function<Result()> job) {
    Engine& e = engine();
    {
        std::lock_guard lock(e.mutex);
        if (auto r = e.find(key); r) {
            return *r;
        }
    }
    auto media = fromDisk();

    std::lock_guard lock(e.mutex);
    if (auto r = e.find(key); r) {
        return *r;
    }
    if (media) {
        Result r{Result::State::READY, std::move(media), {}};
        e.store(key, r);
        return r;
    }
    if (e.stopping) {
        return Result{};
    }
    e.store(key, Result{});
    w.jobs.push_back({key, std::move(job)});
    if (!w.thread.joinable()) {
        w.thread = std::thread(workerLoop, &w);
    }
    e.wakeUp.notify_all();
    return Result{};
}

/// Synchronous version of lookup() (for exports)
void ensure(const std::string& key, const std::function<std::shared_ptr<Media>()>& fromDisk,
            const std::function<Result()>& job) {
    Engine& e = engine();
    {
        std::lock_guard lock(e.mutex);
        if (auto r = e.find(key); r && r->state != Result::State::PENDING) {
            return;
        }
    }
    Result r;
    if (auto media = fromDisk(); media) {
        r = Result{Result::State::READY, std::move(media), {}};
    } else {
        r = job();
    }
    if (r.state != Result::State::PENDING) {
        std::lock_guard lock(e.mutex);
        e.store(key, std::move(r));
    }
}

}  // namespace

// ----------------------------------------------------------------------------------------------------------------

Result lookupVideo(const std::string& path) {
    VideoKey k = videoKey(path);
    if (!k.exists) {
        return Result{Result::State::ERROR, nullptr, FS(_F("Video not found: {1}") % k.path.u8string())};
    }
    const fs::path png = fs::path(diskCacheBase("video", k.key)).replace_extension(".png");
    return lookup(
            engine().videoWorker, k.key, [png, video = k.path]() { return loadPoster(png, video); },
            [key = k.key, video = k.path]() { return renderVideoPoster(key, video); });
}

Result lookupManim(const std::string& source, const Style& style) {
    std::string key = manimKey(source, style);
    const fs::path base = diskCacheBase("manim", key);
    return lookup(
            engine().manimWorker, key,
            [base]() {
                return loadPoster(fs::path(base).replace_extension(".png"), fs::path(base).replace_extension(".mp4"));
            },
            [key, source, cmd = style.manimCommand, q = style.manimQuality]() {
                return renderManim(key, source, cmd, q, engine().cancellable.get());
            });
}

void prefetch(const Document& doc) {
    auto style = getStyle();
    if (!style->enabled || !style->mediaEnabled) {
        return;
    }
    std::unordered_set<std::string> seen;
    for (size_t p = 0; p < doc.getPageCount(); p++) {
        auto page = doc.getPage(p);
        for (const Layer* layer: page->getLayersView()) {
            for (const Element* e: layer->getElementsView()) {
                if (e->getType() != ELEMENT_TEXT) {
                    continue;
                }
                const std::string& text = static_cast<const Text*>(e)->getText();
                const Parsed parsed = parse(text);
                for (const auto& em: parsed.embeds) {
                    VideoKey k = videoKey(em.path);
                    if (!k.exists || !seen.insert(k.key).second) {
                        continue;
                    }
                    const fs::path png = fs::path(diskCacheBase("video", k.key)).replace_extension(".png");
                    ensure(
                            k.key, [&]() { return loadPoster(png, k.path); },
                            [&]() { return renderVideoPoster(k.key, k.path); });
                }
                for (const auto& b: parsed.blocks) {
                    if (b.type != Block::Type::CODE || !isManimLanguage(b.info) || !b.closed ||
                        b.lastLine < b.firstLine + 2) {
                        continue;
                    }
                    const size_t start = parsed.lines[b.firstLine + 1].range.start;
                    const size_t end = parsed.lines[b.lastLine - 1].range.end;
                    const std::string source = text.substr(start, end - start);
                    const std::string key = manimKey(source, *style);
                    if (!seen.insert(key).second) {
                        continue;
                    }
                    const fs::path base = diskCacheBase("manim", key);
                    ensure(
                            key,
                            [&]() {
                                return loadPoster(fs::path(base).replace_extension(".png"),
                                                  fs::path(base).replace_extension(".mp4"));
                            },
                            [&]() {
                                return renderManim(key, source, style->manimCommand, style->manimQuality, nullptr);
                            });
                }
            }
        }
    }
}

void setOnReady(std::function<void()> callback) {
    std::lock_guard lock(engine().mutex);
    engine().onReady = std::move(callback);
}

void setDocumentDirectory(const fs::path& dir) {
    std::lock_guard lock(engine().mutex);
    engine().documentDir = dir;
}

fs::path resolve(const std::string& path) {
    fs::path p(std::u8string(path.begin(), path.end()));
    if (p.is_absolute()) {
        return p.lexically_normal();
    }
    fs::path dir;
    {
        std::lock_guard lock(engine().mutex);
        dir = engine().documentDir;
    }
    if (dir.empty()) {
        std::error_code ec;
        dir = fs::current_path(ec);
    }
    return (dir / p).lexically_normal();
}

std::string manimProgramPath(const std::string& command) {
    auto args = commandArgs(command);
    if (args.empty()) {
        return {};
    }
    auto p = xoj::util::OwnedCString::assumeOwnership(g_find_program_in_path(args[0].c_str()));
    if (!p) {
        return {};
    }
    std::string res = p.get();
    for (size_t i = 1; i < args.size() && i < 3 && args[i - 1] != "manim"; i++) {
        res += " " + args[i];  // e.g. "C:\Windows\py.exe -m manim"
    }
    return res;
}

void shutdown() {
    Engine& e = engine();
    {
        std::lock_guard lock(e.mutex);
        e.stopping = true;
        e.onReady = nullptr;
    }
    g_cancellable_cancel(e.cancellable.get());
    e.wakeUp.notify_all();
    for (Worker* w: {&e.videoWorker, &e.manimWorker}) {
        if (w->thread.joinable()) {
            w->thread.join();
        }
    }
}

}  // namespace xoj::markdown::media
