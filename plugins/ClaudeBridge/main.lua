-- ClaudeBridge: lets the Xournal++ MCP server (mcp/xournalpp/server.mjs) control the running app.
--
-- C++ (app.startIpcServer) listens on 127.0.0.1 and hands every authenticated request line to onRequest().
-- Requests are JSON {id, method, params}; responses {id, result} or {id, error = {message}}.
-- Connection info (port + token) is written to <config>/plugin-settings/ClaudeBridge/bridge.json.
--
-- Conventions: pages and layers are numbered from 1, coordinates are page points (1/72 in) with the origin at the
-- top-left corner of the page. Element ids are "<kind><index>" per layer: s = stroke, t = text, i = image,
-- l = link (e.g. "s3" = third stroke of that layer).

local json = require("json")

local BRIDGE_VERSION = 1

local handlers = {}

-- Helpers ------------------------------------------------------------------

local function round(x, digits)
  if type(x) ~= "number" then return x end
  local m = 10 ^ (digits or 2)
  return math.floor(x * m + 0.5) / m
end

local function docStructure()
  return app.getDocumentStructure()
end

local function checkPage(ds, page)
  if page == nil then return ds.currentPage end
  if math.type(page) ~= "integer" or page < 1 or page > #ds.pages then
    error(string.format("page %s out of range (document has %d pages)", tostring(page), #ds.pages), 0)
  end
  return page
end

local function layerCount(pageInfo)
  local n = 0
  for k in pairs(pageInfo.layers) do
    if k >= 1 then n = n + 1 end
  end
  return n
end

-- Run fn with `page`/`layer` as the current page/layer, then restore the previous current page and layer
-- (unless keep is true). The add*/get*("layer") API functions work on the current page and layer.
local function withPage(page, layer, fn, keep)
  local ds = docStructure()
  local prevPage = ds.currentPage
  page = checkPage(ds, page)
  local targetPrevLayer = ds.pages[page].currentLayer
  if layer ~= nil then
    local n = layerCount(ds.pages[page])
    if math.type(layer) ~= "integer" or layer < 1 or layer > n then
      error(string.format("layer %s out of range (page %d has %d layers)", tostring(layer), page, n), 0)
    end
  end
  if page ~= prevPage then app.setCurrentPage(page) end
  if layer ~= nil and layer ~= targetPrevLayer then app.setCurrentLayer(layer, false) end

  local ok, res = pcall(fn, page)

  if not keep then
    if layer ~= nil and layer ~= targetPrevLayer and targetPrevLayer >= 1 then
      pcall(app.setCurrentLayer, targetPrevLayer, false)
    end
    if page ~= prevPage then pcall(app.setCurrentPage, prevPage) end
  end
  if not ok then error(res, 0) end
  return res
end

local function currentLayerOf(page)
  return docStructure().pages[page].currentLayer
end

local getters = {
  s = function(scope) return app.getStrokes(scope) end,
  t = function(scope) return app.getTexts(scope) end,
  i = function(scope) return app.getImages(scope) end,
  l = function(scope) return app.getLinks(scope) end,
}

local function bbox(xs, ys)
  local minX, minY, maxX, maxY = math.huge, math.huge, -math.huge, -math.huge
  for i = 1, #xs do
    minX = math.min(minX, xs[i]); maxX = math.max(maxX, xs[i])
    minY = math.min(minY, ys[i]); maxY = math.max(maxY, ys[i])
  end
  if minX == math.huge then return nil end
  return {x = round(minX), y = round(minY), width = round(maxX - minX), height = round(maxY - minY)}
end

local function describeStroke(s, id, maxPoints)
  local n = #s.x
  local pts = {}
  if maxPoints > 0 then
    local step = math.max(1, math.ceil(n / maxPoints))
    for i = 1, n, step do pts[#pts + 1] = {round(s.x[i]), round(s.y[i])} end
    if n > 1 and (n - 1) % step ~= 0 then pts[#pts + 1] = {round(s.x[n]), round(s.y[n])} end
  end
  return {
    id = id, layer = s.layer, tool = s.tool, color = s.color, width = round(s.width), fill = s.fill,
    lineStyle = s.lineStyle, pointCount = n, bounds = bbox(s.x, s.y),
    points = maxPoints > 0 and pts or nil, hasPressure = s.pressure ~= nil,
  }
end

local function stripRef(e)
  local out = {}
  for k, v in pairs(e) do
    if k ~= "ref" then out[k] = type(v) == "number" and round(v) or v end
  end
  return out
end

-- Collect the refs of the given ids ("s1", "t2", ...) on the current layer
local function refsForIds(ids)
  local lists = {}
  local refs = {}
  for _, id in ipairs(ids) do
    local kind, idx = tostring(id):match("^([stil])(%d+)$")
    if not kind then error("bad element id '" .. tostring(id) .. "' (expected e.g. s1, t2, i1, l1)", 0) end
    lists[kind] = lists[kind] or getters[kind]("layer")
    local e = lists[kind][tonumber(idx)]
    if not e then error("no element '" .. id .. "' on this layer", 0) end
    refs[#refs + 1] = e.ref
  end
  return refs
end

local function fontFor(p)
  if not p.font and not p.size then return nil end
  local cur = app.getFont()
  return {name = p.font or cur.name, size = p.size or cur.size}
end

-- Handlers -----------------------------------------------------------------

function handlers.ping()
  return {pong = true, version = BRIDGE_VERSION}
end

function handlers.status()
  local ds = docStructure()
  local cur = ds.pages[ds.currentPage]
  local okTool, tool = pcall(app.getToolInfo, "active")
  return {
    file = ds.xoppFilename ~= "" and ds.xoppFilename or nil,
    pdfBackground = ds.pdfBackgroundFilename ~= "" and ds.pdfBackgroundFilename or nil,
    pageCount = #ds.pages,
    currentPage = ds.currentPage,
    currentLayer = cur and cur.currentLayer,
    currentPageSize = cur and {width = round(cur.pageWidth), height = round(cur.pageHeight)},
    zoom = round(app.getZoom(), 3),
    activeTool = okTool and tool or nil,
    font = app.getFont(),
    bridgeVersion = BRIDGE_VERSION,
  }
end

function handlers.get_document()
  local ds = docStructure()
  local pages = {}
  for i, p in ipairs(ds.pages) do
    local layers = {}
    for l = 1, layerCount(p) do
      local li = p.layers[l]
      layers[l] = {index = l, visible = li.isVisible, annotated = li.isAnnotated}
    end
    pages[i] = {
      page = i, width = round(p.pageWidth), height = round(p.pageHeight), annotated = p.isAnnotated,
      background = p.pageTypeFormat, backgroundConfig = p.pageTypeConfig ~= "" and p.pageTypeConfig or nil,
      backgroundColor = p.backgroundColor,
      pdfPage = p.pdfBackgroundPageNo > 0 and p.pdfBackgroundPageNo or nil,
      backgroundLayerVisible = p.layers[0] and p.layers[0].isVisible,
      currentLayer = p.currentLayer, layers = layers,
    }
  end
  return {
    file = ds.xoppFilename ~= "" and ds.xoppFilename or nil,
    pdfBackground = ds.pdfBackgroundFilename ~= "" and ds.pdfBackgroundFilename or nil,
    currentPage = ds.currentPage, pages = pages,
  }
end

function handlers.get_page_content(p)
  local kinds = {}
  for _, k in ipairs(p.kinds or {"strokes", "texts", "images", "links"}) do kinds[k] = true end
  local maxPoints = p.maxPoints or 0
  return withPage(p.page, nil, function(page)
    local result = {page = page}
    local counters = {}
    local function nextId(kind, layer)
      local key = kind .. ":" .. tostring(layer)
      counters[key] = (counters[key] or 0) + 1
      return kind .. counters[key]
    end
    local function want(e) return p.layer == nil or e.layer == p.layer end
    if kinds.strokes then
      result.strokes = {}
      for _, s in ipairs(app.getStrokes("page")) do
        local id = nextId("s", s.layer)
        if want(s) then result.strokes[#result.strokes + 1] = describeStroke(s, id, maxPoints) end
      end
    end
    if kinds.texts then
      result.texts = {}
      for _, t in ipairs(app.getTexts("page")) do
        local id = nextId("t", t.layer)
        if want(t) then
          local d = stripRef(t); d.id = id
          result.texts[#result.texts + 1] = d
        end
      end
    end
    if kinds.images then
      result.images = {}
      for _, im in ipairs(app.getImages("page")) do
        local id = nextId("i", im.layer)
        if want(im) then
          local d = stripRef(im); d.id = id
          if not p.includeImageData then d.data = nil end
          result.images[#result.images + 1] = d
        end
      end
    end
    if kinds.links then
      result.links = {}
      for _, l in ipairs(app.getLinks("page")) do
        local id = nextId("l", l.layer)
        if want(l) then
          local d = stripRef(l); d.id = id
          result.links[#result.links + 1] = d
        end
      end
    end
    return result
  end)
end

function handlers.get_selection()
  local out = {}
  for kind, get in pairs(getters) do
    local ok, list = pcall(get, "selection")
    if ok and list then
      for _, e in ipairs(list) do
        local d
        if kind == "s" then d = describeStroke(e, nil, 0) else d = stripRef(e); d.data = nil end
        d.kind = ({s = "stroke", t = "text", i = "image", l = "link"})[kind]
        out[#out + 1] = d
      end
    end
  end
  return {elements = out}
end

function handlers.render_page(p)
  if not p.path then error("missing output path", 0) end
  local ds = docStructure()
  local page = checkPage(ds, p.page)
  app.export({
    outputFile = p.path,
    range = tostring(page),
    background = p.background or "all",
    pngDpi = p.width and -1 or (p.dpi or 96),
    pngWidth = p.width,
  })
  return {path = p.path, page = page, width = round(ds.pages[page].pageWidth), height = round(ds.pages[page].pageHeight)}
end

function handlers.add_text(p)
  if not p.text or not p.x or not p.y then error("text, x and y are required", 0) end
  return withPage(p.page, p.layer, function(page)
    app.addTexts({texts = {{text = p.text, x = p.x, y = p.y, color = p.color, font = fontFor(p), wrap = p.wrap}},
                  allowUndoRedoAction = "grouped"})
    local texts = app.getTexts("layer")
    local t = texts[#texts]
    return {id = "t" .. #texts, page = page, layer = currentLayerOf(page),
            bounds = t and {x = round(t.x), y = round(t.y), width = round(t.width), height = round(t.height)}}
  end)
end

function handlers.add_strokes(p)
  if type(p.strokes) ~= "table" or #p.strokes == 0 then error("strokes must be a non-empty array", 0) end
  local strokes = {}
  for i, s in ipairs(p.strokes) do
    local xs, ys = s.x, s.y
    if s.points then
      xs, ys = {}, {}
      for j, pt in ipairs(s.points) do xs[j] = pt[1]; ys[j] = pt[2] end
    end
    if not xs or #xs < 2 then error("stroke " .. i .. " needs at least 2 points", 0) end
    strokes[i] = {x = xs, y = ys, pressure = s.pressure, tool = s.tool, width = s.width, color = s.color,
                  fill = s.fill, lineStyle = s.lineStyle}
  end
  return withPage(p.page, p.layer, function(page)
    local before = #app.getStrokes("layer")
    app.addStrokes({strokes = strokes, allowUndoRedoAction = "grouped"})
    local ids = {}
    for i = 1, #strokes do ids[i] = "s" .. (before + i) end
    return {ids = ids, page = page, layer = currentLayerOf(page)}
  end)
end

function handlers.add_splines(p)
  if type(p.splines) ~= "table" or #p.splines == 0 then error("splines must be a non-empty array", 0) end
  return withPage(p.page, p.layer, function(page)
    local before = #app.getStrokes("layer")
    app.addSplines({splines = p.splines, allowUndoRedoAction = "grouped"})
    local ids = {}
    for i = 1, #p.splines do ids[i] = "s" .. (before + i) end
    return {ids = ids, page = page, layer = currentLayerOf(page)}
  end)
end

function handlers.add_image(p)
  if not p.path and not p.data then error("path is required", 0) end
  return withPage(p.page, p.layer, function(page)
    local res = app.addImages({images = {{path = p.path, data = p.data, x = p.x or 0, y = p.y or 0,
                                          maxWidth = p.maxWidth, maxHeight = p.maxHeight, scale = p.scale,
                                          aspectRatio = p.aspectRatio}},
                               allowUndoRedoAction = "grouped"})
    if type(res[1]) == "string" then error(res[1], 0) end
    local images = app.getImages("layer")
    local im = images[#images]
    return {id = "i" .. #images, page = page, layer = currentLayerOf(page),
            bounds = im and {x = round(im.x), y = round(im.y), width = round(im.width), height = round(im.height)}}
  end)
end

function handlers.add_web(p)
  if not p.url then error("url is required", 0) end
  return withPage(p.page, p.layer, function(page)
    app.addWebBox({url = p.url, x = p.x or 0, y = p.y or 0, width = p.width, height = p.height,
                   viewportWidth = p.viewportWidth})
    local images = app.getImages("layer")
    local im = images[#images]
    return {id = "i" .. #images, page = page, layer = currentLayerOf(page), url = im and im.web,
            bounds = im and {x = round(im.x), y = round(im.y), width = round(im.width), height = round(im.height)},
            note = "The picture is a placeholder until the page has loaded in the background (a few seconds)."}
  end)
end

function handlers.add_link(p)
  if not p.text or not p.url or not p.x or not p.y then error("text, url, x and y are required", 0) end
  return withPage(p.page, p.layer, function(page)
    app.addLinks({links = {{text = p.text, url = p.url, x = p.x, y = p.y, color = p.color, font = fontFor(p)}},
                  allowUndoRedoAction = "grouped"})
    return {id = "l" .. #app.getLinks("layer"), page = page, layer = currentLayerOf(page)}
  end)
end

function handlers.select_elements(p)
  if type(p.ids) ~= "table" or #p.ids == 0 then error("ids must be a non-empty array", 0) end
  return withPage(p.page, p.layer, function(page)
    app.clearSelection()
    app.addToSelection(refsForIds(p.ids))
    app.scrollToPage(page)
    return {selected = #p.ids, page = page}
  end, true)
end

function handlers.delete_elements(p)
  if type(p.ids) ~= "table" or #p.ids == 0 then error("ids must be a non-empty array", 0) end
  return withPage(p.page, p.layer, function(page)
    app.clearSelection()
    app.addToSelection(refsForIds(p.ids))
    app.activateAction("delete")
    return {deleted = #p.ids, page = page, note = "ids of the remaining elements on this layer have shifted"}
  end)
end

function handlers.clear_selection()
  app.clearSelection()
  return {ok = true}
end

function handlers.navigate(p)
  if p.zoom then app.setZoom(p.zoom) end
  if p.page then
    local page = checkPage(docStructure(), p.page)
    app.scrollToPage(page)
    app.setCurrentPage(page)
  end
  if p.layer then app.setCurrentLayer(p.layer, false) end
  return handlers.status()
end

local toolAliases = {
  select = "selectRect", rect_select = "selectRect", lasso = "selectRegion", select_object = "selectObject",
  rectangle = "drawRect", ellipse = "drawEllipse", arrow = "drawArrow", spline = "drawSpline",
  vertical_space = "verticalSpace", laser = "laserPointerPen",
}

function handlers.set_tool(p)
  if p.tool then
    local name = toolAliases[p.tool] or p.tool
    local v = app.C["Tool_" .. name]
    if not v then error("unknown tool '" .. tostring(p.tool) .. "'", 0) end
    app.changeActionState("select-tool", v)
  end
  if p.size then
    local v = app.C["ToolSize_" .. p.size]
    if not v then error("unknown size '" .. tostring(p.size) .. "' (veryThin, thin, medium, thick, veryThick)", 0) end
    app.changeActionState("tool-size", v)
  end
  if p.color then app.changeToolColor({color = p.color, selection = p.applyToSelection == true}) end
  if p.font then app.setFont(p.font) end
  local ok, info = pcall(app.getToolInfo, "active")
  return ok and info or {ok = true}
end

function handlers.action(p)
  if not p.name then error("name is required", 0) end
  if p.query then
    return {name = p.name, state = app.getActionState(p.name)}
  end
  if p.state ~= nil then
    app.activateAction(p.name, p.state)
  else
    app.activateAction(p.name)
  end
  return {ok = true}
end

local pageActions = {
  new_after = "new-page-after", new_before = "new-page-before", new_at_end = "new-page-at-end",
  duplicate = "duplicate-page", delete = "delete-page", move_up = "move-page-towards-beginning",
  move_down = "move-page-towards-end",
}

function handlers.page_op(p)
  local op = p.op
  if pageActions[op] then
    withPage(p.page, nil, function() app.activateAction(pageActions[op]) end, true)
  elseif op == "set_background" then
    if not p.background then error("background is required", 0) end
    withPage(p.page, nil, function() app.changeCurrentPageBackground(p.background) end)
  elseif op == "set_size" then
    if not p.width or not p.height then error("width and height are required", 0) end
    withPage(p.page, nil, function() app.setPageSize(p.width, p.height) end)
  else
    error("unknown page op '" .. tostring(op) .. "'", 0)
  end
  return handlers.get_document()
end

local layerActions = {
  new_above = "layer-new-above-current", new_below = "layer-new-below-current", copy = "layer-copy",
  move_up = "layer-move-up", move_down = "layer-move-down", delete = "layer-delete", merge_down = "layer-merge-down",
  show_all = "layer-show-all", hide_all = "layer-hide-all",
}

function handlers.layer_op(p)
  local op = p.op
  local keep = op ~= "rename" and op ~= "show" and op ~= "hide"
  withPage(p.page, p.layer, function()
    if layerActions[op] then
      app.activateAction(layerActions[op])
    elseif op == "select" then
      -- withPage(keep = true) already made it current
    elseif op == "rename" then
      if not p.name then error("name is required", 0) end
      app.setCurrentLayerName(p.name)
    elseif op == "show" or op == "hide" then
      app.setLayerVisibility(op == "show")
    else
      error("unknown layer op '" .. tostring(op) .. "'", 0)
    end
  end, keep)
  local ds = docStructure()
  return handlers.get_document().pages[p.page or ds.currentPage]
end

function handlers.open_file(p)
  if not p.path then error("path is required", 0) end
  local ok = app.openFile(p.path, p.page or 1, p.discardChanges == true)
  if not ok then error("could not open '" .. p.path .. "' (or the user cancelled)", 0) end
  return handlers.status()
end

function handlers.export(p)
  if not p.path then error("path is required", 0) end
  app.export({outputFile = p.path, range = p.range, layerRange = p.layerRange, background = p.background,
              progressiveMode = p.progressiveMode, pngDpi = p.dpi, pngWidth = p.width})
  return {path = p.path}
end

function handlers.get_palette()
  return {colors = app.getColorPalette()}
end

function handlers.run_lua(p)
  if type(p.code) ~= "string" then error("code is required", 0) end
  local output = {}
  local env = setmetatable({
    json = json,
    bridge = handlers,
    print = function(...)
      local parts = {}
      for i = 1, select("#", ...) do parts[i] = tostring((select(i, ...))) end
      output[#output + 1] = table.concat(parts, "\t")
    end,
  }, {__index = _G})
  -- Try as an expression first (like a REPL), then as a chunk
  local chunk = load("return " .. p.code, "=claude", "t", env)
  if not chunk then
    local err
    chunk, err = load(p.code, "=claude", "t", env)
    if not chunk then error(err, 0) end
  end
  local res = table.pack(xpcall(chunk, function(e)
    -- traceback of the user code only (cut off the bridge's own frames)
    local tb = debug.traceback(tostring(e), 2)
    return (tb:gsub("\n%s*%[C%]: in %a* ?'xpcall'.*$", ""))
  end))
  if not res[1] then
    error(tostring(res[2]) .. (#output > 0 and ("\n-- output:\n" .. table.concat(output, "\n")) or ""), 0)
  end
  local results = {}
  for i = 2, res.n do
    local v = res[i]
    results[#results + 1] = v == nil and json.null or v
  end
  return {results = results, output = #output > 0 and table.concat(output, "\n") or nil}
end

-- Dispatch -----------------------------------------------------------------

function onRequest(line)
  local okDecode, req = pcall(json.decode, line)
  if not okDecode or type(req) ~= "table" then
    return json.encode({id = json.null, error = {message = "invalid JSON request: " .. tostring(req)}})
  end
  local h = handlers[req.method]
  if not h then
    return json.encode({id = req.id, error = {message = "unknown method '" .. tostring(req.method) .. "'"}})
  end
  local ok, res = pcall(h, req.params or {})
  local okEncode, out
  if ok then
    okEncode, out = pcall(json.encode, {id = req.id, result = res == nil and json.object() or res})
  else
    -- drop the "...\ClaudeBridge\main.lua:123: " position prefix of errors raised by app.* calls
    local msg = tostring(res):gsub("^[^\n]-main%.lua:%d+: ", "")
    okEncode, out = pcall(json.encode, {id = req.id, error = {message = msg}})
  end
  if not okEncode then
    return json.encode({id = req.id, error = {message = "could not encode result: " .. tostring(out)}})
  end
  return out
end

-- Startup ------------------------------------------------------------------

function initUi()
  local ok, port, token = pcall(app.startIpcServer, {callback = "onRequest"})
  if not ok then
    print("ClaudeBridge: could not start IPC server: " .. tostring(port))
    return
  end
  local file = app.getFolder("config") .. "/bridge.json"
  local f, err = io.open(file, "w")
  if not f then
    print("ClaudeBridge: could not write " .. file .. ": " .. tostring(err))
    return
  end
  f:write(json.encode({port = port, token = token, version = BRIDGE_VERSION, started = os.time()}))
  f:close()
end
