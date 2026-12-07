#include "WebPreview.h"

#include <algorithm>  // for clamp, find_if
#include <cmath>      // for lround
#include <list>
#include <memory>
#include <shared_mutex>

#include <glib.h>

#include "control/Control.h"
#include "control/web/WebViewHost.h"
#include "model/Document.h"
#include "model/Element.h"
#include "model/Image.h"
#include "model/Layer.h"
#include "model/XojPage.h"
#include "util/Util.h"

namespace xoj::web {

namespace {
/// Time given to the page after it has loaded (scripts, fonts, pictures) before the screenshot
constexpr guint SETTLE_MS = 2500;
/// Give up if the page has not been photographed by then
constexpr guint TIMEOUT_MS = 30000;

struct Session {
    std::unique_ptr<WebView> view;
    std::function<void(std::string)> done;
    guint settleId = 0;
    guint timeoutId = 0;
    bool loaded = false;
    bool finished = false;
};

std::list<std::unique_ptr<Session>>& sessions() {
    static std::list<std::unique_ptr<Session>> list;
    return list;
}

void finish(Session* s, std::string png) {
    if (s->finished) {
        return;
    }
    s->finished = true;
    if (s->settleId) {
        g_source_remove(s->settleId);
        s->settleId = 0;
    }
    if (s->timeoutId) {
        g_source_remove(s->timeoutId);
        s->timeoutId = 0;
    }
    auto done = std::move(s->done);
    // Deleted later: this may run inside one of the web view's callbacks
    Util::execInUiThread([s]() {
        auto& list = sessions();
        list.remove_if([s](const std::unique_ptr<Session>& p) { return p.get() == s; });
    });
    if (done) {
        done(std::move(png));
    }
}
}  // namespace

void takePreview(GtkWidget* widget, const std::string& url, int cssWidth, int cssHeight,
                 std::function<void(std::string)> done) {
    if (!available() || !widget || url.empty()) {
        done({});
        return;
    }
    auto& s = *sessions().emplace_back(std::make_unique<Session>());
    s.done = std::move(done);
    s.view = std::make_unique<WebView>(widget, cssWidth, cssHeight);
    Session* sp = &s;
    s.view->onError = [sp](const std::string& msg) {
        g_message("Web box preview failed: %s", msg.c_str());
        finish(sp, {});
    };
    // Photographed a moment after the first page has loaded (later navigations, e.g. redirects, restart the wait)
    s.view->onLoaded = [sp](bool) {
        sp->loaded = true;
        if (sp->settleId) {
            g_source_remove(sp->settleId);
        }
        sp->settleId = g_timeout_add(SETTLE_MS, +[](gpointer data) -> gboolean {
            auto* s = static_cast<Session*>(data);
            s->settleId = 0;
            s->view->capture([s](std::string png) { finish(s, std::move(png)); });
            return G_SOURCE_REMOVE;
        }, sp);
    };
    s.timeoutId = g_timeout_add(TIMEOUT_MS, +[](gpointer data) -> gboolean {
        auto* s = static_cast<Session*>(data);
        s->timeoutId = 0;
        g_message("Web box preview: the page did not load in time");
        finish(s, {});
        return G_SOURCE_REMOVE;
    }, sp);
    s.view->navigate(url);
}

void updatePreview(Control* control, PageRef page, Image* img) {
    GtkWidget* widget = control->getWindow() ? GTK_WIDGET(control->getGtkWindow()) : nullptr;
    std::string url;
    int cssWidth = 0;
    int cssHeight = 0;
    {
        std::shared_lock lock(*control->getDocument());
        if (!img->getWebUrl()) {
            return;
        }
        url = *img->getWebUrl();
        const auto box = img->getBoundingBox();
        cssWidth = std::max(img->getWebWidth(), 64);
        cssHeight = box.width > 0 ? static_cast<int>(std::lround(cssWidth * box.height / box.width)) : cssWidth;
        cssHeight = std::clamp(cssHeight, 64, 4 * cssWidth);
    }
    takePreview(widget, url, cssWidth, cssHeight, [control, page, img](std::string png) {
        if (png.empty()) {
            return;
        }
        png = shrinkPng(std::move(png), MAX_SCREENSHOT_WIDTH);
        Document* doc = control->getDocument();
        doc->lock();
        // Only if the box is still on the page (it may have been deleted, or be in a selection)
        bool onPage = false;
        for (const Layer* l: page->getLayersView()) {
            if (l->indexOf(img) != Element::InvalidIndex) {
                onPage = true;
                break;
            }
        }
        if (!onPage) {
            doc->unlock();
            return;
        }
        const auto oldSize = img->getNaturalSize();
        std::string oldData = img->getBinaryData();
        img->setImage(std::move(png));
        if (auto err = img->renderBuffer(); err) {
            g_warning("Web box preview: %s", err->c_str());
            img->setImage(std::move(oldData));
            doc->unlock();
            return;
        }
        // Keep the box where it is: the transformation maps the picture's pixels to the box
        const auto newSize = img->getNaturalSize();
        if (newSize.width > 0 && newSize.height > 0 && oldSize.width > 0 && oldSize.height > 0) {
            img->setTransformation(
                    img->getTransformation().scale(oldSize.width / newSize.width, oldSize.height / newSize.height));
        }
        doc->unlock();
        page->fireElementChanged(img);
    });
}

}  // namespace xoj::web
