#include "VideoPlaybackHandler.h"

#include <algorithm>

#include <gdk/gdkkeysyms.h>

#include "control/Control.h"
#include "control/ToolHandler.h"
#include "gui/PageView.h"
#include "gui/XournalView.h"
#include "gui/inputdevices/InputEvents.h"
#include "model/Document.h"
#include "model/Element.h"
#include "model/Layer.h"
#include "model/XojPage.h"
#include "util/Range.h"
#include "util/Util.h"
#include "util/XojMsgBox.h"
#include "util/i18n.h"
#include "view/overlays/VideoPlaybackView.h"

VideoPlaybackHandler* VideoPlaybackHandler::active = nullptr;

VideoPlaybackHandler::VideoPlaybackHandler(XojPageView* pageView, const fs::path& path,
                                           const xoj::util::Rectangle<double>& rect, const Element* host):
        pageView(pageView), path(path), rect(rect), host(host) {
    stopActive();
    active = this;

    player = std::make_unique<xoj::video::Player>(path);
    if (!player->getError().empty()) {
        return;
    }
    player->onFrame = [this]() { repaint(); };
    player->onStateChanged = [this]() { repaint(); };
    player->onError = [this](const std::string& msg) {
        XojMsgBox::showErrorToUser(this->pageView->getXournal()->getControl()->getGtkWindow(),
                                   FS(_F("Video playback failed: {1}") % msg));
        // The player must not be destroyed within its own callback
        Util::execInUiThread([pv = this->pageView, weak = std::weak_ptr<bool>(alive)]() {
            if (!weak.expired()) {
                pv->stopVideo();
            }
        });
    };
    player->play();
}

VideoPlaybackHandler::~VideoPlaybackHandler() {
    if (active == this) {
        active = nullptr;
    }
    player.reset();
}

void VideoPlaybackHandler::stopActive() {
    if (active) {
        active->pageView->stopVideo();  // Deletes the handler, which resets `active`
    }
    active = nullptr;
}

const std::string& VideoPlaybackHandler::getError() const { return player->getError(); }

bool VideoPlaybackHandler::contains(double x, double y) const {
    return x >= rect.x && x <= rect.x + rect.width && y >= rect.y && y <= rect.y + rect.height;
}

bool VideoPlaybackHandler::forEachElementAbove(const std::function<void(const Element*)>& f) const {
    if (!host) {
        return true;
    }
    Document* doc = pageView->getXournal()->getControl()->getDocument();
    // Never block the UI thread on the document (a writer may be holding it): skip the covering for this frame
    if (!doc->try_lock_shared()) {
        return true;
    }
    bool found = false;
    for (const Layer* layer: pageView->getPage()->getLayersView()) {
        if (!found) {
            if (layer->indexOf(host) == Element::InvalidIndex) {
                continue;
            }
            found = true;
            if (!layer->isVisible()) {
                break;
            }
            bool above = false;
            for (const Element* e: layer->getElementsView()) {
                if (above && e->intersectsArea(rect.x, rect.y, rect.width, rect.height)) {
                    f(e);
                }
                above = above || e == host;
            }
            continue;
        }
        if (!layer->isVisible()) {
            continue;
        }
        for (const Element* e: layer->getElementsView()) {
            if (e->intersectsArea(rect.x, rect.y, rect.width, rect.height)) {
                f(e);
            }
        }
    }
    doc->unlock_shared();
    if (!found && !stopScheduled) {
        stopScheduled = true;
        Util::execInUiThread([pv = this->pageView, weak = std::weak_ptr<bool>(alive)]() {
            if (!weak.expired()) {
                pv->stopVideo();
            }
        });
    }
    return found;
}

xoj::view::Context VideoPlaybackHandler::renderContext(cairo_t* cr) const {
    const bool fade = pageView->getXournal()->getControl()->getToolHandler()->getToolType() == TOOL_PLAY_OBJECT;
    return {cr, fade ? xoj::view::FADE_OUT_NON_AUDIO_ : xoj::view::NORMAL_NON_AUDIO, xoj::view::SHOW_CURRENT_EDITING,
            xoj::view::NORMAL_COLOR, pageView->getPage()->getHighlighterOperator()};
}

