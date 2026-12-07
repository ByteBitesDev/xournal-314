#!/usr/bin/env node
// Xournal++ MCP server (stdio, zero dependencies).
//
// Claude Code ──stdio MCP──> this process ──TCP 127.0.0.1 (NDJSON)──> ClaudeBridge plugin inside Xournal++
//
// The bridge writes its port and token to <config>/plugin-settings/ClaudeBridge/bridge.json when the app starts.
// See mcp/xournalpp/README.md.

import fs from "node:fs";
import net from "node:net";
import os from "node:os";
import path from "node:path";
import crypto from "node:crypto";
import { spawn } from "node:child_process";
import { fileURLToPath } from "node:url";

const SERVER_NAME = "xournalpp";
const SERVER_VERSION = "1.0.0";
const PROTOCOL_VERSION = "2025-06-18";
const SUPPORTED_PROTOCOLS = ["2025-06-18", "2025-03-26", "2024-11-05"];
const REQUEST_TIMEOUT_MS = 60_000;

const here = path.dirname(fileURLToPath(import.meta.url));
const repoRoot = path.resolve(here, "..", "..");

const log = (...a) => process.stderr.write(`[xournalpp-mcp] ${a.join(" ")}\n`);

// ---------------------------------------------------------------------------------------------------------------------
// Bridge client

function configDir() {
  if (process.env.XOURNALPP_CONFIG_DIR) return process.env.XOURNALPP_CONFIG_DIR;
  if (process.platform === "win32") {
    return path.join(process.env.LOCALAPPDATA || path.join(os.homedir(), "AppData", "Local"), "xournalpp");
  }
  if (process.platform === "darwin") return path.join(os.homedir(), "Library", "Application Support", "xournalpp");
  return path.join(process.env.XDG_CONFIG_HOME || path.join(os.homedir(), ".config"), "xournalpp");
}

function bridgeFile() {
  return process.env.XOURNALPP_BRIDGE_FILE || path.join(configDir(), "plugin-settings", "ClaudeBridge", "bridge.json");
}

class NotRunningError extends Error {}

class Bridge {
  constructor() {
    this.socket = null;
    this.connecting = null;
    this.buffer = "";
    this.pending = new Map();
    this.nextId = 1;
    this.info = null;
  }

  readInfo() {
    let raw;
    try {
      raw = fs.readFileSync(bridgeFile(), "utf8");
    } catch {
      throw new NotRunningError(
        `Xournal++ is not running (no bridge file at ${bridgeFile()}). Call launch_xournalpp first.`);
    }
    const info = JSON.parse(raw);
    if (!info.port || !info.token) throw new NotRunningError("bridge file is incomplete");
    return info;
  }

  connect() {
    if (this.socket) return Promise.resolve();
    if (this.connecting) return this.connecting;
    const info = this.readInfo();
    this.connecting = new Promise((resolve, reject) => {
      const sock = net.connect({ host: "127.0.0.1", port: info.port });
      sock.setEncoding("utf8");
      sock.setNoDelay(true);
      sock.once("connect", () => {
        sock.write(info.token + "\n");
        this.socket = sock;
        this.info = info;
        this.connecting = null;
        resolve();
      });
      sock.on("data", (chunk) => this.onData(chunk));
      sock.on("error", (err) => {
        if (this.connecting) {
          this.connecting = null;
          reject(err.code === "ECONNREFUSED"
            ? new NotRunningError("Xournal++ is not running (connection refused). Call launch_xournalpp first.")
            : err);
        }
      });
      sock.on("close", () => {
        if (this.socket === sock) this.socket = null;
        for (const [, p] of this.pending) p.reject(new Error("connection to Xournal++ closed"));
        this.pending.clear();
        this.buffer = "";
      });
    });
    return this.connecting;
  }

  onData(chunk) {
    this.buffer += chunk;
    let nl;
    while ((nl = this.buffer.indexOf("\n")) >= 0) {
      const line = this.buffer.slice(0, nl);
      this.buffer = this.buffer.slice(nl + 1);
      if (!line.trim()) continue;
      let msg;
      try {
        msg = JSON.parse(line);
      } catch {
        log("bad line from bridge:", line.slice(0, 200));
        continue;
      }
      const p = msg.id != null ? this.pending.get(msg.id) : this.pending.values().next().value;
      if (!p) continue;
      this.pending.delete(p.id);
      clearTimeout(p.timer);
      if (msg.error) p.reject(new Error(msg.error.message || JSON.stringify(msg.error)));
      else p.resolve(msg.result);
    }
  }

