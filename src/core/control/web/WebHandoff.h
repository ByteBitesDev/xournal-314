/*
 * Xournal++
 *
 * Opening a web box in the default browser with what was done in it (see xoj::web::collectStateScript). A browser page
 * of another site cannot be scripted from here, so the state is carried over in the ways the page understands:
 *  - Desmos graph: a local page (in the cache folder) showing a Desmos calculator with the graph;
 *  - video time: the site's own URL parameter (YouTube `t=`/`start=`, Vimeo `#t=`, media files `#t=`);
 *  - pages with `window.xournal`: their state as `#xournal-state=<URI-encoded JSON>`.
 * Except for Desmos, a small local page redirects to the URL built from the state. Scroll position and form fields are
 * not carried over.
 *
 * @license GNU GPLv2 or later
 */

#pragma once

#include <string>

#include <gtk/gtk.h>

namespace xoj::web {

/// The URL to open for `url` with the page state `stateJson` (from collectStateScript(), may be empty or "null"):
/// `url` itself, or a handoff page written to the cache folder
std::string handoffUrl(const std::string& url, const std::string& stateJson);

/// Opens `url` in the default browser, carrying over what it can of the page state
void openInBrowser(GtkWindow* win, const std::string& url, const std::string& stateJson);

}  // namespace xoj::web
