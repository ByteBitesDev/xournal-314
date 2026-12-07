#include "WebLiveHandler.h"

#include <algorithm>  // for max, min
#include <cmath>      // for floor, ceil
#include <shared_mutex>

#include <cairo.h>

#include "control/Control.h"
#include "control/web/WebHandoff.h"
#include "control/web/WebViewHost.h"
#include "gui/PageView.h"
#include "gui/XournalView.h"
#include "gui/scroll/ScrollHandling.h"
#include "model/Document.h"
#include "model/Element.h"
#include "model/Image.h"
#include "model/Layer.h"
#include "model/XojPage.h"
#include "undo/TextBoxUndoAction.h"
#include "undo/UndoRedoHandler.h"
#include "util/Range.h"
#include "util/Util.h"
#include "util/XojMsgBox.h"
#include "util/i18n.h"
#include "view/overlays/WebLiveView.h"

WebLiveHandler* WebLiveHandler::active = nullptr;

namespace {
/// Undo/redo of a screenshot (and URL) update: swaps the element, like a text edit
class WebScreenshotUndoAction final: public TextBoxUndoAction {
public:
    using TextBoxUndoAction::TextBoxUndoAction;
    auto getText() -> std::string override { return _("Update web box"); }
};

bool inRect(const xoj::util::Rectangle<double>& r, double x, double y) {
    return r.width > 0 && x >= r.x && x <= r.x + r.width && y >= r.y && y <= r.y + r.height;
}
}  // namespace

WebLiveHandler::WebLiveHandler(XojPageView* pageView, const Image* host):
        pageView(pageView), host(host), rect(host->getBoundingBox()), cssWidth(host->getWebWidth()) {
    stopActive();
    active = this;

    if (!xoj::web::available()) {
        error = xoj::web::unavailableReason();
        return;
    }
    canvas = pageView->getXournal()->getWidget();
    web = std::make_unique<xoj::web::WebView>(canvas);
    web->onStateChanged = [this]() { repaintBar(); };
    web->onEscape = [this]() { this->pageView->stopWeb(true); };
    web->onError = [this](const std::string& msg) {
        XojMsgBox::showErrorToUser(this->pageView->getXournal()->getControl()->getGtkWindow(),
                                   FS(_F("The web page could not be shown: {1}") % msg));
        this->pageView->stopWeb(false);
    };
    // What was done in the page last time is restored once it has loaded (only the first page: it belongs to it)
    web->onLoaded = [this, state = host->getWebState()](bool ok) {
        if (restored) {
            return;
        }
        restored = true;
        if (ok && !state.empty() && state != "null") {
            web->evaluate(xoj::web::restoreStateScript(state), nullptr);
        }
    };
    web->navigate(host->getWebUrl().value_or("about:blank"));
    updateGeometry();
    tickId = gtk_widget_add_tick_callback(canvas, &WebLiveHandler::onTick, this, nullptr);
}

WebLiveHandler::~WebLiveHandler() {
    if (active == this) {
        active = nullptr;
    }
    if (tickId && canvas) {
        gtk_widget_remove_tick_callback(canvas, tickId);
    }
    web.reset();
}

void WebLiveHandler::stopActive() {
    if (active && !active->closing) {
        active->pageView->stopWeb(true);
    }
}

bool WebLiveHandler::contains(double x, double y) const { return inRect(rect, x, y); }

auto WebLiveHandler::layout(double zoom) const -> Layout {
    Layout l{};
    const double u = 1.0 / std::max(zoom, 1e-3);
    l.unit = u;
    const double h = 30 * u;
    const double pageHeight = pageView->getPage()->getHeight();
    l.web = rect;
    double y = 0;
    if (rect.y - h >= 0) {
        y = rect.y - h;  // Above the box
    } else if (rect.y + rect.height + h <= pageHeight) {
        y = rect.y + rect.height;  // Below
    } else {
        // Inside, at the top: the page gets the rest of the box
        const double inset = std::min(h, rect.height / 2);
        y = rect.y;
        l.web.y += inset;
        l.web.height -= inset;
    }
    const double right = rect.x + rect.width;
    l.bar = {rect.x, y, rect.width, h};
    l.back = {rect.x, y, h, h};
    l.forward = {rect.x + h, y, h, h};
    l.reload = {rect.x + 2 * h, y, h, h};
    l.close = {right - h, y, h, h};
    l.open = {right - 2 * h, y, h, h};
    const double urlStart = l.reload.x + h + 6 * u;
    const double urlEnd = l.open.x - 6 * u;
    l.url = {urlStart, y, urlEnd - urlStart > 40 * u ? urlEnd - urlStart : 0, h};
    return l;
}

