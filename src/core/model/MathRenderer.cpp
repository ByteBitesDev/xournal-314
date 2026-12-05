#include "MathRenderer.h"

#include <algorithm>           // for min, move
#include <condition_variable>  // for condition_variable
#include <cstdio>              // for sscanf
#include <deque>               // for deque
#include <fstream>             // for ifstream, ofstream
#include <iterator>            // for istreambuf_iterator
#include <list>                // for list
#include <optional>            // for optional
#include <sstream>             // for ostringstream
#include <thread>              // for thread
#include <unordered_map>       // for unordered_map
#include <utility>             // for move, pair
#include <variant>             // for get_if, get
#include <vector>              // for vector

#include <cairo-pdf.h>
#include <gio/gio.h>

#include "control/latex/LatexGenerator.h"
#include "control/settings/LatexSettings.h"
#include "model/Document.h"
#include "model/Layer.h"
#include "model/Text.h"
#include "model/XojPage.h"
#include "util/PathUtil.h"
#include "util/Util.h"
#include "util/i18n.h"
#include "util/raii/CStringWrapper.h"
#include "util/raii/CairoWrappers.h"
#include "util/raii/GLibGuards.h"

#include "MarkdownRender.h"
#include "MarkdownText.h"
#include "filesystem.h"

namespace xoj::markdown::math {

namespace {

constexpr size_t CACHE_SIZE = 1024;
constexpr size_t MAX_BATCH = 64;
constexpr double TEX_PT_TO_PT = 72.0 / 72.27;  ///< TeX points to PDF points
constexpr double PAD_TEX_PT = 1.0;             ///< Margin of the pages around the boxes (for the antialiasing)
constexpr const char* CACHE_VERSION = "xpp-math-1";

struct Request {
    std::string key;
    std::string tex;
    std::string preamble;
    bool display;
};

struct Engine {
    std::mutex mutex;
    std::list<std::pair<std::string, Result>> lru;  ///< Most recently used first
    std::unordered_map<std::string, std::list<std::pair<std::string, Result>>::iterator> index;

    std::deque<Request> queue;
    std::condition_variable wakeUp;
    std::thread worker;
    bool stopping = false;
    xoj::util::GObjectSPtr<GCancellable> cancellable{g_cancellable_new(), xoj::util::adopt};

