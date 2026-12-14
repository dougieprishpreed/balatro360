-- nativefs for Balatro360. Many Balatro mods carry nativefs (megagrump's
-- library, MIT): love.filesystem-style access to any path, written on
-- LuaJIT's FFI with the PC's C library and PhysFS. The 360 has neither, so
-- Lovely loads this file in its place (lovely.cpp): the same functions over
-- the runtime's own file access (b360_nfs), plus the redirect functions
-- Steamodded's copy adds (smodsAddRedirect, getNormalizedPath).
local raw = require('b360_nfs')

local nativefs = {}
local cwd = raw.cwd()

local function isAbsolute(p)
    return p:sub(1, 1) == '/' or p:match('^%a[%w]*:[/\\]') ~= nil
end

-- A path the runtime can open: / separators, relative to the working directory.
local function resolve(p)
    p = p:gsub('\\', '/')
    if not isAbsolute(p) then
        if p == '.' or p == './' or p == '' then return cwd end
        p = p:gsub('^%./', '')
        p = cwd:gsub('/$', '') .. '/' .. p
    end
    -- drop . and .. parts
    local prefix, rest = p:match('^(%a[%w]*:/)(.*)$')
    if not prefix then prefix, rest = '/', p:sub(2) end
    local parts = {}
    for part in rest:gmatch('[^/]+') do
        if part == '..' then
            if #parts > 0 then parts[#parts] = nil end
        elseif part ~= '.' then
            parts[#parts + 1] = part
        end
    end
    return prefix .. table.concat(parts, '/')
end

-- ------------------------------------------------------------------ File
local File = {}
File.__index = File

function File:getBuffer() return self._bufferMode, self._bufferSize end
function File:getFilename() return self._name end
function File:getMode() return self._mode end
function File:isOpen() return self._mode ~= 'c' end

function File:open(mode)
    if self._mode ~= 'c' then return false, "File " .. self._name .. " is already open" end
    if mode ~= 'r' and mode ~= 'w' and mode ~= 'a' then
        return false, "Invalid open mode for " .. self._name .. ": " .. tostring(mode)
    end
    local path = resolve(self._name)
    if mode == 'r' then
        local data = raw.read(path)
        if not data then return false, "Could not open " .. self._name .. " in mode " .. mode end
        self._data, self._pos = data, 0
    else
        if mode == 'w' and not raw.write(path, '', false) then
            return false, "Could not open " .. self._name .. " in mode " .. mode
        end
        self._pending = {}
    end
    self._path, self._mode = path, mode
    return true
end

function File:flush()
    if self._mode ~= 'w' and self._mode ~= 'a' then return nil, "File is not opened for writing" end
    if #self._pending > 0 then
        local ok = raw.write(self._path, table.concat(self._pending), true)
        self._pending = {}
        return ok
    end
    return true
end

function File:close()
    if self._mode == 'c' then return false, "File is not open" end
    if self._mode == 'w' or self._mode == 'a' then self:flush() end
    self._data, self._pending, self._mode = nil, nil, 'c'
    return true
end

function File:setBuffer(mode, size)
    if mode ~= 'none' and mode ~= 'full' and mode ~= 'line' then
        return false, "Invalid buffer mode " .. tostring(mode) .. " (expected 'none', 'full', or 'line')"
    end
    self._bufferMode, self._bufferSize = mode, size or 0
    return true
end

function File:getSize()
    if self._mode == 'r' then return #self._data end
    local t, size = raw.info(resolve(self._name))
    return t == 'file' and size or 0
end

function File:tell()
    if self._mode == 'c' then return nil, "Invalid position" end
    return self._mode == 'r' and self._pos or self:getSize()
end

function File:seek(pos)
    if self._mode ~= 'r' then return false end
    self._pos = math.max(0, math.min(pos, #self._data))
    return true
end

function File:isEOF()
    return self._mode ~= 'r' or self._pos >= #self._data
end

function File:read(containerOrBytes, bytes)
    if self._mode ~= 'r' then return nil, 0 end
    local container = bytes ~= nil and containerOrBytes or 'string'
    if container ~= 'string' and container ~= 'data' then error("Invalid container type: " .. container) end
    bytes = not bytes and containerOrBytes or 'all'
    local left = #self._data - self._pos
    bytes = (bytes == 'all' or bytes == nil) and left or math.min(left, bytes)
    local s = bytes > 0 and self._data:sub(self._pos + 1, self._pos + bytes) or ''
    self._pos = self._pos + #s
    if container == 'data' then return love.filesystem.newFileData(s, self._name), #s end
    return s, #s
end

local function lines(file, autoclose)
    return function()
        if file._mode ~= 'r' or file._pos >= #file._data then
            if autoclose and file._mode ~= 'c' then file:close() end
            return nil
        end
        local nl = file._data:find('\n', file._pos + 1, true)
        local line
        if nl then
            line = file._data:sub(file._pos + 1, nl - 1)
            file._pos = nl
        else
            line = file._data:sub(file._pos + 1)
            file._pos = #file._data
        end
        return (line:gsub('\r', ''))
    end
end

function File:lines()
    if self._mode ~= 'r' then error("File is not opened for reading") end
    return lines(self)
end

function File:write(data, size)
    if self._mode ~= 'w' and self._mode ~= 'a' then
        return false, "File " .. self._name .. " not opened for writing"
    end
    if type(data) ~= 'string' then data = data:getString() end
    if size ~= nil and size ~= 'all' then data = data:sub(1, size) end
    self._pending[#self._pending + 1] = data
    if self._bufferMode == 'none' then return self:flush() end
    return true
end

function File:release()
    if self._mode ~= 'c' then self:close() end
end

function File:type() return 'File' end
function File:typeOf(t) return t == 'File' or t == 'Object' end

-- ------------------------------------------------------------- nativefs
function nativefs.newFile(name)
    if type(name) ~= 'string' then
        error("bad argument #1 to 'newFile' (string expected, got " .. type(name) .. ")")
    end
    return setmetatable({ _name = name, _mode = 'c', _bufferSize = 0, _bufferMode = 'none' }, File)
end

-- Whole files read as FileData, shared while in use: Lost Edition registers
-- its 10.7 MB music file under six sound keys, and Steamodded reads it for
-- each (FileData can't be changed, so one copy serves all). Keyed by path,
-- size and time, so a file written since is read again.
local dataCache = setmetatable({}, {__mode = 'v'})

local function readData(name)
    local path = resolve(name)
    local t, size, modtime = raw.info(path)
    if t ~= 'file' then return nil, "Could not open " .. name .. " in mode r" end
    local key = path .. '\0' .. tostring(size) .. '\0' .. tostring(modtime)
    local d = dataCache[key]
    if not d then
        d = raw.readData(path, name)
        if not d then return nil, "Could not open " .. name .. " in mode r" end
        dataCache[key] = d
    end
    return d, d:getSize()
end

function nativefs.newFileData(filepath)
    local d, err = readData(filepath)
    if not d then return nil, err end
    return d
end

-- Folders only: love.filesystem.mount maps them into the game's file tree.
function nativefs.mount(archive, mountPoint, appendToPath)
    return love.filesystem.mount(resolve(archive), mountPoint, appendToPath, true)
end

function nativefs.unmount(archive)
    return love.filesystem.unmount(resolve(archive), true)
end

function nativefs.read(containerOrName, nameOrSize, sizeOrNil)
    local container, name, size
    if sizeOrNil then
        container, name, size = containerOrName, nameOrSize, sizeOrNil
    elseif not nameOrSize then
        container, name, size = 'string', containerOrName, 'all'
    elseif type(nameOrSize) == 'number' or nameOrSize == 'all' then
        container, name, size = 'string', containerOrName, nameOrSize
    else
        container, name, size = containerOrName, nameOrSize, 'all'
    end
    if container == 'data' and size == 'all' then return readData(name) end
    local data = raw.read(resolve(name))
    if not data then return nil, "Could not open " .. name .. " in mode r" end
    if size ~= 'all' and size < #data then data = data:sub(1, size) end
    if container == 'data' then return love.filesystem.newFileData(data, name), #data end
    return data, #data
end

function nativefs.write(name, data, size)
    if type(data) ~= 'string' then data = data:getString() end
    if size ~= nil and size ~= 'all' then data = data:sub(1, size) end
    if not raw.write(resolve(name), data, false) then return nil, "Could not open " .. name .. " in mode w" end
    return true
end

function nativefs.append(name, data, size)
    if type(data) ~= 'string' then data = data:getString() end
    if size ~= nil and size ~= 'all' then data = data:sub(1, size) end
    if not raw.write(resolve(name), data, true) then return nil, "Could not open " .. name .. " in mode a" end
    return true
end

function nativefs.lines(name)
    local f = nativefs.newFile(name)
    local ok, err = f:open('r')
    if not ok then return nil, err end
    return lines(f, true)
end

function nativefs.load(name)
    local chunk, err = nativefs.read(name)
    if not chunk then return nil, err end
    return loadstring(chunk, name)
end

function nativefs.getWorkingDirectory()
    return cwd
end

function nativefs.setWorkingDirectory(path)
    local p = resolve(path)
    if raw.info(p) ~= 'directory' then return false, "Could not set working directory" end
    cwd = p
    return true
end

function nativefs.getDriveList()
    return { raw.cwd():match('^(%a[%w]*:/)') or '/' }
end

function nativefs.createDirectory(path)
    if not raw.mkdir(resolve(path)) then return false, "Could not create directory " .. path end
    return true
end

function nativefs.remove(name)
    local p = resolve(name)
    local t = raw.info(p)
    if not t then return false, "Could not remove " .. name end
    if not raw.remove(p) then
        return false, (t == 'directory' and "Could not remove directory " or "Could not remove file ") .. name
    end
    return true
end

function nativefs.getDirectoryItems(dir)
    return raw.list(resolve(dir)) or {}
end

local function typeWanted(t, filtertype)
    return not filtertype or filtertype == t
end

function nativefs.getInfo(path, filtertype)
    local t, size, modtime = raw.info(resolve(path))
    if not t or not typeWanted(t, filtertype) then return nil end
    return { type = t, size = size, modtime = modtime }
end

local function nativeItemsInfo(path, filtertype)
    local items = {}
    local base = resolve(path)
    for _, name in ipairs(raw.list(base) or {}) do
        local t, size, modtime = raw.info(base .. '/' .. name)
        if t and typeWanted(t, filtertype) then
            items[#items + 1] = { type = t, size = size, modtime = modtime, name = name }
        end
    end
    return items
end

function nativefs.getDirectoryItemsInfo(path, filtertype)
    return nativeItemsInfo(path, filtertype)
end

local function loveItemsInfo(path, filtertype)
    local items = {}
    local files = love.filesystem.getDirectoryItems(path)
    for i = 1, #files do
        local info = love.filesystem.getInfo(path .. '/' .. files[i], filtertype)
        if info then
            info.name = files[i]
            items[#items + 1] = info
        end
    end
    return items
end

-- ------------------------------------------- Steamodded's redirects
local redirects = {}

function nativefs.smodsAddRedirect(realPath, lfsPath)
    if redirects[realPath] then return false, 'A redirect with path "' .. realPath .. '" already exists' end
    redirects[realPath] = lfsPath
    return true
end

local function getRedirectPath(realPath)
    if type(realPath) ~= 'string' then return false end
    for p, r in pairs(redirects) do
        local len = #p
        local sub = realPath:sub(0, len + 1)
        if sub == p then return r end
        if sub == p .. "/" then return r .. "/" .. realPath:sub(len + 2) end
    end
    return false
end

local function patchSimple(n, l)
    return function(path, ...)
        local red = getRedirectPath(path)
        if red then return l(red, ...) end
        return n(path, ...)
    end
end

for _, v in ipairs { "newFile", "unmount", "write", "append", "lines", "load", "getDirectoryItems", "getInfo",
    "createDirectory", "remove", "mount", "newFileData" } do
    if love.filesystem[v] then nativefs[v] = patchSimple(nativefs[v], love.filesystem[v]) end
end
nativefs.getDirectoryItemsInfo = patchSimple(nativefs.getDirectoryItemsInfo, loveItemsInfo)

do
    local nRead = nativefs.read
    local lRead = love.filesystem.read
    function nativefs.read(containerOrName, nameOrSize, sizeOrNil)
        if sizeOrNil then
            local red = getRedirectPath(nameOrSize)
            if red then return lRead(containerOrName, red, sizeOrNil) end
        elseif not nameOrSize or type(nameOrSize) == 'number' or nameOrSize == 'all' then
            local red = getRedirectPath(containerOrName)
            if red then return lRead(red, nameOrSize, sizeOrNil) end
        else
            local red = getRedirectPath(nameOrSize)
            if red then return lRead(containerOrName, red, sizeOrNil) end
        end
        return nRead(containerOrName, nameOrSize, sizeOrNil)
    end
end

function nativefs.getNormalizedPath(path)
    if nativefs.getInfo(path) then return path end
    path = path:gsub("\\", "/"):gsub("/$", "")
    local parent = path:gsub("/[^/]*$", "")
    if parent == path then return path end
    local parent_dir = nativefs.getNormalizedPath(parent)
    for _, v in pairs(nativefs.getDirectoryItems(parent_dir)) do
        if (parent_dir .. "/" .. v):lower() == path:lower() then
            return parent_dir .. "/" .. v
        end
    end
    return path
end

return nativefs