auto VideoPlaybackHandler::layout(double zoom) const -> Layout {
    Layout l{};
    const double u = 1.0 / std::max(zoom, 1e-3);
    l.unit = u;
    const double h = std::min(32 * u, rect.height);
    l.bar = {rect.x, rect.y + rect.height - h, rect.width, h};
    const double right = rect.x + rect.width;
    l.play = {rect.x, l.bar.y, h, h};
    l.loop = {right - h, l.bar.y, h, h};
    l.mute = {right - 2 * h, l.bar.y, h, h};
    const double timeW = 84 * u;
    const double gap = 8 * u;
    const double trackStart = l.play.x + l.play.width + gap;
    double trackEnd = l.mute.x - gap - timeW;
    l.time = {trackEnd + gap / 2, l.bar.y, timeW, h};
    if (trackEnd - trackStart < 40 * u) {
        // Not enough room: drop the time label
        trackEnd = l.mute.x - gap;
        l.time.width = 0;
    }
    if (trackEnd - trackStart < 12 * u) {
        l.track = {trackStart, l.bar.y, 0, h};
    } else {
        l.track = {trackStart, l.bar.y, trackEnd - trackStart, h};
    }
    return l;
}

static bool inRect(const xoj::util::Rectangle<double>& r, double x, double y) {
    return r.width > 0 && x >= r.x && x <= r.x + r.width && y >= r.y && y <= r.y + r.height;
}

void VideoPlaybackHandler::togglePlay() {
    if (player->isPlaying()) {
        player->pause();
    } else {
        player->play();
    }
}

void VideoPlaybackHandler::seekToTrack(double x, const Layout& l) {
    const double dur = player->getDuration();
    if (dur <= 0 || l.track.width <= 0) {
        return;
    }
    const double f = std::clamp((x - l.track.x) / l.track.width, 0.0, 1.0);
    player->seek(f * dur);
    repaint();
}

bool VideoPlaybackHandler::isOnControls(double x, double y, double zoom) const { return inRect(layout(zoom).bar, x, y); }

void VideoPlaybackHandler::onButtonPress(double x, double y, double zoom) {
    const Layout l = layout(zoom);
    if (inRect(l.play, x, y)) {
        togglePlay();
    } else if (inRect(l.loop, x, y)) {
        player->setLoop(!player->getLoop());
        repaint();
    } else if (inRect(l.mute, x, y)) {
        player->setMuted(!player->isMuted());
        repaint();
    } else if (inRect(l.track, x, y)) {
        dragging = true;
        seekToTrack(x, l);
    } else if (inRect(l.bar, x, y)) {
        // Click on the bar's background: nothing
    } else {
        togglePlay();
    }
}

void VideoPlaybackHandler::onMotion(double x, double, double zoom) {
    if (dragging) {
        seekToTrack(x, layout(zoom));
    }
}

void VideoPlaybackHandler::onButtonRelease(double x, double, double zoom) {
    if (dragging) {
        seekToTrack(x, layout(zoom));
        dragging = false;
    }
}

bool VideoPlaybackHandler::onKeyPress(const KeyEvent& event) {
    switch (event.keyval) {
        case GDK_KEY_space:
            togglePlay();
            return true;
        case GDK_KEY_Left:
            player->seek(std::max(0.0, player->getPosition() - 5));
            repaint();
            return true;
        case GDK_KEY_Right:
            player->seek(std::min(player->getDuration(), player->getPosition() + 5));
            repaint();
            return true;
        default:
            return false;
    }
}

auto VideoPlaybackHandler::createView(xoj::view::Repaintable* parent) const -> std::unique_ptr<xoj::view::OverlayView> {
    return std::make_unique<xoj::view::VideoPlaybackView>(this, parent);
}

void VideoPlaybackHandler::repaint() const { pageView->flagDirtyRegion(Range(rect)); }

xoj::util::CairoSurfaceSPtr VideoPlaybackHandler::getFrame() const { return player->getFrame(); }
double VideoPlaybackHandler::getPosition() const { return player->getPosition(); }
double VideoPlaybackHandler::getDuration() const { return player->getDuration(); }
bool VideoPlaybackHandler::isPlaying() const { return player->isPlaying(); }
bool VideoPlaybackHandler::getLoop() const { return player->getLoop(); }
bool VideoPlaybackHandler::isMuted() const { return player->isMuted(); }