    std::function<void()> onReady;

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

/// Never destroyed: the worker thread may still be running when the program exits
Engine& engine() {
    static auto* e = new Engine;
    return *e;
}

std::string makeKey(const std::string& tex, bool display, const std::string& preamble) {
    std::string key = display ? "D" : "I";
    key += '\x1f';
    key += preamble;
    key += '\x1f';
    key += tex;
    return key;
}

// ----------------------------------------------------------------------------------------------------------------
// Formulas

std::shared_ptr<Formula> loadFormula(const std::string& pdf, double width, double ascent, double descent, double pad) {
    GBytes* bytes = g_bytes_new(pdf.data(), pdf.size());
    xoj::util::GErrorGuard err{};
    xoj::util::GObjectSPtr<PopplerDocument> doc(
            poppler_document_new_from_bytes(bytes, nullptr, xoj::util::out_ptr(err)), xoj::util::adopt);
    g_bytes_unref(bytes);  // The document keeps a reference
    if (!doc || poppler_document_get_n_pages(doc.get()) < 1) {
        g_warning("Could not load a LaTeX formula: %s", err ? err->message : "no page");
        return nullptr;
    }
    auto f = std::make_shared<Formula>();
    f->width = width;
    f->ascent = ascent;
    f->descent = descent;
    f->pad = pad;
    f->page = xoj::util::GObjectSPtr<PopplerPage>(poppler_document_get_page(doc.get(), 0), xoj::util::adopt);
    f->doc = std::move(doc);
    return f;
}

cairo_status_t appendToString(void* closure, const unsigned char* data, unsigned int length) {
    static_cast<std::string*>(closure)->append(reinterpret_cast<const char*>(data), length);
    return CAIRO_STATUS_SUCCESS;
}

/// A standalone PDF of one page of a document
std::string extractPage(PopplerPage* page) {
    double w = 0;
    double h = 0;
    poppler_page_get_size(page, &w, &h);
    std::string out;
    xoj::util::CairoSurfaceSPtr surface(cairo_pdf_surface_create_for_stream(appendToString, &out, w, h),
                                        xoj::util::adopt);
    {
        xoj::util::CairoSPtr cr(cairo_create(surface.get()), xoj::util::adopt);
        poppler_page_render_for_printing(page, cr.get());
    }
    cairo_surface_finish(surface.get());
    return out;
}

// ----------------------------------------------------------------------------------------------------------------
// Disk cache

fs::path diskCacheBase(const std::string& key) {
    std::string salted = std::string(CACHE_VERSION) + '\x1f' + key;
    auto hash = xoj::util::OwnedCString::assumeOwnership(
            g_compute_checksum_for_string(G_CHECKSUM_SHA256, salted.c_str(), static_cast<gssize>(salted.size())));
    return Util::getCacheSubfolder("math") / std::string(hash.get());
}

std::optional<std::string> readFile(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    if (!in) {
        return std::nullopt;
    }
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

std::shared_ptr<Formula> loadFromDisk(const std::string& key) {
    try {
        fs::path base = diskCacheBase(key);
        auto dims = readFile(fs::path(base).replace_extension(".txt"));
        if (!dims) {
            return nullptr;
        }
        auto pdf = readFile(fs::path(base).replace_extension(".pdf"));
        double w = 0, a = 0, d = 0, pad = 0;
        if (!pdf || std::sscanf(dims->c_str(), "%lf %lf %lf %lf", &w, &a, &d, &pad) != 4) {
            return nullptr;
        }
        return loadFormula(*pdf, w, a, d, pad);
    } catch (const fs::filesystem_error&) {
        return nullptr;
    }
}

void saveToDisk(const std::string& key, const std::string& pdf, const Formula& f) {
    try {
        fs::path base = diskCacheBase(key);
        fs::path pdfPath = fs::path(base).replace_extension(".pdf");
        fs::path dimsPath = fs::path(base).replace_extension(".txt");
        fs::path tmpPath = fs::path(base).replace_extension(".tmp");
        {
            std::ofstream out(pdfPath, std::ios::binary | std::ios::trunc);
            out.write(pdf.data(), static_cast<std::streamsize>(pdf.size()));
        }
        {
            // Written last (and atomically): a .txt file means that the .pdf file is complete
            std::ofstream out(tmpPath, std::ios::trunc);
            out.imbue(std::locale::classic());
            out.precision(17);
            out << f.width << ' ' << f.ascent << ' ' << f.descent << ' ' << f.pad << '\n';
        }
        fs::rename(tmpPath, dimsPath);
    } catch (const fs::filesystem_error& e) {
        g_warning("Could not cache a LaTeX formula: %s", e.what());
    }
}

// ----------------------------------------------------------------------------------------------------------------
// Compilation

/// The formula without its blank lines (a blank line is a \par, which is an error in math mode)
std::string withoutBlankLines(const std::string& tex) {
    std::string out;
    std::istringstream in(tex);
    std::string line;
    while (std::getline(in, line)) {
        if (line.find_first_not_of(" \t\r") == std::string::npos) {
            continue;
        }
        out += line;
        out += '\n';
    }
    return out;
}

/// One document, one page per formula. The boxes' dimensions are written to tex.dims.
std::string buildTex(const std::vector<Request>& reqs) {
    std::ostringstream s;
    s << "\\documentclass[10pt]{article}\n"
         "\\usepackage{amsmath}\n"
         "\\usepackage{amssymb}\n";
    if (!reqs.empty()) {
        s << reqs.front().preamble << "\n";
    }
    s << "\\pagestyle{empty}\n"
         "\\begin{document}\n"
         "\\newwrite\\xppdims\n"
         "\\immediate\\openout\\xppdims=tex.dims\n"
         "\\pdfhorigin=0pt\n"
         "\\pdfvorigin=0pt\n"
         "\\newdimen\\xpppad\n"
         "\\xpppad="
      << PAD_TEX_PT
      << "pt\n"
         "\\def\\xppship{%\n"
         "  \\pdfpagewidth=\\dimexpr\\wd0+2\\xpppad\\relax\n"
         "  \\pdfpageheight=\\dimexpr\\ht0+\\dp0+2\\xpppad\\relax\n"
         "  \\immediate\\write\\xppdims{\\the\\wd0 \\space\\the\\ht0 \\space\\the\\dp0}%\n"
         "  \\shipout\\vbox{\\kern\\xpppad\\hbox{\\kern\\xpppad\\box0}}%\n"
         "}\n";
    for (const auto& r: reqs) {
        // Each line of the formula ends with a newline: a % comment in it cannot eat the closing $
        s << "\\setbox0=\\hbox{$" << (r.display ? "\\displaystyle " : "") << withoutBlankLines(r.tex)
          << "$}\\xppship\n";
    }
    s << "\\immediate\\closeout\\xppdims\n"
         "\\end{document}\n";
    return s.str();
}

/// The first error message of a pdflatex log
std::string firstError(const std::string& log) {
    std::istringstream in(log);
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        if (line.rfind("! ", 0) == 0) {
            return line.substr(2);
        }
    }
    return _("LaTeX error");
}

struct Compiled {
    std::string pdf;
    std::shared_ptr<Formula> formula;
};

/// Compiles a batch in one pdflatex run. nullopt on error (the log is returned in `log`).
std::optional<std::vector<Compiled>> runBatch(const std::vector<Request>& reqs, const fs::path& dir,
                                              GCancellable* cancellable, std::string& log) {
    static const LatexSettings settings = [] {
        LatexSettings s;
        s.genCmd = "pdflatex -halt-on-error -interaction=nonstopmode '{}'";
        return s;
    }();

    std::error_code ec;
    fs::remove(dir / "tex.pdf", ec);
    fs::remove(dir / "tex.dims", ec);

    LatexGenerator generator(settings);
    auto res = generator.asyncRun(dir, buildTex(reqs));
    if (auto* err = std::get_if<LatexGenerator::GenError>(&res)) {
        log = "! " + err->message;
        return std::nullopt;
    }
    xoj::util::GObjectSPtr<GSubprocess> proc(std::get<GSubprocess*>(res), xoj::util::adopt);
    GBytes* out = nullptr;
    xoj::util::GErrorGuard err{};
    // Reads the output (pdflatex blocks when its pipe is full) and waits for the end of the process
    bool communicated =
            g_subprocess_communicate(proc.get(), nullptr, cancellable, &out, nullptr, xoj::util::out_ptr(err));
    if (out) {
        gsize size = 0;
        const auto* data = static_cast<const char*>(g_bytes_get_data(out, &size));
        log.assign(data ? data : "", size);
        g_bytes_unref(out);
    }
    if (!communicated) {
        log = "! " + std::string(err ? err->message : "pdflatex failed");
        return std::nullopt;
    }
    if (!g_subprocess_get_successful(proc.get())) {
        return std::nullopt;
    }

    auto pdf = readFile(dir / "tex.pdf");
    auto dims = readFile(dir / "tex.dims");
    if (!pdf || !dims) {
        log = "! " + std::string(_("pdflatex produced no output"));
        return std::nullopt;
    }
    GBytes* bytes = g_bytes_new(pdf->data(), pdf->size());
    xoj::util::GObjectSPtr<PopplerDocument> doc(poppler_document_new_from_bytes(bytes, nullptr, nullptr),
                                                xoj::util::adopt);
    g_bytes_unref(bytes);
    if (!doc || static_cast<size_t>(poppler_document_get_n_pages(doc.get())) != reqs.size()) {
        log = "! " + std::string(_("Unexpected pdflatex output"));
        return std::nullopt;
    }

    std::vector<Compiled> result;
    std::istringstream dimsIn(*dims);
    std::string line;
    for (size_t i = 0; i < reqs.size(); i++) {
        double w = 0, h = 0, d = 0;
        if (!std::getline(dimsIn, line) || std::sscanf(line.c_str(), "%lfpt %lfpt %lfpt", &w, &h, &d) != 3) {
            log = "! " + std::string(_("Unexpected pdflatex output"));
            return std::nullopt;
        }
        xoj::util::GObjectSPtr<PopplerPage> page(poppler_document_get_page(doc.get(), static_cast<int>(i)),
                                                 xoj::util::adopt);
        Compiled c;
        c.pdf = extractPage(page.get());
        c.formula = loadFormula(c.pdf, w * TEX_PT_TO_PT, h * TEX_PT_TO_PT, d * TEX_PT_TO_PT,
                                PAD_TEX_PT * TEX_PT_TO_PT);
        if (!c.formula) {
            log = "! " + std::string(_("Unexpected pdflatex output"));
            return std::nullopt;
        }
        result.push_back(std::move(c));
    }
    return result;
}

/// Compiles the formulas (in as few pdflatex runs as possible: a failed batch is split to find the faulty formulas)
std::vector<Result> compile(const std::vector<Request>& reqs, const fs::path& dir, GCancellable* cancellable) {
    std::vector<Result> out(reqs.size());
    if (reqs.empty()) {
        return out;
    }
    if (pdflatexPath().empty()) {
        for (auto& r: out) {
            r.state = Result::State::ERROR;
            r.error = _("pdflatex was not found in PATH");
        }
        return out;
    }
    std::string log;
    if (auto compiled = runBatch(reqs, dir, cancellable, log); compiled) {
        for (size_t i = 0; i < reqs.size(); i++) {
            saveToDisk(reqs[i].key, (*compiled)[i].pdf, *(*compiled)[i].formula);
            out[i].state = Result::State::READY;
            out[i].formula = std::move((*compiled)[i].formula);
        }
        return out;
    }
    if (cancellable && g_cancellable_is_cancelled(cancellable)) {
        return out;  // PENDING
    }
    if (reqs.size() == 1) {
        out[0].state = Result::State::ERROR;
        out[0].error = firstError(log);
        g_debug("LaTeX formula error: %s\n%s\n--- log ---\n%s", out[0].error.c_str(), reqs[0].tex.c_str(), log.c_str());
        return out;
    }
    const auto half = static_cast<std::ptrdiff_t>(reqs.size() / 2);
    auto first = compile({reqs.begin(), reqs.begin() + half}, dir, cancellable);
    auto second = compile({reqs.begin() + half, reqs.end()}, dir, cancellable);
    std::move(first.begin(), first.end(), out.begin());
    std::move(second.begin(), second.end(), out.begin() + half);
    return out;
}

/// Is the formula in the memory cache (compiled or failed), or in the disk cache (then it is loaded)?
bool isCompiled(const std::string& key) {
    {
        std::lock_guard lock(engine().mutex);
        if (auto r = engine().find(key); r && r->state != Result::State::PENDING) {
            return true;
        }
    }
    if (auto formula = loadFromDisk(key); formula) {
        std::lock_guard lock(engine().mutex);
        engine().store(key, Result{Result::State::READY, std::move(formula), {}});
        return true;
    }
    return false;
}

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

void workerLoop() {
    Engine& e = engine();
    const fs::path dir = Util::getTmpDirSubfolder(fs::path("md-math") / "worker");
    while (true) {
        std::vector<Request> batch;
        {
            std::unique_lock lock(e.mutex);
            e.wakeUp.wait(lock, [&e] { return e.stopping || !e.queue.empty(); });
            if (e.stopping) {
                return;
            }
            // One preamble per document
            const std::string preamble = e.queue.front().preamble;
            for (auto it = e.queue.begin(); it != e.queue.end() && batch.size() < MAX_BATCH;) {
                if (it->preamble != preamble) {
                    ++it;
                    continue;
                }
                // Skip the formulas compiled meanwhile (by prefetch())
                auto known = e.index.find(it->key);
                if (known == e.index.end() || known->second->second.state == Result::State::PENDING) {
                    batch.push_back(std::move(*it));
                }
                it = e.queue.erase(it);
            }
        }
        if (batch.empty()) {
            continue;
        }
        auto results = compile(batch, dir, e.cancellable.get());
        {
            std::lock_guard lock(e.mutex);
            if (e.stopping) {
                return;
            }
            for (size_t i = 0; i < batch.size(); i++) {
                if (results[i].state != Result::State::PENDING) {
                    e.store(batch[i].key, std::move(results[i]));
                }
            }
        }
        Util::execInUiThread([]() { notifyReady(); });
    }
}

}  // namespace

// ----------------------------------------------------------------------------------------------------------------

void Formula::draw(cairo_t* cr, double x, double baseline, double scale) const {
    if (!page) {
        return;
    }
    const auto surfType = cairo_surface_get_type(cairo_get_target(cr));
    const bool vector = surfType == CAIRO_SURFACE_TYPE_PDF || surfType == CAIRO_SURFACE_TYPE_PS ||
                        surfType == CAIRO_SURFACE_TYPE_SVG || surfType == CAIRO_SURFACE_TYPE_SCRIPT ||
                        surfType == CAIRO_SURFACE_TYPE_WIN32_PRINTING || surfType == CAIRO_SURFACE_TYPE_XML ||
                        surfType == CAIRO_SURFACE_TYPE_RECORDING;
    const double left = x - pad * scale;
    const double top = baseline - (ascent + pad) * scale;

    std::lock_guard lock(mutex);
    xoj::util::CairoSaveGuard save(cr);
    cairo_new_path(cr);
    // Keeps the group small
    cairo_rectangle(cr, left, top, (width + 2 * pad) * scale, (ascent + descent + 2 * pad) * scale);
    cairo_clip(cr);
    cairo_pattern_t* source = cairo_pattern_reference(cairo_get_source(cr));
    cairo_push_group(cr);
    cairo_translate(cr, left, top);
    cairo_scale(cr, scale, scale);
    if (vector) {
        poppler_page_render_for_printing(page.get(), cr);
    } else {
        poppler_page_render(page.get(), cr);
    }
    cairo_pattern_t* mask = cairo_pop_group(cr);
    cairo_set_source(cr, source);
    cairo_mask(cr, mask);  // The formula takes the colour of the text
    cairo_pattern_destroy(mask);
    cairo_pattern_destroy(source);
}

Result lookup(const std::string& tex, bool display, const std::string& preamble) {
    Engine& e = engine();
    std::string key = makeKey(tex, display, preamble);
    {
        std::lock_guard lock(e.mutex);
        if (auto r = e.find(key); r) {
            return *r;
        }
    }
    auto formula = loadFromDisk(key);

    std::lock_guard lock(e.mutex);
    if (auto r = e.find(key); r) {
        return *r;
    }
    if (formula) {
        Result r{Result::State::READY, std::move(formula), {}};
        e.store(key, r);
        return r;
    }
    e.store(key, Result{});
    e.queue.push_back({key, tex, preamble, display});
    if (!e.worker.joinable() && !e.stopping) {
        e.worker = std::thread(workerLoop);
    }
    e.wakeUp.notify_one();
    return Result{};
}

void prefetch(const Document& doc) {
    auto style = getStyle();
    if (!style->enabled || !style->mathEnabled) {
        return;
    }
    std::vector<Request> missing;
    std::unordered_map<std::string, bool> seen;
    for (size_t p = 0; p < doc.getPageCount(); p++) {
        auto page = doc.getPage(p);
        for (const Layer* layer: page->getLayersView()) {
            for (const Element* e: layer->getElementsView()) {
                if (e->getType() != ELEMENT_TEXT) {
                    continue;
                }
                const std::string& text = static_cast<const Text*>(e)->getText();
                for (const auto& m: parse(text).math) {
                    std::string tex = text.substr(m.body.start, m.body.end - m.body.start);
                    std::string key = makeKey(tex, m.display, style->mathPreamble);
                    if (seen.count(key)) {
                        continue;
                    }
                    seen[key] = true;
                    if (isCompiled(key)) {
                        continue;
                    }
                    missing.push_back({std::move(key), std::move(tex), style->mathPreamble, m.display});
                }
            }
        }
    }
    if (missing.empty()) {
        return;
    }
    const fs::path dir = Util::getTmpDirSubfolder(fs::path("md-math") / "export");
    for (size_t start = 0; start < missing.size(); start += MAX_BATCH) {
        std::vector<Request> batch(missing.begin() + static_cast<std::ptrdiff_t>(start),
                                   missing.begin() + static_cast<std::ptrdiff_t>(std::min(start + MAX_BATCH,
                                                                                          missing.size())));
        auto results = compile(batch, dir, nullptr);
        std::lock_guard lock(engine().mutex);
        for (size_t i = 0; i < batch.size(); i++) {
            engine().store(batch[i].key, std::move(results[i]));
        }
    }
}

void setOnReady(std::function<void()> callback) {
    std::lock_guard lock(engine().mutex);
    engine().onReady = std::move(callback);
}

std::string pdflatexPath() {
    static const std::string path = [] {
        auto p = xoj::util::OwnedCString::assumeOwnership(g_find_program_in_path("pdflatex"));
        return p ? std::string(p.get()) : std::string();
    }();
    return path;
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
    if (e.worker.joinable()) {
        e.worker.join();
    }
}

}  // namespace xoj::markdown::math
