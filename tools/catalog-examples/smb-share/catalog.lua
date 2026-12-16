-- Example catalog: the .nsp, .xci and .nup files at the root of one SMB share (#180).
-- It lists the share with smb.list and reads a file with smb.read, in chunks from the given
-- offset. Tools/start-samba-share.py serves smb-test.nsp for the console test.

local function share_url(settings)
  local url = settings.url
  while url:sub(-1) == "/" do
    url = url:sub(1, -2)
  end
  return url
end

local function login(settings)
  return { user = settings.user or "", password = settings.password or "" }
end

local function game_file(name)
  local lower = name:lower()
  return lower:match("%.nsp$") or lower:match("%.xci$") or lower:match("%.nup$")
end

local function list(settings)
  local url = share_url(settings)
  local entries, err = smb.list(url, login(settings))
  if not entries then
    log("smb.list " .. url .. ": " .. tostring(err))
    return nil, err
  end
  log("smb.list " .. url .. ": " .. tostring(#entries) .. " entries")
  local games = {}
  for _, entry in ipairs(entries) do
    if not entry.dir and game_file(entry.name) then
      log("smb.list " .. url .. ": " .. entry.name .. " (" .. tostring(entry.size) .. " bytes)")
      games[#games + 1] = {
        id = entry.name,
        name = entry.name,
        files = {
          { id = entry.name, name = entry.name, size = entry.size, kind = "game" },
        },
      }
    end
  end
  return games
end

local function cover(settings, game)
  return nil
end

local function fetch(settings, game, file, offset, out)
  local url = share_url(settings) .. "/" .. file.name
  log("smb.read " .. url .. " offset=" .. tostring(offset))
  local ok, err = smb.read(url, {
    user = settings.user or "",
    password = settings.password or "",
    offset = offset,
    to = out,
  })
  if not ok then
    log("smb.read " .. url .. ": " .. tostring(err))
    return nil, err
  end
  log("smb.read " .. url .. ": ok")
  return true
end

return { list = list, cover = cover, fetch = fetch }