bool WebLiveHandler::isOnBar(double x, double y, double zoom) const { return inRect(layout(zoom).bar, x, y); }

void WebLiveHandler::onButtonPress(double x, double y, double zoom) {
    if (closing || !web) {
        return;
    }
    const Layout l = layout(zoom);
    if (inRect(l.close, x, y)) {
        pageView->stopWeb(true);  // May delete this
        return;
    }
    if (inRect(l.back, x, y)) {
        web->goBack();
    } else if (inRect(l.forward, x, y)) {
        web->goForward();
    } else if (inRect(l.reload, x, y)) {
        web->reload();
    } else if (inRect(l.open, x, y)) {
        // The page as it is now: its URL and what was done in it (Desmos graph, video time...)
        const std::string url = web->currentUrl();
        if (!url.empty()) {
            GtkWindow* win = pageView->getXournal()->getControl()->getGtkWindow();
            web->evaluate(xoj::web::collectStateScript(), [win, url](std::string state) {
                xoj::web::openInBrowser(win, url, state.size() > MAX_STATE_SIZE ? std::string() : state);
            });
        }
        return;
    }
    web->focus();
}

auto WebLiveHandler::createView(xoj::view::Repaintable* parent) const -> std::unique_ptr<xoj::view::OverlayView> {
    return std::make_unique<xoj::view::WebLiveView>(this, parent);
}

bool WebLiveHandler::isReady() const { return web && web->isReady(); }
bool WebLiveHandler::isLoading() const { return !web || web->isLoading(); }
bool WebLiveHandler::canGoBack() const { return web && web->canGoBack(); }
bool WebLiveHandler::canGoForward() const { return web && web->canGoForward(); }
std::string WebLiveHandler::currentUrl() const {
    std::string url = web ? web->currentUrl() : std::string();
    return url.empty() ? host->getWebUrl().value_or(std::string()) : url;
}
std::string WebLiveHandler::title() const { return web ? web->title() : std::string(); }

gboolean WebLiveHandler::onTick(GtkWidget*, GdkFrameClock*, gpointer self) {
    auto* h = static_cast<WebLiveHandler*>(self);
    h->updateGeometry();
    // The box was deleted, moved into a selection...: stop (there is nothing to store the screenshot in)
    if (++h->ticks % 15 == 0 && !h->closing && !h->hostOnPage()) {
        h->closing = true;
        Util::execInUiThread([pv = h->pageView, h]() {
            if (pv->getWebLive() == h) {
                pv->stopWeb(false);
            }
        });
    }
    return G_SOURCE_CONTINUE;
}

void WebLiveHandler::updateGeometry() {
    if (!web) {
        return;
    }
    XournalView* xournal = pageView->getXournal();
    const double zoom = xournal->getZoom();
    const auto p = pageView->getPixelPosition();
    const auto q = xournal->getScrollHandling()->getPosition();
    const Layout l = layout(zoom);
    const double x0 = p.x - q.x + l.web.x * zoom;
    const double y0 = p.y - q.y + l.web.y * zoom;
    const double x1 = x0 + l.web.width * zoom;
    const double y1 = y0 + l.web.height * zoom;
    GdkRectangle box{static_cast<int>(std::floor(x0)), static_cast<int>(std::floor(y0)), 0, 0};
    box.width = static_cast<int>(std::ceil(x1)) - box.x;
    box.height = static_cast<int>(std::ceil(y1)) - box.y;
    const GdkRectangle area{0, 0, gtk_widget_get_allocated_width(canvas), gtk_widget_get_allocated_height(canvas)};
    GdkRectangle clip{0, 0, 0, 0};
    if (!gdk_rectangle_intersect(&box, &area, &clip)) {
        clip = {0, 0, 0, 0};
    }
    web->setGeometry(box, clip, cssWidth);
    if (zoom != lastZoom) {
        lastZoom = zoom;
        repaintBar();
    }
}

bool WebLiveHandler::hostOnPage() const {
    Document* doc = pageView->getXournal()->getControl()->getDocument();
    if (!doc->try_lock_shared()) {
        return true;  // Never block the UI thread: check again later
    }
    bool found = false;
    for (const Layer* layer: pageView->getPage()->getLayersView()) {
        if (layer->indexOf(host) != Element::InvalidIndex) {
            found = true;
            break;
        }
    }
    doc->unlock_shared();
    return found;
}

