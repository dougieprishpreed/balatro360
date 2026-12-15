-- Balatro360 common setup, run in every Lua state (main and love.thread).

-- require() searches the game directory through love.filesystem, like LÖVE.
local function love_loader(name)
	local path = name:gsub("%.", "/")
	local candidates = { path .. ".lua", path .. "/init.lua" }
	for _, file in ipairs(candidates) do
		if love.filesystem.getInfo(file, "file") then
			local chunk, err = love.filesystem.load(file)
			if not chunk then error(err, 0) end
			return chunk
		end
	end
	return "\n\tno '" .. path .. ".lua' in the game directory"
end
table.insert(package.loaders, 2, love_loader)

-- Network modules don't exist on the console; give the game harmless stubs.
package.preload["https"] = function()
	return { request = function() return 0, "", {} end }
end
package.preload["luasteam"] = function()
	return { init = function() return false end }
end
-- LuaSocket: no network either. Connections fail at once, as with no server
-- listening (Steamodded tries its debug console on localhost at start-up).
package.preload["socket"] = function()
	local tcp = {}
	tcp.__index = tcp
	function tcp:settimeout() return 1 end
	function tcp:connect() return nil, "connection refused" end
	function tcp:send() return nil, "closed" end
	function tcp:receive() return nil, "closed" end
	function tcp:close() return 1 end
	return {
		tcp = function() return setmetatable({}, tcp) end,
		udp = function() return setmetatable({}, tcp) end,
		gettime = function() return love.timer.getTime() end,
		sleep = function(s) love.timer.sleep(s) end,
	}
end