  async send(method, params) {
    await this.connect();
    const id = this.nextId++;
    return new Promise((resolve, reject) => {
      const timer = setTimeout(() => {
        this.pending.delete(id);
        reject(new Error(`Xournal++ did not answer within ${REQUEST_TIMEOUT_MS / 1000}s ` +
          "(a modal dialog may be open in the app)"));
      }, REQUEST_TIMEOUT_MS);
      this.pending.set(id, { id, resolve, reject, timer });
      this.socket.write(JSON.stringify({ id, method, params: params ?? {} }) + "\n");
    });
  }

  async call(method, params) {
    try {
      return await this.send(method, params);
    } catch (e) {
      // The app may have been restarted (new port/token): retry once with a fresh connection
      if (e.message === "connection to Xournal++ closed") {
        this.socket?.destroy();
        this.socket = null;
        return await this.send(method, params);
      }
      throw e;
    }
  }

  close() {
    this.socket?.destroy();
    this.socket = null;
  }
}

const bridge = new Bridge();

// ---------------------------------------------------------------------------------------------------------------------
// Helpers

function parseColor(c) {
  if (c == null) return undefined;
  if (typeof c === "number") return Math.round(c);
  const s = String(c).trim();
  const m = /^(?:#|0x)?([0-9a-f]{6})$/i.exec(s);
  if (m) return parseInt(m[1], 16);
  const short = /^#([0-9a-f]{3})$/i.exec(s);
  if (short) return parseInt(short[1].split("").map((h) => h + h).join(""), 16);
  const named = { black: 0x000000, white: 0xffffff, red: 0xff0000, green: 0x008000, blue: 0x0000ff,
    yellow: 0xffff00, orange: 0xff8000, purple: 0x800080, gray: 0x808080, grey: 0x808080 };
  if (s.toLowerCase() in named) return named[s.toLowerCase()];
  throw new Error(`cannot parse colour "${c}" (use "#rrggbb" or an integer 0xRRGGBB)`);
}

function fillValue(opacity) {
  if (opacity == null) return -1;
  return Math.max(0, Math.min(255, Math.round(opacity * 255)));
}

function ellipsePoints(cx, cy, rx, ry, n = 72) {
  const pts = [];
  for (let i = 0; i <= n; i++) {
    const a = (2 * Math.PI * i) / n;
    pts.push([cx + rx * Math.cos(a), cy + ry * Math.sin(a)]);
  }
  return pts;
}

function shapeToStrokes(s) {
  const base = {
    color: parseColor(s.color),
    width: s.strokeWidth,
    fill: fillValue(s.fillOpacity),
    lineStyle: s.lineStyle ?? "plain",
    tool: s.highlighter ? "highlighter" : "pen",
  };
  const need = (...keys) => {
    for (const k of keys) if (s[k] == null) throw new Error(`shape "${s.type}" needs "${k}"`);
  };
  switch (s.type) {
    case "rect": {
      need("x", "y", "width", "height");
      const { x, y, width: w, height: h } = s;
      return [{ ...base, points: [[x, y], [x + w, y], [x + w, y + h], [x, y + h], [x, y]] }];
    }
    case "ellipse": {
      need("x", "y", "width", "height");
      return [{ ...base, points: ellipsePoints(s.x + s.width / 2, s.y + s.height / 2, s.width / 2, s.height / 2) }];
    }
    case "circle": {
      need("cx", "cy", "r");
      return [{ ...base, points: ellipsePoints(s.cx, s.cy, s.r, s.r) }];
    }
    case "line":
    case "polyline":
    case "polygon": {
      need("points");
      const pts = s.points.map((p) => [p[0], p[1]]);
      if (s.type === "polygon" && pts.length > 2) pts.push(pts[0]);
      return [{ ...base, points: pts }];
    }
    case "arrow": {
      need("points");
      const pts = s.points.map((p) => [p[0], p[1]]);
      if (pts.length < 2) throw new Error("arrow needs at least 2 points");
      const [tx, ty] = pts[pts.length - 1];
      const [px, py] = pts[pts.length - 2];
      const ang = Math.atan2(ty - py, tx - px);
      const len = s.headLength ?? Math.max(6, 4 * (s.strokeWidth ?? 1.4));
      const spread = Math.PI / 7;
      const h1 = [tx - len * Math.cos(ang - spread), ty - len * Math.sin(ang - spread)];
      const h2 = [tx - len * Math.cos(ang + spread), ty - len * Math.sin(ang + spread)];
      return [{ ...base, points: pts }, { ...base, fill: -1, points: [h1, [tx, ty], h2] }];
    }
    default:
      throw new Error(`unknown shape type "${s.type}"`);
  }
}

const json = (v) => ({ content: [{ type: "text", text: JSON.stringify(v) }] });

const sleep = (ms) => new Promise((r) => setTimeout(r, ms));

function launcherCommand(file) {
  if (process.env.XOURNALPP_LAUNCHER) {
    return { cmd: process.env.XOURNALPP_LAUNCHER, args: file ? [file] : [], env: process.env };
  }
  if (process.platform === "win32") {
    const exe = path.join(repoRoot, "build", "install", "bin", "xournalpp.exe");
    const msys = process.env.XOURNALPP_MSYS_BIN || "C:\\msys64\\ucrt64\\bin";
    return { cmd: exe, args: file ? [file] : [], env: { ...process.env, PATH: `${msys};${process.env.PATH}` } };
  }
  return { cmd: "xournalpp", args: file ? [file] : [], env: process.env };
}

// ---------------------------------------------------------------------------------------------------------------------
// Tools

const pageProp = { type: "integer", minimum: 1, description: "Page number (from 1). Default: current page." };
const layerProp = {
  type: "integer", minimum: 1,
  description: "Layer number on that page (from 1, background excluded). Default: the page's current layer.",
};
const colorProp = {
  type: ["string", "integer"],
  description: 'Colour as "#rrggbb" (or an integer 0xRRGGBB). Default: the tool\'s colour.',
};
const idsProp = {
  type: "array", items: { type: "string" },
  description: 'Element ids from get_page_content for ONE layer, e.g. ["s1","t2"].',
};

const passthrough = (method, map) => async (args) => json(await bridge.call(method, map ? map(args) : args));

const tools = [
  {
    name: "launch_xournalpp",
    description: "Start Xournal++ (the locally built fork) if it isn't running, optionally opening a file, and wait " +
      "until the Claude bridge answers. Returns the app status.",
    inputSchema: {
      type: "object",
      properties: { file: { type: "string", description: "Absolute path of a .xopp/.pdf file to open." } },
    },
    handler: async ({ file }) => {
      try {
        const st = await bridge.call("status");
        if (!file) return json({ alreadyRunning: true, ...st });
        return json(await bridge.call("open_file", { path: file }));
      } catch (e) {
        if (!(e instanceof NotRunningError) && !/closed|ECONNRESET/.test(e.message)) throw e;
      }
      bridge.close();
      const started = Date.now();
      const { cmd, args, env } = launcherCommand(file);
      if (!fs.existsSync(cmd) && path.isAbsolute(cmd)) {
        throw new Error(`Xournal++ executable not found at ${cmd}. Build and install it first ` +
          "(cmake --build . --target install), or set XOURNALPP_LAUNCHER.");
      }
      const child = spawn(cmd, args, { detached: true, stdio: "ignore", env, cwd: path.dirname(cmd) });
      child.unref();
      for (let i = 0; i < 60; i++) {
        await sleep(500);
        try {
          const st = fs.statSync(bridgeFile());
          if (st.mtimeMs < started - 1000) continue;
          return json({ launched: true, ...(await bridge.call("status")) });
        } catch {
          bridge.close();
        }
      }
      throw new Error("Xournal++ was started but the Claude bridge did not answer within 30 s. Is the ClaudeBridge " +
        "plugin enabled (Plugins › Plugin Manager)?");
    },
  },
  {
    name: "get_status",
    description: "Current state of Xournal++: open file, page count, current page/layer and page size, zoom, " +
      "active tool and font.",
    inputSchema: { type: "object", properties: {} },
    handler: passthrough("status"),
  },
  {
    name: "get_document",
    description: "Document structure: every page with size (pt), background type, PDF page, layers (visibility).",
    inputSchema: { type: "object", properties: {} },
    handler: passthrough("get_document"),
  },
  {
    name: "get_page_content",
    description: "List the elements on a page: strokes (bounds, colour, width, optionally sampled points), texts " +
      "(raw Markdown source, position, size, font), images and links. Each element gets an id like s3/t1/i2/l1 " +
      "that is unique per layer and is used by select_elements/delete_elements. Ids shift after deletions.",
    inputSchema: {
      type: "object",
      properties: {
        page: pageProp,
        layer: { type: "integer", minimum: 1, description: "Only this layer. Default: all layers." },
        kinds: {
          type: "array", items: { enum: ["strokes", "texts", "images", "links"] },
          description: "Element kinds to include. Default: all.",
        },
        maxPoints: {
          type: "integer", minimum: 0, default: 0,
          description: "Include up to this many sampled points per stroke (0 = bounds only).",
        },
      },
    },
    handler: passthrough("get_page_content"),
  },
  {
    name: "get_selection",
    description: "Elements currently selected by the user in Xournal++ (with their text, bounds, colour…).",
    inputSchema: { type: "object", properties: {} },
    handler: passthrough("get_selection"),
  },
  {
    name: "render_page",
    description: "Render a page (as it looks in the app, including the PDF background, Markdown and LaTeX) to a " +
      "PNG image so you can see it. Coordinates for edits are in page points: the caption gives the page size, " +
      "pixel = point × dpi/72.",
    inputSchema: {
      type: "object",
      properties: {
        page: pageProp,
        dpi: { type: "integer", minimum: 20, maximum: 300, default: 96, description: "Resolution. Default 96." },
        background: { enum: ["all", "unruled", "none"], default: "all", description: "Which background to draw." },
      },
    },
    handler: async ({ page, dpi = 96, background }) => {
      const out = path.join(os.tmpdir(), `xournalpp-mcp-${crypto.randomBytes(6).toString("hex")}.png`);
      try {
        const r = await bridge.call("render_page", { page, dpi: Math.round(dpi), background, path: out });
        const data = fs.readFileSync(out).toString("base64");
        return {
          content: [
            { type: "image", data, mimeType: "image/png" },
            { type: "text", text: `Page ${r.page}: ${r.width} × ${r.height} pt, rendered at ${Math.round(dpi)} dpi ` +
              `(1 pt = ${(dpi / 72).toFixed(3)} px).` },
          ],
        };
      } finally {
        fs.rm(out, { force: true }, () => {});
      }
    },
  },
  {
    name: "add_text",
    description: "Add a text box. The text is Markdown (headings, **bold**, lists, - [ ] checkboxes, `code`, " +
      "```code blocks```, > callouts) and may contain LaTeX math ($x^2$, $$…$$); it is rendered like Obsidian. " +
      "x/y is the top-left corner in page points. Undoable.",
    inputSchema: {
      type: "object",
      required: ["x", "y", "text"],
      properties: {
        page: pageProp, layer: layerProp,
        x: { type: "number" }, y: { type: "number" },
        text: { type: "string" },
        size: { type: "number", description: "Font size in pt. Default: current text tool font size." },
        font: { type: "string", description: "Font family. Default: current text tool font." },
        color: colorProp,
        wrap: { type: "number", description: "Wrap width in pt (enables wrapping/centred math). Default: none." },
      },
    },
    handler: passthrough("add_text", (a) => ({ ...a, color: parseColor(a.color) })),
  },
  {
    name: "draw_shapes",
    description: "Draw shapes as pen strokes (one undo step): rect/ellipse {x,y,width,height}, circle {cx,cy,r}, " +
      "line/polyline/polygon/arrow {points:[[x,y],…]}. All coordinates in page points, origin top-left.",
    inputSchema: {
      type: "object",
      required: ["shapes"],
      properties: {
        page: pageProp, layer: layerProp,
        shapes: {
          type: "array",
          items: {
            type: "object",
            required: ["type"],
            properties: {
              type: { enum: ["rect", "ellipse", "circle", "line", "polyline", "polygon", "arrow"] },
              x: { type: "number" }, y: { type: "number" }, width: { type: "number" }, height: { type: "number" },
              cx: { type: "number" }, cy: { type: "number" }, r: { type: "number" },
              points: { type: "array", items: { type: "array", items: { type: "number" }, minItems: 2, maxItems: 2 } },
              color: colorProp,
              strokeWidth: { type: "number", description: "Line width in pt. Default: pen size." },
              fillOpacity: { type: "number", minimum: 0, maximum: 1, description: "Fill closed shapes. Default none." },
              lineStyle: { enum: ["plain", "dash", "dashdot", "dot"], description: "Default plain." },
              highlighter: { type: "boolean", description: "Draw with the highlighter instead of the pen." },
              headLength: { type: "number", description: "Arrow head length in pt." },
            },
          },
        },
      },
    },
    handler: async ({ page, layer, shapes }) =>
      json(await bridge.call("add_strokes", { page, layer, strokes: shapes.flatMap(shapeToStrokes) })),
  },
  {
    name: "add_strokes",
    description: "Add freehand strokes from point lists (page points). Optional per-point pressure. One undo step.",
    inputSchema: {
      type: "object",
      required: ["strokes"],
      properties: {
        page: pageProp, layer: layerProp,
        strokes: {
          type: "array",
          items: {
            type: "object",
            required: ["points"],
            properties: {
              points: { type: "array", items: { type: "array", items: { type: "number" } } },
              pressure: { type: "array", items: { type: "number" }, description: "One value per point." },
              color: colorProp,
              width: { type: "number", description: "Line width in pt." },
              fillOpacity: { type: "number", minimum: 0, maximum: 1 },
              lineStyle: { enum: ["plain", "dash", "dashdot", "dot"] },
              tool: { enum: ["pen", "highlighter"] },
            },
          },
        },
      },
    },
    handler: async ({ page, layer, strokes }) => json(await bridge.call("add_strokes", {
      page, layer,
      strokes: strokes.map((s) => ({
        ...s, color: parseColor(s.color), fill: fillValue(s.fillOpacity), lineStyle: s.lineStyle ?? "plain",
      })),
    })),
  },
  {
    name: "add_image",
    description: "Insert an image file (PNG/JPG…) with its top-left corner at x/y (page points). Undoable.",
    inputSchema: {
      type: "object",
      required: ["path"],
      properties: {
        page: pageProp, layer: layerProp,
        path: { type: "string", description: "Absolute path of the image file." },
        x: { type: "number" }, y: { type: "number" },
        maxWidth: { type: "integer", description: "Target width (keeps aspect ratio unless aspectRatio=false)." },
        maxHeight: { type: "integer" },
        scale: { type: "number" },
        aspectRatio: { type: "boolean" },
      },
    },
    handler: passthrough("add_image"),
  },
  {
    name: "add_web",
    description: "Add a web box: a web page placed on the page (YouTube, Desmos, any site). It shows a preview " +
      "picture of the page (taken in the background a few seconds after insertion); the user Ctrl+clicks it to use " +
      "the page live, and what they do there (scroll, video time, form fields, Desmos graph) is saved in the file. " +
      "x/y is the top-left corner in page points. Undoable.",
    inputSchema: {
      type: "object",
      required: ["url", "x", "y"],
      properties: {
        page: pageProp, layer: layerProp,
        url: { type: "string", description: "Web address (https:// is added if missing; file:// works too)." },
        x: { type: "number" }, y: { type: "number" },
        width: { type: "number", description: "Box width in points. Default 320." },
        height: { type: "number", description: "Box height in points. Default width × 10/16." },
        viewportWidth: { type: "integer", description: "Page layout width in CSS pixels. Default 1024; the " +
          "viewport height follows the box shape." },
      },
    },
    handler: passthrough("add_web"),
  },
  {
    name: "add_link",
    description: "Add a clickable link text box at x/y (page points). Undoable.",
    inputSchema: {
      type: "object",
      required: ["text", "url", "x", "y"],
      properties: {
        page: pageProp, layer: layerProp,
        text: { type: "string" }, url: { type: "string" },
        x: { type: "number" }, y: { type: "number" },
        size: { type: "number" }, font: { type: "string" }, color: colorProp,
      },
    },
    handler: passthrough("add_link", (a) => ({ ...a, color: parseColor(a.color) })),
  },
  {
    name: "select_elements",
    description: "Select elements (ids from get_page_content, all on one layer) in the app, e.g. so the user can " +
      "see them or so a following action (copy, arrange-selection-order…) applies to them. Scrolls to the page.",
    inputSchema: {
      type: "object", required: ["ids"],
      properties: { page: pageProp, layer: layerProp, ids: idsProp },
    },
    handler: passthrough("select_elements"),
  },
  {
    name: "delete_elements",
    description: "Delete elements (ids from get_page_content, all on one layer). Undoable. Ids of the remaining " +
      "elements change afterwards, so call get_page_content again before further id-based edits.",
    inputSchema: {
      type: "object", required: ["ids"],
      properties: { page: pageProp, layer: layerProp, ids: idsProp },
    },
    handler: passthrough("delete_elements"),
  },
  {
    name: "clear_selection",
    description: "Deselect everything.",
    inputSchema: { type: "object", properties: {} },
    handler: passthrough("clear_selection"),
  },
  {
    name: "navigate",
    description: "Scroll the view to a page, set the zoom (1.0 = 100 %) and/or the current layer.",
    inputSchema: {
      type: "object",
      properties: { page: { type: "integer", minimum: 1 }, zoom: { type: "number" }, layer: { type: "integer" } },
    },
    handler: passthrough("navigate"),
  },
  {
    name: "set_tool",
    description: "Change the user's active tool and/or its colour, size or the text font.",
    inputSchema: {
      type: "object",
      properties: {
        tool: {
          type: "string",
          description: "pen, highlighter, eraser, text, image, hand, select (rectangle), lasso, selectObject, " +
            "verticalSpace, rectangle, ellipse, arrow, spline, laser, latex, link …",
        },
        color: colorProp,
        size: { enum: ["veryThin", "thin", "medium", "thick", "veryThick"] },
        font: { type: "string", description: 'Pango font, e.g. "Sans 12".' },
        applyToSelection: { type: "boolean", description: "Also recolour the current selection." },
      },
    },
    handler: passthrough("set_tool", (a) => ({ ...a, color: parseColor(a.color) })),
  },
  {
    name: "run_action",
    description: "Activate any app action by name (as in the menus), or read its state with query=true. Common: " +
      "undo, redo, save, save-as, select-all, copy, paste, delete, zoom-fit, zoom-100, goto-page, " +
      "arrange-selection-order (state 0-3), tool-fill, grid-snapping, show-sidebar, fullscreen. Actions that open a " +
      "dialog (save-as on an unsaved file, preferences…) wait until the user closes it.",
    inputSchema: {
      type: "object", required: ["name"],
      properties: {
        name: { type: "string" },
        state: { description: "Parameter for stateful actions (number, string or boolean)." },
        query: { type: "boolean", description: "Return the action's current state instead of activating it." },
      },
    },
    handler: passthrough("action"),
  },
  {
    name: "page_op",
    description: "Page operations on `page` (default current): new_after, new_before, new_at_end, duplicate, delete, " +
      "move_up, move_down, set_background (background: plain, ruled, lined, staves, graph, dotted, isodotted, " +
      "isograph…), set_size (width/height in pt; A4 = 595.28 × 841.89). Undoable. Returns the new structure.",
    inputSchema: {
      type: "object", required: ["op"],
      properties: {
        op: { enum: ["new_after", "new_before", "new_at_end", "duplicate", "delete", "move_up", "move_down",
          "set_background", "set_size"] },
        page: pageProp,
        background: { type: "string" },
        width: { type: "number" }, height: { type: "number" },
      },
    },
    handler: passthrough("page_op"),
  },
  {
    name: "layer_op",
    description: "Layer operations on `layer` of `page`: select, new_above, new_below, copy, move_up, move_down, " +
      "delete, merge_down, rename (name), show, hide, show_all, hide_all.",
    inputSchema: {
      type: "object", required: ["op"],
      properties: {
        op: { enum: ["select", "new_above", "new_below", "copy", "move_up", "move_down", "delete", "merge_down",
          "rename", "show", "hide", "show_all", "hide_all"] },
        page: pageProp, layer: layerProp,
        name: { type: "string" },
      },
    },
    handler: passthrough("layer_op"),
  },
  {
    name: "open_file",
    description: "Open a .xopp/.xoj/.pdf file in Xournal++. If the current document has unsaved changes the user " +
      "is asked what to do, unless discardChanges=true (only use that when the user said so).",
    inputSchema: {
      type: "object", required: ["path"],
      properties: {
        path: { type: "string" }, page: { type: "integer", minimum: 1 },
        discardChanges: { type: "boolean", default: false },
      },
    },
    handler: passthrough("open_file"),
  },
  {
    name: "export",
    description: "Export the document to PDF, PNG or SVG (by the extension of path). range like \"1-3,5\".",
    inputSchema: {
      type: "object", required: ["path"],
      properties: {
        path: { type: "string" }, range: { type: "string" }, layerRange: { type: "string" },
        background: { enum: ["all", "unruled", "none"] }, dpi: { type: "integer" },
        progressiveMode: { type: "boolean" },
      },
    },
    handler: passthrough("export"),
  },
  {
    name: "get_palette",
    description: "Colours of the current palette (the colour rack).",
    inputSchema: { type: "object", properties: {} },
    handler: passthrough("get_palette"),
  },
  {
    name: "run_lua",
    description: "Run Lua code inside Xournal++ with the full plugin API (app.*, see plugins/luapi_application.def.lua " +
      "in the repo), for anything the other tools don't cover. An expression is returned directly; otherwise use " +
      "`return`. print() output is captured. `json` and `bridge` (the other tools' handlers) are available. " +
      "Changes made through app.add*/actions are undoable; be careful with io/os.",
    inputSchema: { type: "object", required: ["code"], properties: { code: { type: "string" } } },
    handler: passthrough("run_lua"),
  },
];

const toolMap = new Map(tools.map((t) => [t.name, t]));

const INSTRUCTIONS =
  "Controls the running Xournal++ (handwriting / PDF annotation app). Pages and layers are numbered from 1. " +
  "Coordinates are page points (1/72 inch) with the origin at the page's top-left corner; get_document gives page " +
  "sizes. Use render_page to look at a page before and after editing. Every edit is undoable (run_action undo). " +
  "Text boxes hold Markdown with LaTeX math.";

// ---------------------------------------------------------------------------------------------------------------------
// MCP stdio JSON-RPC

function send(msg) {
  process.stdout.write(JSON.stringify(msg) + "\n");
}

async function handle(msg) {
  const { id, method, params } = msg;
  const isRequest = id !== undefined && id !== null;
  try {
    let result;
    switch (method) {
      case "initialize": {
        const requested = params?.protocolVersion;
        result = {
          protocolVersion: SUPPORTED_PROTOCOLS.includes(requested) ? requested : PROTOCOL_VERSION,
          capabilities: { tools: { listChanged: false } },
          serverInfo: { name: SERVER_NAME, version: SERVER_VERSION },
          instructions: INSTRUCTIONS,
        };
        break;
      }
      case "ping":
        result = {};
        break;
      case "tools/list":
        result = { tools: tools.map(({ name, description, inputSchema }) => ({ name, description, inputSchema })) };
        break;
      case "tools/call": {
        const tool = toolMap.get(params?.name);
        if (!tool) {
          if (isRequest) send({ jsonrpc: "2.0", id, error: { code: -32602, message: `Unknown tool: ${params?.name}` } });
          return;
        }
        try {
          result = await tool.handler(params.arguments ?? {});
        } catch (e) {
          result = { content: [{ type: "text", text: `Error: ${e.message}` }], isError: true };
        }
        break;
      }
      default:
        if (method?.startsWith("notifications/")) return;
        if (isRequest) send({ jsonrpc: "2.0", id, error: { code: -32601, message: `Method not found: ${method}` } });
        return;
    }
    if (isRequest) send({ jsonrpc: "2.0", id, result });
  } catch (e) {
    if (isRequest) send({ jsonrpc: "2.0", id, error: { code: -32603, message: e.message } });
  }
}

let stdinBuffer = "";
process.stdin.setEncoding("utf8");
process.stdin.on("data", (chunk) => {
  stdinBuffer += chunk;
  let nl;
  while ((nl = stdinBuffer.indexOf("\n")) >= 0) {
    const line = stdinBuffer.slice(0, nl).trim();
    stdinBuffer = stdinBuffer.slice(nl + 1);
    if (!line) continue;
    let msg;
    try {
      msg = JSON.parse(line);
    } catch {
      send({ jsonrpc: "2.0", id: null, error: { code: -32700, message: "Parse error" } });
      continue;
    }
    for (const m of Array.isArray(msg) ? msg : [msg]) {
      const p = handle(m);
      inflight.add(p);
      p.finally(() => inflight.delete(p));
    }
  }
});
const inflight = new Set();
process.stdin.on("end", async () => {
  // finish answering requests that are still running before exiting
  await Promise.allSettled([...inflight]);
  bridge.close();
  process.exit(0);
});
log(`ready (bridge file: ${bridgeFile()})`);
