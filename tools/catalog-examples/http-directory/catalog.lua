-- Example catalog: the .nsp and .xci files of one HTTP directory listing. Subfolders are not read.
-- An ID that ends in 800 is an update of the game whose ID ends in 000. DLC is not listed.

local alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/"

local function base64(text)
  local out = {}
  for i = 1, #text, 3 do
    local a, b, c = text:byte(i, i + 2)
    local n = (a << 16) | ((b or 0) << 8) | (c or 0)
    local chars = {}
    for shift = 18, 0, -6 do
      local index = (n >> shift) & 63
      chars[#chars + 1] = alphabet:sub(index + 1, index + 1)
    end
    if b == nil then
      chars[3] = "="
      chars[4] = "="
    elseif c == nil then
      chars[4] = "="
    end
    out[#out + 1] = table.concat(chars)
  end
  return table.concat(out)
end

local function trim(text)
  return (text:gsub("^%s+", ""):gsub("%s+$", ""))
end

local function decode(text)
  return (text:gsub("%%(%x%x)", function(hex) return string.char(tonumber(hex, 16)) end))
end

local function base_url(settings)
  local url = settings.url
  if url:sub(-1) ~= "/" then url = url .. "/" end
  return url
end

local function headers(settings)
  if settings.user == nil or settings.user == "" then return nil end
  return { Authorization = "Basic " .. base64(settings.user .. ":" .. (settings.password or "")) }
end

local function title_id_of(name)
  for hex in name:gmatch("%[(%x+)%]") do
    if #hex == 16 then return hex:lower() end
  end
  return nil
end

local function game_name(name)
  local text = name:gsub("%b[]", "")
  text = text:gsub("%.[^%.]+$", "")
  return trim(text)
end

local function classify(title_id)
  local suffix = title_id:sub(14, 16)
  if suffix == "000" then return "game" end
  if suffix == "800" then return "update" end
  return nil
end

local function file_size(settings, href)
  local status, length = http.head(base_url(settings) .. href, { headers = headers(settings) })
  if not status then return nil, length end
  if status ~= 200 then return nil, "size status " .. tostring(status) end
  return length or 0
end

local function list(settings)
  local status, body = http.get(base_url(settings), { headers = headers(settings) })
  if not status then return nil, body end
  if status ~= 200 then return nil, "listing status " .. tostring(status) end

  local games, by_title = {}, {}
  for href in body:gmatch('href="([^"]+)"') do
    local name = decode(href)
    local lower = name:lower()
    if (lower:match("%.nsp$") or lower:match("%.xci$")) and not href:match("/$") then
      local title_id = title_id_of(name)
      local kind = "game"
      local listed = true
      if title_id then
        kind = classify(title_id)
        listed = kind ~= nil
      end
      if listed then
        local size, error = file_size(settings, href)
        if size == nil then return nil, error end
        local file = { id = href, name = name, size = size, kind = kind }
        if title_id then
          local base = title_id:sub(1, 13) .. "000"
          local group = by_title[base]
          if group == nil then
            group = { id = base, name = game_name(name), title_id = base, files = {} }
            by_title[base] = group
            games[#games + 1] = group
          end
          if kind == "game" then group.name = game_name(name) end
          group.files[#group.files + 1] = file
        else
          games[#games + 1] = { id = href, name = game_name(name), files = { file } }
        end
      end
    end
  end

  local result = {}
  for _, game in ipairs(games) do
    for _, file in ipairs(game.files) do
      if file.kind == "game" then
        result[#result + 1] = game
        break
      end
    end
  end
  return result
end

local function cover(settings, game)
  return nil, "no covers"
end

local function fetch(settings, game, file, offset, out)
  local status, body = http.get(base_url(settings) .. file.id, { offset = offset, to = out, headers = headers(settings) })
  if not status then return nil, body end
  if status ~= 200 and status ~= 206 then return nil, "file status " .. tostring(status) end
  return true
end

return { list = list, cover = cover, fetch = fetch }