-- A small io library (the C one needs a C library the console lacks): files
-- read whole and written on close, through the runtime's file access. Mods'
-- crash handlers read their sources with it.
if not io then
	local function nfs() return require("b360_nfs") end
	local File = {}
	File.__index = File
	local function fileRead(f, fmt)
		fmt = fmt or "*l"
		if type(fmt) == "number" then
			if f.pos > #f.data then return nil end
			local s = f.data:sub(f.pos, f.pos + fmt - 1)
			f.pos = f.pos + #s
			return s
		end
		fmt = fmt:gsub("^%*", "")
		local c = fmt:sub(1, 1)
		if c == "a" then
			local s = f.data:sub(f.pos)
			f.pos = #f.data + 1
			return s
		elseif c == "n" then
			local s, e = f.data:find("^%s*[-+]?%d*%.?%d+[eE]?[-+]?%d*", f.pos)
			if not s then return nil end
			f.pos = e + 1
			return tonumber(f.data:sub(s, e))
		else
			if f.pos > #f.data then return nil end
			local nl = f.data:find("\n", f.pos, true)
			local line = f.data:sub(f.pos, (nl or #f.data + 1) - 1)
			f.pos = (nl or #f.data) + 1
			if c == "L" and nl then line = line .. "\n" end
			return line
		end
	end
	function File:read(...)
		local n = select("#", ...)
		if n == 0 then return fileRead(self) end
		local out = {}
		for i = 1, n do out[i] = fileRead(self, (select(i, ...))) end
		return unpack(out, 1, n)
	end
	function File:lines(fmt)
		return function() return fileRead(self, fmt) end
	end
	function File:write(...)
		for i = 1, select("#", ...) do self.out[#self.out + 1] = tostring((select(i, ...))) end
		return self
	end
	function File:flush()
		if self.out and #self.out > 0 then
			nfs().write(self.path, table.concat(self.out), self.append or self.flushed)
			self.out, self.flushed = {}, true
		end
		return self
	end
	function File:seek(whence, offset)
		if not self.data then return 0 end
		whence, offset = whence or "cur", offset or 0
		local base = whence == "set" and 0 or (whence == "end" and #self.data or self.pos - 1)
		self.pos = math.max(0, math.min(base + offset, #self.data)) + 1
		return self.pos - 1
	end
	function File:setvbuf() return true end
	function File:close()
		if self.out then self:flush() end
		self.closed = true
		return true
	end
	local function absolute(path)
		if path:sub(1, 1) == "/" or path:match("^%a[%w]*:[/\\]") then return (path:gsub("\\", "/")) end
		return nfs().cwd() .. "/" .. path:gsub("\\", "/")
	end
	local function console(level)
		return setmetatable({ out = {}, flush = function(self)
			if #self.out > 0 then print((table.concat(self.out):gsub("\n$", ""))) end
			self.out = {}
			return self
		end, close = function() return true end }, File)
	end
	local stdout, stderr = console(), console()
	io = {
		stdout = stdout,
		stderr = stderr,
		open = function(path, mode)
			mode = mode or "r"
			local p = absolute(path)
			local m = mode:sub(1, 1)
			if m == "r" then
				local data = nfs().read(p)
				if not data then return nil, path .. ": No such file or directory", 2 end
				return setmetatable({ path = p, data = data, pos = 1 }, File)
			elseif m == "w" or m == "a" then
				if m == "w" and not nfs().write(p, "", false) then return nil, path .. ": Permission denied", 13 end
				return setmetatable({ path = p, out = {}, append = true }, File)
			end
			return nil, "invalid mode " .. mode
		end,
		lines = function(path, fmt)
			if not path then return function() return nil end end
			local f = assert(io.open(path, "r"))
			return f:lines(fmt)
		end,
		write = function(...)
			stdout:write(...)
			local s = table.concat(stdout.out)
			if s:find("\n") then stdout:flush() end
			return stdout
		end,
		read = function() return nil end,
		type = function(f)
			if getmetatable(f) ~= File then return nil end
			return f.closed and "closed file" or "file"
		end,
		close = function(f) if f then return f:close() end return true end,
	}
	package.loaded.io = io
end

-- LÖVE's utf8 module (Lua 5.3's utf8 library). charpattern is LÖVE's 5.1
-- form: a 5.1 pattern can't hold "\0" (Steamodded's crash screen failed on
-- it with "malformed pattern" and hid the real error).
package.preload["utf8"] = function()
	local utf8 = { charpattern = "[%z\1-\127\194-\244][\128-\191]*" }
	local function encode(cp)
		if cp < 0x80 then return string.char(cp) end
		if cp < 0x800 then return string.char(0xC0 + math.floor(cp / 0x40), 0x80 + cp % 0x40) end
		if cp < 0x10000 then
			return string.char(0xE0 + math.floor(cp / 0x1000), 0x80 + math.floor(cp / 0x40) % 0x40, 0x80 + cp % 0x40)
		end
		return string.char(0xF0 + math.floor(cp / 0x40000), 0x80 + math.floor(cp / 0x1000) % 0x40,
			0x80 + math.floor(cp / 0x40) % 0x40, 0x80 + cp % 0x40)
	end
	function utf8.char(...)
		local out = {}
		for i = 1, select("#", ...) do out[i] = encode((select(i, ...))) end
		return table.concat(out)
	end
	-- code point at byte i, and the byte after it; nil if invalid
	local function decode(s, i)
		local c = s:byte(i)
		if not c then return nil end
		if c < 0x80 then return c, i + 1 end
		local n, cp
		if c >= 0xF0 and c <= 0xF4 then n, cp = 3, c - 0xF0
		elseif c >= 0xE0 then n, cp = 2, c - 0xE0
		elseif c >= 0xC2 and c < 0xE0 then n, cp = 1, c - 0xC0
		else return nil end
		for k = 1, n do
			local cc = s:byte(i + k)
			if not cc or cc < 0x80 or cc > 0xBF then return nil end
			cp = cp * 0x40 + (cc - 0x80)
		end
		return cp, i + n + 1
	end
	function utf8.codepoint(s, i, j)
		i = i or 1
		if i < 0 then i = #s + i + 1 end
		j = j or i
		if j < 0 then j = #s + j + 1 end
		local out = {}
		local pos = i
		while pos <= j do
			local cp, nxt = decode(s, pos)
			if not cp then error("invalid UTF-8 code", 2) end
			out[#out + 1] = cp
			pos = nxt
		end
		return unpack(out)
	end
	function utf8.len(s, i, j)
		i = i or 1
		if i < 0 then i = #s + i + 1 end
		j = j or -1
		if j < 0 then j = #s + j + 1 end
		local n, pos = 0, i
		while pos <= j do
			local cp, nxt = decode(s, pos)
			if not cp then return nil, pos end
			n, pos = n + 1, nxt
		end
		return n
	end
	function utf8.codes(s)
		return function(str, pos)
			pos = pos or 0
			if pos > 0 then
				local _, nxt = decode(str, pos)
				pos = nxt or pos + 1
			else
				pos = 1
			end
			if pos > #str then return nil end
			local cp = decode(str, pos)
			if not cp then error("invalid UTF-8 code", 2) end
			return pos, cp
		end, s, 0
	end
	function utf8.offset(s, n, i)
		local function cont(p) local b = s:byte(p) return b and b >= 0x80 and b <= 0xBF end
		i = i or (n >= 0 and 1 or #s + 1)
		if i < 0 then i = #s + i + 1 end
		if n == 0 then
			while i > 1 and cont(i) do i = i - 1 end
			return i
		end
		if cont(i) then error("initial position is a continuation byte", 2) end
		if n > 0 then
			n = n - 1
			while n > 0 and i <= #s do
				i = i + 1
				while cont(i) do i = i + 1 end
				n = n - 1
			end
			if n == 0 then return i end
			return nil
		end
		while n < 0 and i > 1 do
			i = i - 1
			while i > 1 and cont(i) do i = i - 1 end
			n = n + 1
		end
		if n == 0 then return i end
		return nil
	end
	return utf8
end
