# Xournal++ MCP server

Lets Claude Code (or any MCP client) see and edit what is open in the running Xournal++ fork.

```
Claude Code ──stdio MCP──> mcp/xournalpp/server.mjs ──TCP 127.0.0.1 + token──> ClaudeBridge plugin (Lua) ──> app.* API
```

- `server.mjs`: zero-dependency Node (≥ 18) MCP server. It defines the tool schemas and needs no `npm install`.
- `plugins/ClaudeBridge/`: bundled Lua plugin, enabled by default. On startup it calls `app.startIpcServer` (C++, `src/core/plugin/PluginIpcServer.*`) and writes the port and token to `%LOCALAPPDATA%\xournalpp\plugin-settings\ClaudeBridge\bridge.json`. On Linux this file is in `~/.config/xournalpp/…`.

## Setup

1. Build and install the app. Running `cmake --build . --target install` copies the plugin next to the exe.
2. The repo root has a `.mcp.json`, so Claude Code started in this repo offers the `xournalpp` server. Approve it once.
   To use the server from any folder instead:
   ```sh
   claude mcp add xournalpp -s user -- node "C:/Users/Permutable/sorted stuff/MYPROJECTS/xournal/xournal-314/mcp/xournalpp/server.mjs"
   ```
3. Start Xournal++ as usual. Claude can also start it itself with `launch_xournalpp`.

## Tools

- **Look:**
  - `get_status`, `get_document`
  - `get_page_content`: elements with ids such as `s3`/`t1`/`i2`/`l1`, numbered per layer.
  - `get_selection`
  - `render_page`: returns a PNG image.
- **Add:**
  - `add_text`: Markdown with LaTeX math.
  - `draw_shapes`: rect, ellipse, circle, line, polyline, polygon, arrow.
  - `add_strokes`, `add_image`, `add_link`.
- **Edit:** `select_elements`, `delete_elements`, `clear_selection`, `page_op`, `layer_op`.
- **App:**
  - `navigate`, `set_tool`
  - `run_action`: any `win.*` action, e.g. `undo`, `save`.
  - `open_file`, `export`, `get_palette`, `launch_xournalpp`.
- **Escape hatch:** `run_lua` runs Lua with the full `app.*` API (see `plugins/luapi_application.def.lua`).

**Conventions:**
- Pages and layers are numbered from 1.
- Coordinates are page points (1/72 in), with the origin at the page's top-left corner.
- Colours are `"#rrggbb"`.

Every edit goes through the normal undo stack.

## Adding a tool

1. Add `function handlers.my_tool(params) … end` to `plugins/ClaudeBridge/main.lua`. It must return a table, which is sent as JSON. Raise errors with `error("message", 0)`.
2. Add an entry to the `tools` array in `server.mjs`. For a plain pass-through, use `handler: passthrough("my_tool")`.
3. Re-run the `install` target and restart Xournal++, then restart the MCP server with `/mcp` → reconnect in Claude Code.

## Environment overrides

| Variable | Purpose |
|---|---|
| `XOURNALPP_BRIDGE_FILE` | Path of `bridge.json` |
| `XOURNALPP_CONFIG_DIR` | Xournal++ config folder (default `%LOCALAPPDATA%\xournalpp`) |
| `XOURNALPP_LAUNCHER` | Program started by `launch_xournalpp` (default `build/install/bin/xournalpp.exe`) |
| `XOURNALPP_MSYS_BIN` | DLL folder added to PATH when launching (default `C:\msys64\ucrt64\bin`) |

## Security

- The socket listens on 127.0.0.1 only.
- A client must send the random per-run token first; otherwise the connection is dropped.
- `run_lua` can do anything your user account can do. Disable the ClaudeBridge plugin (Plugins › Plugin Manager) to turn the bridge off.
- Requests run on the UI thread. An action that opens a modal dialog blocks until the user closes it, so the server times out after 60 s.

## Manual test

Pipe JSON-RPC lines into the server:
```sh
printf '%s\n' '{"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2025-06-18"}}' \
  '{"jsonrpc":"2.0","id":2,"method":"tools/call","params":{"name":"get_status","arguments":{}}}' | node mcp/xournalpp/server.mjs
```
