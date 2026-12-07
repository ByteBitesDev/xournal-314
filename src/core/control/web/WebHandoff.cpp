#include "WebHandoff.h"

#include <chrono>
#include <fstream>
#include <system_error>

#include <glib.h>

#include "util/PathUtil.h"
#include "util/XojMsgBox.h"
#include "util/raii/CStringWrapper.h"

#include "filesystem.h"

namespace xoj::web {

namespace {
/// Handoff pages older than this are deleted when a new one is written
constexpr auto KEEP_HANDOFF = std::chrono::hours(24);

/// A JSON string literal, safe inside a <script> element
std::string jsonString(const std::string& s) {
    std::string out = "\"";
    for (const unsigned char c: s) {
        switch (c) {
            case '"':
                out += "\\\"";
                break;
            case '\\':
                out += "\\\\";
                break;
            case '<':
                out += "\\u003c";
                break;
            default:
                if (c < 0x20) {
                    char buf[8];
                    g_snprintf(buf, sizeof(buf), "\\u%04x", c);
                    out += buf;
                } else {
                    out += static_cast<char>(c);
                }
        }
    }
    return out + "\"";
}

/// A JSON value made safe inside a <script> element: '<' only occurs in strings there, where < means the same
std::string scriptSafeJson(const std::string& json) {
    std::string out;
    out.reserve(json.size());
    for (const char c: json) {
        if (c == '<') {
            out += "\\u003c";
        } else {
            out += c;
        }
    }
    return out;
}

/// Something in the state can be carried over (a rough test: a false positive only costs a redirect)
bool transferable(const std::string& stateJson) {
    return stateJson.find("\"desmos\"") != std::string::npos || stateJson.find("\"custom\"") != std::string::npos ||
           stateJson.find("\"media\"") != std::string::npos;
}

constexpr const char* PAGE_HEAD = R"HTML(<!doctype html>
<html><head><meta charset="utf-8"><meta name="viewport" content="width=device-width, initial-scale=1">
<title>Opening…</title>
<style>
html,body{margin:0;height:100%;overflow:hidden;font:14px system-ui,sans-serif;color:#0b4a4a;background:#f6f8ef}
#calc{position:absolute;inset:0}
#msg{padding:2em;display:none}
a{color:#0b4a4a}
</style></head><body><div id="calc"></div><p id="msg"></p>
<script>
const H = )HTML";

constexpr const char* PAGE_TAIL = R"HTML(;
const s = (H.state && typeof H.state === 'object') ? H.state : {};
const say = (text) => {
  const m = document.getElementById('msg');
  m.textContent = text + ' ';
  const a = document.createElement('a');
  a.href = H.url;
  a.textContent = H.url;
  m.appendChild(a);
  m.style.display = 'block';
};
if (s.desmos) {
  document.title = 'Desmos graph (from Xournal++)';
  const api = document.createElement('script');
  api.src = 'https://www.desmos.com/api/v1.11/calculator.js?apiKey=dcb31709b452b1cf9dc26972add0fda6';
  api.onload = () => {
    const calc = window.Calc = Desmos.GraphingCalculator(document.getElementById('calc'));
    calc.setState(s.desmos);
  };
  api.onerror = () => say('Desmos could not be loaded (are you offline?). Original page:');
  document.head.appendChild(api);
} else {
  let u = null;
  try { u = new URL(H.url); } catch (e) {}
  if (!u) {
    location.replace(H.url);
  } else {
    const t = s.media && s.media.t > 0 ? Math.floor(s.media.t) : 0;
    if (t > 0) {
      const host = u.hostname.replace(/^(www|m|music)\./, '');
      if (host === 'youtube.com' || host === 'youtube-nocookie.com') {
        if (u.pathname.startsWith('/embed/')) u.searchParams.set('start', t);
        else u.searchParams.set('t', t + 's');
      } else if (host === 'youtu.be') {
        u.searchParams.set('t', t + 's');
      } else if (host === 'vimeo.com' || host === 'player.vimeo.com') {
        u.hash = 't=' + t + 's';
      } else if (/\.(mp4|m4v|webm|ogv|ogg|mov|mp3|m4a|wav|flac|opus)$/i.test(u.pathname)) {
        u.hash = 't=' + t;
      }
    }
    if (s.custom !== undefined) u.hash = 'xournal-state=' + encodeURIComponent(JSON.stringify(s.custom));
    location.replace(u.href);
  }
}
</script></body></html>
)HTML";

void pruneOldPages(const fs::path& dir) {
    std::error_code ec;
    const auto now = fs::file_time_type::clock::now();
    for (const auto& entry: fs::directory_iterator(dir, ec)) {
        std::error_code ec2;
        if (entry.path().extension() == ".html" && now - entry.last_write_time(ec2) > KEEP_HANDOFF && !ec2) {
            fs::remove(entry.path(), ec2);
        }
    }
}
}  // namespace

std::string handoffUrl(const std::string& url, const std::string& stateJson) {
    if (url.empty() || stateJson.empty() || stateJson == "null" || !transferable(stateJson)) {
        return url;
    }
    const std::string page = std::string(PAGE_HEAD) + "{url: " + jsonString(url) +
                             ", state: " + scriptSafeJson(stateJson) + "}" + PAGE_TAIL;

    const fs::path dir = Util::getCacheSubfolder("web-handoff");
    pruneOldPages(dir);
    const auto hash = xoj::util::OwnedCString::assumeOwnership(
            g_compute_checksum_for_string(G_CHECKSUM_SHA256, page.c_str(), static_cast<gssize>(page.size())));
    const fs::path file = dir / (std::string(hash.get(), 16) + ".html");
    {
        std::ofstream out(file, std::ios::binary | std::ios::trunc);
        out << page;
        if (!out) {
            g_warning("Web box: could not write %s", file.u8string().c_str());
            return url;
        }
    }
    return Util::toUri(file).value_or(url);
}

void openInBrowser(GtkWindow* win, const std::string& url, const std::string& stateJson) {
    if (url.empty()) {
        return;
    }
    XojMsgBox::openURL(win, handoffUrl(url, stateJson).c_str());
}

}  // namespace xoj::web