void WebLiveHandler::repaintBar() const {
    const Layout l = layout(pageView->getXournal()->getZoom());
    Range rg(l.bar);
    rg.addPoint(rect.x - 4 * l.unit, rect.y - 4 * l.unit);
    rg.addPoint(rect.x + rect.width + 4 * l.unit, rect.y + rect.height + 4 * l.unit);
    pageView->flagDirtyRegion(rg);
}

void WebLiveHandler::finish(bool keepScreenshot) {
    if (closing) {
        return;
    }
    closing = true;
    repaintBar();
    if (!keepScreenshot || !web || !web->isReady() || !hostOnPage()) {
        pageView->endWeb();  // Deletes this
        return;
    }
    const std::string url = web->currentUrl();
    // First what was done in the page, then a picture of it
    web->evaluate(xoj::web::collectStateScript(), [this, url](std::string state) {
        if (state.size() > MAX_STATE_SIZE) {
            g_warning("Web box: the page state is too large to be saved (%zu bytes)", state.size());
            state = "null";
        }
        web->capture([this, url, state = std::move(state)](std::string png) {
            storeScreenshot(std::move(png), url, state);
            pageView->endWeb();  // Deletes this
        });
    });
    // If the browser never answers, stop anyway
    struct Pending {
        std::weak_ptr<bool> alive;
        XojPageView* pageView;
        WebLiveHandler* handler;
    };
    g_timeout_add_full(
            G_PRIORITY_DEFAULT, 5000,
            +[](gpointer data) -> gboolean {
                auto* p = static_cast<Pending*>(data);
                if (!p->alive.expired() && p->pageView->getWebLive() == p->handler) {
                    p->pageView->endWeb();
                }
                return G_SOURCE_REMOVE;
            },
            new Pending{alive, pageView, this}, +[](gpointer data) { delete static_cast<Pending*>(data); });
}

void WebLiveHandler::storeScreenshot(std::string png, const std::string& url, const std::string& stateJson) {
    Control* control = pageView->getXournal()->getControl();
    Document* doc = control->getDocument();
    PageRef page = pageView->getPage();
    if (!png.empty()) {
        png = xoj::web::shrinkPng(std::move(png), xoj::web::MAX_SCREENSHOT_WIDTH);
    }

    std::unique_ptr<Image> img;
    Layer* layer = nullptr;
    xoj::util::Size<double> oldSize;
    {
        std::shared_lock lock(*doc);
        for (auto& l: page->getLayers()) {
            if (l->indexOf(host) != Element::InvalidIndex) {
                layer = &*l;
                break;
            }
        }
        if (!layer) {
            return;
        }
        const std::string newUrl = url.empty() ? host->getWebUrl().value_or(std::string()) : url;
        const std::string newState = stateJson == "null" ? std::string() : stateJson;
        const bool sameState = newState == host->getWebState();
        if (png.empty() && newUrl == host->getWebUrl() && sameState) {
            return;
        }
        if (!png.empty() && png == host->getBinaryData() && newUrl == host->getWebUrl() && sameState) {
            return;
        }
        oldSize = host->getNaturalSize();
        img.reset(static_cast<Image*>(host->clone().release()));
        img->setWebUrl(newUrl);
        img->setWebState(newState);
    }
    if (!png.empty()) {
        img->setImage(std::move(png));
        if (auto err = img->renderBuffer(); err) {
            g_warning("Web box screenshot: %s", err->c_str());
            return;
        }
        // Keep the box where it is: the transformation maps the picture's pixels to the box
        const auto newSize = img->getNaturalSize();
        if (newSize.width > 0 && newSize.height > 0 && oldSize.width > 0 && oldSize.height > 0) {
            img->setTransformation(
                    img->getTransformation().scale(oldSize.width / newSize.width, oldSize.height / newSize.height));
        }
    }

    Image* ptr = img.get();
    doc->lock();
    if (layer->indexOf(host) == Element::InvalidIndex) {
        doc->unlock();
        return;
    }
    auto [orig, pos] = layer->removeElement(host);
    layer->insertElement(std::move(img), pos);
    doc->unlock();

    page->fireElementChanged(ptr);
    if (orig) {
        control->getUndoRedoHandler()->addUndoAction(
                std::make_unique<WebScreenshotUndoAction>(page, layer, ptr, std::move(orig)));
    }
}
