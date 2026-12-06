-- Minimal JSON encoder/decoder for the ClaudeBridge plugin.
--
-- encode: tables with keys 1..n (or empty tables) become arrays, other tables objects.
--         Use json.object(t) to force an object, json.null for an explicit null.
--         Functions/userdata are encoded as their tostring(). NaN/inf become null.
-- decode: null becomes nil (json.null inside arrays, so positions are kept).

local json = {}

json.null = setmetatable({}, {__tostring = function() return "null" end})
local objectMarker = {}

function json.object(t)
  return setmetatable(t or {}, objectMarker)
end

local escapes = {
  ['"'] = '\\"', ['\\'] = '\\\\', ['\b'] = '\\b', ['\f'] = '\\f',
  ['\n'] = '\\n', ['\r'] = '\\r', ['\t'] = '\\t',
}

local function encodeString(s)
  return '"' .. s:gsub('[%c"\\]', function(c)
    return escapes[c] or string.format("\\u%04x", c:byte())
  end) .. '"'
end

local function isArray(t)
  if getmetatable(t) == objectMarker then return false end
  local n = #t
  local count = 0
  for k in pairs(t) do
    if math.type(k) ~= "integer" or k < 1 or k > n then return false end
    count = count + 1
  end
  return count == n
end

local encodeValue

local function encodeTable(t, seen)
  if seen[t] then error("json.encode: cycle in table") end
  seen[t] = true
  local parts = {}
  if isArray(t) then
    for i = 1, #t do parts[i] = encodeValue(t[i], seen) end
    seen[t] = nil
    return "[" .. table.concat(parts, ",") .. "]"
  end
  local keys = {}
  for k in pairs(t) do keys[#keys + 1] = k end
  table.sort(keys, function(a, b) return tostring(a) < tostring(b) end)
  for _, k in ipairs(keys) do
    parts[#parts + 1] = encodeString(tostring(k)) .. ":" .. encodeValue(t[k], seen)
  end
  seen[t] = nil
  return "{" .. table.concat(parts, ",") .. "}"
end

encodeValue = function(v, seen)
  local tv = type(v)
  if v == nil or v == json.null then
    return "null"
  elseif tv == "boolean" then
    return tostring(v)
  elseif tv == "number" then
    if v ~= v or v == math.huge or v == -math.huge then return "null" end
    if math.type(v) == "integer" then return string.format("%d", v) end
    if v == math.floor(v) and math.abs(v) < 2^53 then return string.format("%d", math.floor(v)) end
    return string.format("%.10g", v)
  elseif tv == "string" then
    return encodeString(v)
  elseif tv == "table" then
    return encodeTable(v, seen)
  else
    return encodeString(tostring(v))
  end
end

function json.encode(v)
  return encodeValue(v, {})
end

-- Decoder ------------------------------------------------------------------

local function decodeError(str, pos, msg)
  error(string.format("json.decode: %s at position %d", msg, pos), 0)
end

local function skipWs(str, pos)
  return str:find("[^ \t\r\n]", pos) or #str + 1
end

local decodeAt

local function decodeStringAt(str, pos)
  -- pos points at the opening quote
  local out = {}
  local i = pos + 1
  while true do
    local c = str:sub(i, i)
    if c == "" then decodeError(str, i, "unterminated string") end
    if c == '"' then
      return table.concat(out), i + 1
    elseif c == "\\" then
      local e = str:sub(i + 1, i + 1)
      local simple = ({['"'] = '"', ['\\'] = '\\', ['/'] = '/', b = '\b', f = '\f', n = '\n', r = '\r', t = '\t'})[e]
      if simple then
        out[#out + 1] = simple
        i = i + 2
      elseif e == "u" then
        local hex = str:sub(i + 2, i + 5)
        local cp = tonumber(hex, 16)
        if not cp or #hex ~= 4 then decodeError(str, i, "bad \\u escape") end
        i = i + 6
        if cp >= 0xD800 and cp <= 0xDBFF and str:sub(i, i + 1) == "\\u" then
          local lo = tonumber(str:sub(i + 2, i + 5), 16)
          if lo and lo >= 0xDC00 and lo <= 0xDFFF then
            cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00)
            i = i + 6
          end
        end
        out[#out + 1] = utf8.char(cp)
      else
        decodeError(str, i, "bad escape")
      end
    else
      local j = str:find('["\\]', i)
      if not j then decodeError(str, i, "unterminated string") end
      out[#out + 1] = str:sub(i, j - 1)
      i = j
    end
  end
end

decodeAt = function(str, pos)
  pos = skipWs(str, pos)
  local c = str:sub(pos, pos)
  if c == "{" then
    local obj = {}
    pos = skipWs(str, pos + 1)
    if str:sub(pos, pos) == "}" then return json.object(obj), pos + 1 end
    while true do
      pos = skipWs(str, pos)
      if str:sub(pos, pos) ~= '"' then decodeError(str, pos, "expected key") end
      local key
      key, pos = decodeStringAt(str, pos)
      pos = skipWs(str, pos)
      if str:sub(pos, pos) ~= ":" then decodeError(str, pos, "expected ':'") end
      local val
      val, pos = decodeAt(str, pos + 1)
      if val ~= json.null then obj[key] = val end
      pos = skipWs(str, pos)
      local d = str:sub(pos, pos)
      if d == "}" then return obj, pos + 1 end
      if d ~= "," then decodeError(str, pos, "expected ',' or '}'") end
      pos = pos + 1
    end
  elseif c == "[" then
    local arr = {}
    pos = skipWs(str, pos + 1)
    if str:sub(pos, pos) == "]" then return arr, pos + 1 end
    while true do
      local val
      val, pos = decodeAt(str, pos)
      arr[#arr + 1] = val
      pos = skipWs(str, pos)
      local d = str:sub(pos, pos)
      if d == "]" then return arr, pos + 1 end
      if d ~= "," then decodeError(str, pos, "expected ',' or ']'") end
      pos = pos + 1
    end
  elseif c == '"' then
    return decodeStringAt(str, pos)
  elseif str:sub(pos, pos + 3) == "true" then
    return true, pos + 4
  elseif str:sub(pos, pos + 4) == "false" then
    return false, pos + 5
  elseif str:sub(pos, pos + 3) == "null" then
    return json.null, pos + 4
  else
    local num = str:match("^-?%d+%.?%d*[eE]?[-+]?%d*", pos)
    if not num or num == "" then decodeError(str, pos, "unexpected character '" .. c .. "'") end
    local n = math.tointeger(tonumber(num)) or tonumber(num)
    if not n then decodeError(str, pos, "bad number") end
    return n, pos + #num
  end
end

function json.decode(str)
  local v, pos = decodeAt(str, 1)
  pos = skipWs(str, pos)
  if pos <= #str then decodeError(str, pos, "trailing characters") end
  if v == json.null then return nil end
  return v
end

return json
