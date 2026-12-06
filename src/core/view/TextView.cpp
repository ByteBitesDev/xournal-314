#include "TextView.h"

#include <algorithm>  // for max
#include <cstddef>    // for size_t
#include <locale>     // for locale
#include <sstream>    // for ostringstream

#include "model/Text.h"           // for Text
#include "util/Color.h"           // for cairo_set_source_rgbi
#include "util/Matrix.h"          // for Matrix
#include "util/StringUtils.h"     // for StringUtils
#include "util/matrix/RectangleMultiply.h"
#include "util/raii/CairoWrappers.h"
#include "util/raii/GObjectSPtr.h"
#include "view/ImageView.h"       // for drawPlayBadge
#include "view/View.h"            // for Context, OPACITY_NO_AUDIO, view

#include "filesystem.h"  // for path

using namespace xoj::view;

TextView::TextView(const Text* text): text(text) {}

TextView::~TextView() = default;

auto TextView::initPango(cairo_t* cr, const Text* t, xoj::markdown::Rendered* rendered)
        -> xoj::util::GObjectSPtr<PangoLayout> {
    auto layout = t->createRenderedLayout(rendered);
    pango_cairo_update_layout(cr, layout.get());
    pango_context_set_matrix(pango_layout_get_context(layout.get()), nullptr);

    return layout;
}

void TextView::draw(const Context& ctx) const {
    if (text->isInEditing()) {
        // The drawing is handled by gui/TextEditor
        return;
    }

    xoj::util::CairoSaveGuard saveGuard(ctx.cr);

    // make elements without audio translucent when highlighting elements with audio
    if (ctx.fadeOutNonAudio && text->getAudioFilename().empty()) {
        cairo_set_operator(ctx.cr, CAIRO_OPERATOR_OVER);
        Util::cairo_set_source_rgbi(ctx.cr, text->getColor(), OPACITY_NO_AUDIO);
    } else {
        // OVER (not SOURCE) so that the translucent background of Markdown `code` spans blends in
        cairo_set_operator(ctx.cr, CAIRO_OPERATOR_OVER);
        Util::cairo_set_source_rgbi(ctx.cr, text->getColor());
    }

    // Clickable areas for Markdown links (only has an effect on PDF surfaces)
    for (const auto& area: text->getHitAreas()) {
        if (area.kind != xoj::markdown::HitArea::Kind::LINK) {
            continue;
        }
        auto r = text->getTransformation() * xoj::util::Rectangle<double>(area.x, area.y, area.width, area.height);
        std::string url;
        for (char c: area.url) {
            if (c == '\\' || c == '\'') {
                url += '\\';
            }
            url += c;
        }
        std::ostringstream attrs;
        attrs.imbue(std::locale::classic());
        attrs << "rect=[" << r.x << " " << r.y << " " << r.width << " " << r.height << "] uri='" << url << "'";
        cairo_tag_begin(ctx.cr, CAIRO_TAG_LINK, attrs.str().c_str());
        cairo_tag_end(ctx.cr, CAIRO_TAG_LINK);
    }

    text->getTransformation().transformCairo(ctx.cr);

    xoj::markdown::Rendered rendered;
    auto layout = initPango(ctx.cr, text, &rendered);  // Markdown rendered: text and attributes are already set

    xoj::markdown::drawDecorations(ctx.cr, layout.get(), rendered);
    pango_cairo_show_layout(ctx.cr, layout.get());

    if (ctx.showVideoBadges) {
        for (const auto& area: text->getHitAreas()) {
            if (area.kind == xoj::markdown::HitArea::Kind::VIDEO) {
                ImageView::drawPlayBadge(ctx.cr, {area.x, area.y, area.width, area.height});
            }
        }
    }
}
