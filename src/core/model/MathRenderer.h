/*
 * Xournal++
 *
 * LaTeX math of Markdown Text elements ($inline$ and $$display$$), compiled with pdflatex.
 *
 * Formulas are compiled in the background (one pdflatex run per batch of formulas, one page per formula), then kept in
 * a memory cache and in a disk cache (<cache>/xournalpp/math). Each formula is a one-page PDF drawn with Poppler, as a
 * mask of the current source (so it takes the colour of the text).
 *
 * @license GNU GPLv2 or later
 */

#pragma once

#include <functional>  // for function
#include <memory>      // for shared_ptr
#include <mutex>       // for mutex
#include <string>      // for string

#include <cairo.h>             // for cairo_t
#include <poppler.h>           // for PopplerPage

#include "util/raii/GObjectSPtr.h"

class Document;

namespace xoj::markdown::math {

/// A compiled formula. Sizes are in points (1/72 in) for a 10 pt font.
struct Formula {
    double width = 0;    ///< Of the TeX box
    double ascent = 0;   ///< Height of the TeX box above its baseline
    double descent = 0;  ///< Depth of the TeX box below its baseline
    double pad = 0;      ///< The page extends the box by this on every side

    xoj::util::GObjectSPtr<PopplerDocument> doc;
    xoj::util::GObjectSPtr<PopplerPage> page;
    mutable std::mutex mutex;  ///< Poppler documents must not be used from several threads at once

    /**
     * Draws the formula with its baseline origin at (x, baseline), scaled by `scale`, with the current source of `cr`
     * (the formula is used as a mask).
     */
    void draw(cairo_t* cr, double x, double baseline, double scale) const;
};

/// Font size (in pt) the formulas are compiled for
constexpr double BASE_SIZE = 10.0;

struct Result {
    enum class State { READY, PENDING, ERROR } state = State::PENDING;
    std::shared_ptr<const Formula> formula;  ///< READY
    std::string error;                       ///< ERROR: the TeX error message
};

/**
 * The formula for the TeX source `tex` (without delimiters). If it is not compiled yet, it is queued for compilation
 * and PENDING is returned: the onReady callback is called (in the UI thread) when it is done. Thread safe.
 */
Result lookup(const std::string& tex, bool display, const std::string& preamble);

/// Compiles (synchronously, on the calling thread) all the formulas of the document that are not compiled yet
void prefetch(const Document& doc);

/// Called in the UI thread after a batch of formulas is compiled
void setOnReady(std::function<void()> callback);

/// Path of pdflatex, or an empty string if it is not found
std::string pdflatexPath();

/// Stops the compilation thread
void shutdown();

}  // namespace xoj::markdown::math
