-- Balatro360 game hooks (embedded into the executable).
--
-- Adjusts Balatro for the console without modifying its source files:
-- hooks are attached when specific game modules finish loading through
-- require(). Nothing here contains game code; it only sets documented
-- feature flags that the game already supports for its console versions.

local hooks = {}

-- b360_config.lua in the game folder may return a table of settings:
--   F_* keys override the game's feature flags (e.g. F_RUMBLE = 1.0),
--   B360_* keys are runtime options:
--     B360_FPS = "auto"       frame rate: 60, 30 or "auto" (60 while the game
--                             keeps up, otherwise a steady 30; the default)
--     B360_SHOW_FPS = true    FPS / frame time overlay in the top left corner
--     B360_LOG_PERF = true    log frame times every 10 s, split into update /
--                             draw / present, with draw call counts
--     B360_PROFILE = true     also log the hottest Lua functions every 30 s
--                             (costs a little speed while enabled)
--     B360_GPU_PROFILE = true log the GPU time of each draw of one frame
--                             every 10 s (xSDK build)
--     B360_HALF_RES_BACKGROUND = false  draw the swirling backgrounds at full
--                             resolution (xSDK build; they're blocks of two
--                             pixels anyway, so half size looks the same)
--     B360_NATIVE_PARTICLES = false  move and draw particles in the game's
--                             own Lua (slower; the same picture)
--     B360_NATIVE_COLLISION = false  test the cursor against nodes in the
--                             game's own Lua (slower; the same result)
--     B360_CRT_BLOOM = "original"  the CRT bloom setting's own 49 samples a
--                             pixel instead of 9 (far slower on the console)
--     B360_INTERPOLATE = true at 30 fps, show a frame halfway between each
--                             two (xSDK build; 60 a second, a frame late, and
--                             in-between frames go wrong when cards reorder)
--     B360_SCREENSHOTS = true hold BACK and press RB for a screenshot in
--                             shots\ (xSDK build)
--     B360_RENDER_THREAD = false  draw on the game's thread (xSDK build; also
--                             turns interpolation off)
--     B360_SAFE_AREA = 0.9    shrink the picture for TVs that crop the edges
--     B360_STICK_DEADZONE = 0.35  the analog sticks' dead zone, 0 to 0.9 of
--                             their travel (default XInput's, about 0.25;
--                             false for none), for a stick that drifts
--     B360_STICKS = false     analog sticks off (the d-pad still works)
--     B360_MOD_SPEEDUPS = false  leave out Balatro360's own patches to
--                             Steamodded (mod_speedups.toml; read by lovely.cpp)
local user_config
local function config()
	if user_config then return user_config end
	user_config = {}
	if love.filesystem.getInfo("b360_config.lua") then
		local ok, cfg = pcall(function() return love.filesystem.load("b360_config.lua")() end)
		if ok and type(cfg) == "table" then
			user_config = cfg
		elseif not ok then
			print("b360_config.lua: " .. tostring(cfg))
		end
	end
	return user_config
end

-- Platform feature flags, applied right after Game:set_globals() runs.
local function apply_console_flags(G)
	G.F_VIDEO_SETTINGS = false   -- window modes are meaningless on a TV
	G.F_EXTERNAL_LINKS = false   -- no web browser
	G.F_CRASH_REPORTS = false
	G.F_DISCORD = false
	G.F_ENGLISH_ONLY = false
	G.F_QUIT_BUTTON = true       -- "Quit" returns to the dashboard
	G.F_RUMBLE = 0.5
	G.F_SAVE_TIMER = 30
	G.F_HIDE_BG = true           -- console versions hide the board when paused
	G.F_SOUND_THREAD = true
	G.F_NO_ERROR_HAND = false    -- show the error screen instead of exiting
	G.F_VERBOSE = false          -- like Balatro's own console versions
	local name = love.system.getUsername and love.system.getUsername()
	if type(name) == "string" and name ~= "" and love._os == "Xbox 360" then
		G.F_DISP_USERNAME = name
	end

	for k, v in pairs(config()) do
		if type(k) == "string" and k:sub(1, 2) == "F_" then G[k] = v end
	end
end

-- Frame rate (see FramePacer in src/runtime/pacing.cpp).
local function apply_frame_rate(cfg)
	if cfg.B360_INTERPOLATE ~= nil and love.graphics._b360_setInterpolation then
		love.graphics._b360_setInterpolation(cfg.B360_INTERPOLATE and true or false)
	end
	if cfg.B360_SCREENSHOTS and love.graphics._b360_allowScreenshots then
		love.graphics._b360_allowScreenshots(true)
	end
	local setter = love.graphics._b360_setFrameRate
	if not setter then return end
	local fps = cfg.B360_FPS
	if fps == nil then
		if love._os ~= "Xbox 360" then return end   -- host test runs stay unpaced
		fps = "auto"
	end
	local ok, err = pcall(setter, fps)
	if not ok then print("b360_config.lua: B360_FPS: " .. tostring(err)) end
end

-- Optional performance overlay / logging, for testing on hardware.
local function install_perf_tools(cfg)
	local log_perf = cfg.B360_LOG_PERF or cfg.B360_PROFILE or cfg.B360_LOG_MEMORY
	if cfg.B360_PROFILE and love.graphics._b360_startProfiler then
		love.graphics._b360_startProfiler(1, type(cfg.B360_PROFILE) == "number" and cfg.B360_PROFILE or 30)
	end
	if cfg.B360_GPU_PROFILE and love.graphics._b360_gpuProfile then
		love.graphics._b360_gpuProfile(type(cfg.B360_GPU_PROFILE) == "number" and cfg.B360_GPU_PROFILE or 10)
	end
	local window = type(cfg.B360_LOG_PERF) == "number" and cfg.B360_LOG_PERF or 10
	if not (cfg.B360_SHOW_FPS or log_perf) then return end
	local graphics = love.graphics
	local timer = love.timer
	local present = graphics.present
	local frame_info = graphics._b360_getFrameInfo
	local last = timer.getTime()
	local shown_ms, acc, worst, frames, window_start = 0, 0, 0, 0, last
	local upd, drw, pres, calls, verts = 0, 0, 0, 0, 0
	local font

	-- love.run looks these up every frame, so wrapping them measures the
	-- game's update and draw (Lua plus the C++ work they cause).
	local update, draw = love.update, love.draw
	if log_perf and update and draw then
		love.update = function(...)
			local t = timer.getTime()
			update(...)
			upd = upd + timer.getTime() - t
		end
		love.draw = function(...)
			local t = timer.getTime()
			draw(...)
			drw = drw + timer.getTime() - t
		end
	end

	graphics.present = function(...)
		local now = timer.getTime()
		local ms = (now - last) * 1000
		last = now
		acc = acc + ms
		frames = frames + 1
		if ms > worst then worst = ms end
		shown_ms = shown_ms * 0.9 + ms * 0.1
		if log_perf then
			local st = graphics.getStats()
			calls = calls + st.drawcalls
			verts = verts + (st.b360_vertices or 0)
		end
		if now - window_start >= window then
			if log_perf then
				local vb, _, lerp = 1, 0, false
				if frame_info then vb, _, lerp = frame_info() end
				local mb = graphics._b360_freeMemory and graphics._b360_freeMemory()
				print(string.format("[perf] %d frames, avg %.1f ms (%.1f fps, target %d%s), worst %.1f ms, Lua heap %.1f MB%s",
					frames, acc / frames, 1000 * frames / acc, vb == 2 and 30 or 60, lerp and ", shown at 60 interpolated" or "",
					worst, collectgarbage("count") / 1024, mb and string.format(", %.0f MB free", mb) or ""))
				print(string.format("[perf]   per frame: update %.1f ms, draw %.1f ms, present %.1f ms, %d draw calls, %d vertices",
					upd * 1000 / frames, drw * 1000 / frames, pres * 1000 / frames, calls / frames, verts / frames))
				if cfg.B360_LOG_MEMORY and graphics._b360_memory then
					local m, M = graphics._b360_memory(), 1048576
					print(string.format("[mem] %s Lua %.1f (slabs %.1f), C heap %.1f (held %.1f), images %.1f, canvases %.1f of %.1f, sounds %.1f, music %.1f",
						m.free and string.format("%.0f free,", m.free / M) or "", collectgarbage("count") / 1024,
						m.lua_slabs / M, m.heap / M, m.heap_held / M, m.images / M, m.canvases / M, m.canvases_asked / M,
						m.sounds / M, m.music / M))
					local t = m.title
					if t then
						print(string.format("[mem] title %.0f: available %.0f, image %.1f, stacks %.1f, heap %.1f, physical %.1f, virtual %.1f, pool %.1f, page tables %.1f, cache %.1f",
							t.total / M, t.available / M, t.image / M, t.stacks / M, t.heap / M, t.physical / M, t.virtual / M,
							t.pool / M, t.page_tables / M, t.cache / M))
					end
				end
			end
			acc, worst, frames, window_start = 0, 0, 0, now
			upd, drw, pres, calls, verts = 0, 0, 0, 0, 0
		end
		if cfg.B360_SHOW_FPS then
			font = font or graphics.newFont("resources/fonts/m6x11plus.ttf", 24)
			graphics.push("all")
			graphics.setCanvas()
			graphics.setShader()
			graphics.origin()
			local text
			if frame_info then
				local vb, cpu, lerp = frame_info()
				if lerp then
					-- Each game frame and one halfway to it are shown.
					text = string.format("%d FPS (game %d)  %.1f ms  CPU %.1f ms  [30>60]", 2 * timer.getFPS(),
						timer.getFPS(), shown_ms, cpu)
				else
					text = string.format("%d FPS  %.1f ms  CPU %.1f ms  [%s]", timer.getFPS(), shown_ms, cpu,
						vb == 2 and "30" or "60")
				end
			else
				text = string.format("%d FPS  %.1f ms", timer.getFPS(), shown_ms)
			end
			graphics.setColor(0, 0, 0, 0.6)
			graphics.rectangle("fill", 8, 8, font:getWidth(text) + 16, font:getHeight() + 8)
			graphics.setColor(1, 1, 1, 1)
			graphics.print(text, font, 16, 12)
			graphics.pop()
		end
		local t = timer.getTime()
		local r = present(...)
		pres = pres + timer.getTime() - t
		return r
	end
end

hooks["game"] = function()
	if type(Game) ~= "table" or type(Game.init) ~= "function" then return end
	local orig_init = Game.init
	Game.init = function(self, ...)
		local r = orig_init(self, ...)
		apply_console_flags(self)
		return r
	end
	-- Pixel Art Smoothing loads every texture again (the 2x set is ~170 MB
	-- with mipmaps), and the old set goes only when the garbage collector
	-- gets to its images, which Balatro allows 0.3 ms a frame: turning it
	-- off and on kept three sets at once and ran the console out of memory
	-- (issue #3). Collect right away; the render thread frees the textures
	-- once the frames using them are drawn.
	--
	-- Even so, the new set loaded while the old one was still there, and the
	-- console ran out of memory turning it on again in a run. So the old
	-- set's memory goes first: set_render_settings loads every atlas it
	-- loaded before again, and points every sprite at the new one before
	-- anything is drawn.
	if type(Game.set_render_settings) == "function" then
		local orig_render_settings = Game.set_render_settings
		local graphics = love.graphics
		local unload, free_mb = graphics._b360_unloadImages, graphics._b360_freeMemory
		local function old_images(self, list, lists, atlases)
			for _, defs in ipairs(lists) do
				for _, def in ipairs(defs) do
					local atlas = def.name and atlases[def.name]
					if type(atlas) == "table" and atlas.image then list[#list + 1] = atlas.image end
				end
			end
		end
		Game.set_render_settings = function(self, ...)
			local unloaded = 0
			if unload and type(self.ASSET_ATLAS) == "table" and type(self.ANIMATION_ATLAS) == "table" then
				local list = {}
				old_images(self, list, {self.asset_atli or {}, self.asset_images or {}}, self.ASSET_ATLAS)
				old_images(self, list, {self.animation_atli or {}}, self.ANIMATION_ATLAS)
				if #list > 0 then unloaded = unload(list) end
			end
			local r = orig_render_settings(self, ...)
			collectgarbage("collect")
			if unloaded > 0 then
				local st = graphics.getStats()
				local mb = free_mb and free_mb()
				print(string.format("[b360] textures reloaded: %d images, %.0f MB%s", st.images,
					st.texturememory / 1048576, mb and string.format(", %.0f MB free", mb) or ""))
			end
			return r
		end
	end
	-- Fonts load on first use (Balatro creates one per language, 60+ MB in
	-- total). Load the current language's font while the game is still
	-- starting up, instead of when the main menu first shows text. The
	-- main menu's profile button checks the gamertag's glyphs in the
	-- "all1" font (GoNotoCurrent, 14.5 MB, 0.76 s from USB), so load that
	-- one now too when the gamertag is shown.
	if type(Game.set_language) == "function" then
		local orig_set_language = Game.set_language
		Game.set_language = function(self, ...)
			local r = orig_set_language(self, ...)
			local font = self.LANG and self.LANG.font and self.LANG.font.FONT
			if font then pcall(font.getWidth, font, "0") end
			local all1 = self.F_DISP_USERNAME and self.LANGUAGES and self.LANGUAGES.all1
			font = all1 and all1.font and all1.font.FONT
			if font then pcall(font.getWidth, font, "0") end
			return r
		end
	end
end

-- Two things Balatro keeps for the rest of a run, drawing and updating
-- them every frame although nothing shows: a PC never notices, but on the
-- console a run got slower ante by ante (by ante 8, twice the draw calls
-- and a third more Lua work in every screen than at ante 1).
--
-- Each round's "Cash Out" button is a UIBox of its own whose major is the
-- round summary (functions/common_events.lua); removing the summary leaves
-- it in G.I.UIBOX, off screen. A UIBox removed here takes the UIBoxes
-- still aligned to it along. That's role.major, which the game re-points:
-- config.major keeps the first major, and the tags on the HUD are each
-- aligned to the one before, so a used-up Double Tag took the tags it had
-- just added with it (1.0.1).
hooks["engine/ui"] = function()
	if type(UIBox) ~= "table" or type(UIBox.remove) ~= "function" then return end
	local remove = UIBox.remove
	UIBox.remove = function(self, ...)
		local r = remove(self, ...)
		local list = G and G.I and G.I.UIBOX
		if list then
			local minors
			for _, box in ipairs(list) do
				if box ~= self and box.role and box.role.major == self then
					minors = minors or {}
					minors[#minors + 1] = box
				end
			end
			if minors then
				for _, box in ipairs(minors) do
					if not box.REMOVED then box:remove() end
				end
			end
		end
		return r
	end
end

-- Each defeated blind leaves its dissolve particles (blind.lua,
-- Blind:defeat) among the run-long Blind's children and in G.I.MOVEABLE,
-- emptied after a second. Remove the last defeat's before the next.
hooks["blind"] = function()
	if type(Blind) ~= "table" or type(Blind.defeat) ~= "function" then return end
	local defeat = Blind.defeat
	Blind.defeat = function(self, ...)
		local old = self.children and self.children.particles
		if type(old) == "table" and type(old.remove) == "function" and not old.REMOVED then
			old:remove()
			self.children.particles = nil
		end
		return defeat(self, ...)
	end
end

-- FNV-1a of a string, as an unsigned 32-bit number.
local function fnv1a(s)
	local bxor = bit.bxor
	local h = 2166136261
	for i = 1, #s do
		h = bxor(h, s:byte(i))
		if h < 0 then h = h + 4294967296 end
		-- h * 16777619 mod 2^32, exact in doubles: 16777619 = 2^24 + 403.
		h = (h * 403 + (h % 256) * 16777216) % 4294967296
	end
	return h
end

-- A game file as it was loaded: with mods, Lovely's patches applied
-- (lovely.cpp). The native versions below check the code they replace in
-- this, so a mod's patch to it keeps the game's own.
local function game_source(file)
	local patched = love.filesystem._b360_patchedSource
	if patched then return patched(file) end
	return love.filesystem.read(file)
end

-- Mods (Lovely, Steamodded) are loaded.
local function modded()
	return package.preload.lovely ~= nil
end

-- Particle systems (engine/particles.lua) move and draw every particle in
-- Lua each frame: a Planet pack's sky keeps ~200 alive, ~15% of that screen's
-- work. Spawning stays the game's (it draws on math.random); moving and
-- drawing go to love.graphics._b360_particles*, which do the same arithmetic
-- in C++ (l_graphics.cpp). Only for the particles.lua it was written
-- against (Balatro 1.0.1o); any other keeps the game's own.
local PARTICLES_FNV = 2516319127
hooks["engine/particles"] = function()
	local graphics = love.graphics
	if type(Particles) ~= "table" or not graphics._b360_particlesMove or type(bit) ~= "table" then return end
	if config().B360_NATIVE_PARTICLES == false then return end
	local source = game_source("engine/particles.lua")
	if not source or fnv1a(source) ~= PARTICLES_FNV then
		print("[b360] particles: the game's own (engine/particles.lua isn't the one this runtime knows)")
		return
	end
	local new_list, adopt = graphics._b360_newParticleList, graphics._b360_particlesAdopt
	local move_all, draw_all = graphics._b360_particlesMove, graphics._b360_particlesDraw
	local update = Particles.update
	local function native(self)
		local list = rawget(self, "_b360_list")
		if not list then
			list = new_list()
			self._b360_list = list
			self._b360_palette = {}
		end
		adopt(list, self.particles, self._b360_palette)
		return list
	end
	Particles.update = function(self, dt)
		update(self, dt)
		native(self)
	end
	Particles.move = function(self, dt)
		if G.SETTINGS.paused and not self.created_on_pause then return end
		Moveable.move(self, dt)
		if self.timer_type ~= "REAL" then dt = dt * G.SPEEDFACTOR end
		move_all(native(self), self.particles, dt, self.scale, self.lifespan)
	end
	Particles.draw = function(self, alpha)
		alpha = alpha or 1
		prep_draw(self, 1)
		graphics.translate(self.T.w / 2, self.T.h / 2)
		draw_all(native(self), self._b360_palette, alpha, 1 - self.fade_alpha)
		graphics.pop()
		add_to_drawhash(self)
		self:draw_boundingrect()
	end
end

-- Every frame the controller tests the cursor against every node drawn
-- (Controller:get_cursor_collision), ~9-11% of each screen's Lua work:
-- Node:collides_with_point and the point helpers it calls go to
-- love._b360_collidesWithPoint (l_accel.cpp), the same arithmetic in C++.
-- UIElement's own calls Node.collides_with_point; flatten_classes copies it
-- into the subclasses. Only for the functions it was written against
-- (Node:collides_with_point up to the next function, and the helpers). With
-- mods, the version that also fills the node's ARGS.collides_with_point_point,
-- which Steamodded reads (issue #9).
local COLLIDES_FNV, POINT_HELPERS_FNV = 2519979600, 2754489206
hooks["engine/node"] = function()
	local collides = modded() and love._b360_collidesWithPointArgs or love._b360_collidesWithPoint
	if type(Node) ~= "table" or not collides or type(bit) ~= "table" then return end
	if config().B360_NATIVE_COLLISION == false then return end
	local node = game_source("engine/node.lua") or ""
	local n1 = node:find("function Node:collides_with_point(", 1, true)
	local n2 = n1 and node:find("\nfunction ", n1 + 1, true)
	local misc = game_source("functions/misc_functions.lua") or ""
	local a = misc:find("function point_translate(", 1, true)
	local z = misc:find("function lighten(", 1, true)
	if not n1 or not n2 or fnv1a(node:sub(n1, n2 - 1)) ~= COLLIDES_FNV or not a or not z
		or fnv1a(misc:sub(a, z - 1)) ~= POINT_HELPERS_FNV then
		print("[b360] cursor collision: the game's own (Node:collides_with_point isn't the one this runtime knows)")
		return
	end
	Node.collides_with_point = collides
end

-- Helpers for Balatro360's own patches to Steamodded (src/lua/mod_speedups.toml,
-- where each one's reason is). Global so patched game and Steamodded files
-- reach them; unused when no mod is installed.
B360 = {}

-- The one-entry "no shader" list SMODS.resolve_ui_shaders gives an element
-- without a shader. Read only.
B360.NO_SHADERS = { false }

-- Moveable:align_to_major, for an object attached to another ('Minor'),
-- after Steamodded's own check: true when the place Steamodded would work
-- out is the one it already has. Its alignment, offset, size, rotation,
-- scale and parallax and its major's size are as they were when it was last
-- placed, and so is its major's chain: the offset and parallax of each
-- object up to the top-level one (Moveable:get_major adds those up) and the
-- top one's size. Steamodded then moves it with its major again only when
-- something changed, as the game does; while the top one moves, it's moved
-- anyway.

-- A number that changes whenever m's chain does; each object's is worked
-- out once a frame. nil: not a chain this knows.
local function chain_version(m, frame, depth)
	if m.b360_chain_frame == frame then return m.b360_chain end
	if depth > 32 then return nil end
	local r = m.role
	local v = m.b360_chain or 0
	if r.role_type == "Major" then
		local T = m.T
		if m.b360_cw ~= T.w or m.b360_ch ~= T.h then
			m.b360_cw, m.b360_ch = T.w, T.h
			v = v + 1
		end
	else
		local mo, ml, up = r.offset, m.layered_parallax, r.major
		if not mo or not ml or not up then return nil end
		local uv = chain_version(up, frame, depth + 1)
		if uv == nil then return nil end
		if m.b360_cu ~= up or m.b360_cv ~= uv or m.b360_cx ~= mo.x or m.b360_cy ~= mo.y or m.b360_lx ~= ml.x
			or m.b360_ly ~= ml.y then
			m.b360_cu, m.b360_cv, m.b360_cx, m.b360_cy, m.b360_lx, m.b360_ly = up, uv, mo.x, mo.y, ml.x, ml.y
			v = v + 1
		end
	end
	m.b360_chain, m.b360_chain_frame = v, frame
	return v
end

function B360.align_same(self)
	if self.NEW_ALIGNMENT then return false end
	local a = self.alignment
	local po, off = a.prev_offset, a.offset
	if not po or po.x ~= off.x or po.y ~= off.y or a.prev_type ~= a.type then return false end
	local tl = a.type_list
	if (tl.m or tl.c) and self.Mid ~= self then return false end
	local role = self.role
	local major, ro, lp, T = role.major, role.offset, self.layered_parallax, self.T
	if not major or not ro or not lp then return false end
	local cv = chain_version(major, G.FRAMES.MOVE, 0)
	if cv == nil then return false end
	local MT = major.T
	local s = a.b360_placed
	if s and s[1] == major and s[2] == cv and s[3] == MT.w and s[4] == MT.h and s[5] == T.w and s[6] == T.h
		and s[7] == T.r and s[8] == T.scale and s[9] == ro and s[10] == ro.x and s[11] == ro.y and s[12] == lp.x
		and s[13] == lp.y then
		return true
	end
	if not s then
		s = {}
		a.b360_placed = s
	end
	s[1], s[2], s[3], s[4], s[5], s[6], s[7] = major, cv, MT.w, MT.h, T.w, T.h, T.r
	s[8], s[9], s[10], s[11], s[12], s[13] = T.scale, ro, ro.x, ro.y, lp.x, lp.y
	return false
end

-- G.FUNCS.HUD_blind_debuff (Steamodded's, called each frame): true when the
-- blind's lines, their count, the panel's children and size are as they
-- were last frame, so its layout would come out the same.
function B360.blind_lines_same(e)
	local blind = G.GAME.blind
	local lines = blind.loc_debuff_lines
	local box = e.UIBox
	local n = #lines
	local s = e.b360_lines
	if s and not blind.update_loc_debuff_lines and s.lines == lines and s.n == n and s.children == #e.children
		and s.w == box.T.w and s.h == box.T.h then
		local same = true
		for i = 1, n do
			if s[i] ~= lines[i] then
				same = false
				break
			end
		end
		if same then return true end
	end
	if not s then
		s = {}
		e.b360_lines = s
	end
	for i = n + 1, s.n or 0 do s[i] = nil end
	for i = 1, n do s[i] = lines[i] end
	s.lines, s.n, s.children, s.w, s.h = lines, n, #e.children, box.T.w, box.T.h
	return false
end

-- CardArea:handle_card_limit (Steamodded's, each frame): true when the
-- hand's card limit (or the profile) differs from the last check's.
function B360.hand_size_changed(area)
	local slots = area.config.card_limits.total_slots
	local profile = G.SETTINGS.profile
	if area.b360_slots == slots and area.b360_profile == profile then return false end
	area.b360_slots, area.b360_profile = slots, profile
	return true
end

-- Game:draw (Steamodded's screen shaders): Steamodded's loop, except the last
-- shader that applies draws to the screen, as the unmodded game draws its
-- CRT pass (over the screen as love.run cleared it), instead of into a
-- canvas that's then copied there. Which ones apply is asked first, in
-- order, then they're drawn in order.
local applying = {}
function B360.screen_shaders(game)
	local last_canvas = game.CANVAS
	G.SHADER_CANVAS_A = G.SHADER_CANVAS_A or SMODS.create_canvas()
	G.SHADER_CANVAS_B = G.SHADER_CANVAS_B or SMODS.create_canvas()
	local n = 0
	for _, key in ipairs(SMODS.ScreenShader.obj_buffer) do
		local shader = SMODS.ScreenShaders[key]
		if (shader.should_apply and shader:should_apply()) or (not shader.should_apply) then
			n = n + 1
			applying[n] = shader
		end
	end
	for i = 1, n do
		local shader = applying[i]
		applying[i] = nil
		local shader_object = G.SHADERS[shader.shader]
		assert(shader_object, "Shader " .. shader.key .. " not found in G.SHADERS")
		local current_canvas = (last_canvas == G.SHADER_CANVAS_A) and G.SHADER_CANVAS_B or G.SHADER_CANVAS_A
		if shader.send_vars then
			local vars = shader:send_vars()
			for k, v in pairs(vars) do
				shader_object:send(k, unpack((type(v) == "table" and v.array) and v.array or { v }))
			end
		end
		if i == n and not G.AA_CANVAS then
			love.graphics.setCanvas()
			shader:draw(shader_object, last_canvas)
			last_canvas = nil
		else
			love.graphics.setCanvas(current_canvas)
			shader:draw(shader_object, last_canvas)
			last_canvas = current_canvas
		end
	end
	love.graphics.setCanvas()
	love.graphics.setShader()
	if last_canvas then
		love.graphics.clear({ 0, 0, 0, 1 })
		love.graphics.draw(last_canvas, 0, 0)
	end
end

-- Steamodded's enhancement cache (see mod_speedups.toml): emptied at most
-- once a frame, and only when something may have changed an answer since.
-- Changes are seen through the methods that change cards (wrapped on the
-- first frame, outside every mod's own wrappers), through calculations
-- other than enhancement checks, and through the game state and blind;
-- other answers are refreshed within 15 frames.
local enh = { version = 0, seen = -1, frames = 0 }
-- Every change that drops every answer comes through here. B360.enh_trace
-- (a test mod can set it) is told what each change was.
local function bump(what, obj)
	enh.version = enh.version + 1
	if B360.enh_trace then B360.enh_trace(what, obj) end
end
-- A playing card's own change (dealt, discarded, enhanced, given an edition
-- or seal) drops only its own answer, as Steamodded's own invalidation does.
-- A change to a joker, consumable or voucher in play drops every answer;
-- cards elsewhere (shop, packs, the booster being opened) aren't asked in
-- enhancement checks, so their changes drop nothing.
local function playing(card)
	return type(card) == "table" and card.playing_card ~= nil
end
local function in_play(card)
	if type(card) ~= "table" then return true end
	local area = card.area
	return card.added_to_deck or area == G.jokers or area == G.consumeables or area == G.vouchers
end
local function in_play_area(area)
	return area == G.jokers or area == G.consumeables or area == G.vouchers
end
-- Calculations that only ask (as Steamodded's getter contexts do): previews
-- of the selected hand, debuff and flip checks, which card a pack makes.
-- Any other calculation (scoring, joker effects, opening a pack) drops
-- every answer.
local function query(context)
	return context.check_enhancement or context.mod_probability or context.fix_probability
		or context.evaluate_poker_hand or context.modify_scoring_hand or (context.debuff_hand and context.check)
		or context.debuff_card or context.stay_flipped or context.create_booster_card
end
local function forget(card, ...)
	local data = SMODS.enh_cache.data
	if data then data[card] = nil end
	return ...
end
local function enh_watch()
	enh.watching = true
	local function wrap_card(name)
		local f = Card[name]
		if type(f) ~= "function" then return end
		local label = "Card:" .. name
		local function after(self, ...)
			if in_play(self) then bump(label, self) end
			return ...
		end
		Card[name] = function(self, ...)
			if playing(self) then
				forget(self)
				return forget(self, f(self, ...))
			end
			if in_play(self) then bump(label, self) end
			return after(self, f(self, ...))
		end
	end
	for _, name in ipairs({"set_ability", "set_edition", "set_seal", "set_base", "add_sticker", "remove_sticker",
		"add_to_deck", "remove_from_deck", "remove", "quantum_set_ability"}) do
		wrap_card(name)
	end
	local function wrap_area(name)
		local f = CardArea[name]
		if type(f) ~= "function" then return end
		local label = "CardArea:" .. name
		local function after(...)
			bump(label)
			return ...
		end
		CardArea[name] = function(self, card, ...)
			if in_play_area(self) or (not playing(card) and in_play(card)) then
				bump(label, card)
				return after(f(self, card, ...))
			end
			if playing(card) then
				forget(card)
				return forget(card, f(self, card, ...))
			end
			return f(self, card, ...)
		end
	end
	wrap_area("emplace")
	wrap_area("remove_card")
	local cache = SMODS.enh_cache
	local write = cache.write
	cache.write = function(self, key, value)
		if value == nil and not playing(key) and in_play(key) then bump("enh_cache:write", key) end
		return write(self, key, value)
	end
	local function not_a_query(context)
		if type(context) ~= "table" or not query(context) then bump("calculation", context) end
	end
	local calc = SMODS.calculate_context
	if type(calc) == "function" then
		SMODS.calculate_context = function(context, ...)
			not_a_query(context)
			return calc(context, ...)
		end
	end
	if type(eval_card) == "function" then
		local ev = eval_card
		eval_card = function(card, context, ...)
			not_a_query(context)
			return ev(card, context, ...)
		end
	end
end

function B360.enh_frame()
	if not enh.watching then enh_watch() end
	enh.frames = enh.frames + 1
	local blind = G.GAME and G.GAME.blind
	local key = blind and blind.config and blind.config.blind
	local disabled = blind and blind.disabled
	if enh.version ~= enh.seen or G.STATE ~= enh.state or key ~= enh.blind or disabled ~= enh.disabled then
		SMODS.enh_cache:clear()
		enh.seen, enh.state, enh.blind, enh.disabled = enh.version, G.STATE, key, disabled
	else
		-- Answers that depend on something else (a joker's own counters,
		-- money, time) are asked again within 15 frames: a fifteenth of the
		-- cards each frame, so no frame recalculates the whole deck.
		local slot = enh.frames % 15
		local data = SMODS.enh_cache.data
		for card in pairs(data) do
			if (type(card.ID) == "number" and card.ID or 0) % 15 == slot then data[card] = nil end
		end
	end
end

-- SMODS.get_enhancements' set for has_enhancement and
-- has_playing_card_property, which only read it: the cached table itself,
-- or one shared per enhancement when quantum enhancements are off. Through
-- SMODS.get_enhancements when another mod has replaced it.
local no_enhancement, one_enhancement = {}, setmetatable({}, { __mode = "k" })
function B360.enhancements(card)
	if SMODS.get_enhancements ~= B360.enh_fn then return SMODS.get_enhancements(card) end
	if not SMODS.optional_features.quantum_enhancements or not G.hand or G.OVERLAY_MENU then
		local center = card.config.center
		if card.ability.set ~= "Enhanced" then return no_enhancement end
		local t = one_enhancement[center]
		if not t then
			t = { [center.key] = true }
			one_enhancement[center] = t
		end
		return t
	end
	local t = SMODS.enh_cache.data[card]
	if t then return t end
	return SMODS.get_enhancements(card)
end

-- Card:draw (Steamodded's): the draw steps in SMODS.DrawStep.obj_buffer's
-- order, as Steamodded runs them. For a step using Steamodded's own checks,
-- whether it applies depends on the layer and its conditions (vortex,
-- facing, front_hidden; Steamodded's check passes any other key), so those
-- are worked out once a frame (G.FRAMES.DRAW) and the card's fields tested
-- here. A step whose checks a mod replaced is asked as Steamodded asks it.
local step_check, step_check_one
local step_lists, step_frame = {}, nil
function B360.capture_draw_steps()
	step_check = SMODS.DrawStep.check_conditions
	step_check_one = SMODS.DrawStep.check_individual_condition
end
local ASK, ALWAYS, TEST = 1, 2, 3
local function step_list(layer)
	local l = {}
	local steps = SMODS.DrawSteps
	for _, k in ipairs(SMODS.DrawStep.obj_buffer) do
		local s = steps[k]
		local conds = s.conditions
		if s.check_conditions ~= step_check or s.check_individual_condition ~= step_check_one
			or type(conds) ~= "table" or type(s.layers) ~= "table" then
			l[#l + 1] = { s, ASK }
		elseif s.layers[layer] then
			local vortex, facing, hidden
			for ck, cv in pairs(conds) do
				if ck == "vortex" then vortex = cv
				elseif ck == "facing" then facing = cv
				elseif ck == "front_hidden" then hidden = cv end
			end
			if vortex == nil and facing == nil and hidden == nil then
				l[#l + 1] = { s, ALWAYS }
			else
				l[#l + 1] = { s, TEST, vortex, facing, hidden }
			end
		end
	end
	return l
end
function B360.draw_steps(card, layer)
	local frame = G.FRAMES.DRAW
	if frame ~= step_frame then
		step_frame = frame
		step_lists = {}
	end
	local l = step_lists[layer]
	if not l then
		l = step_list(layer)
		step_lists[layer] = l
	end
	for i = 1, #l do
		local e = l[i]
		local s, how = e[1], e[2]
		if how == ALWAYS then
			s.func(card, layer)
		elseif how == TEST then
			local v, f, h = e[3], e[4], e[5]
			if (v == nil or (not not card.vortex) == v) and (f == nil or card.sprite_facing == f)
				and (h == nil or (not not card.front_hidden) == h) then
				s.func(card, layer)
			end
		elseif s:check_conditions(card, layer) then
			s.func(card, layer)
		end
	end
end

-- Performance: Balatro's classes (engine/object.lua, the SNKRX/classic
-- pattern) resolve methods through a chain of __index tables, e.g.
-- Card -> Moveable -> Node -> Object. Plain Lua 5.1 pays for every hop on
-- every method call (LuaJIT mostly optimises it away). Once all game code is
-- loaded, copy inherited methods into each subclass so lookups resolve in
-- one hop. Metatables are untouched, so Object:is() and explicit
-- Parent.method(self) calls keep working, and subclass overrides win.
local function flatten_classes()
	if type(Object) ~= "table" then return 0 end
	local classes = {}
	local function is_class(t)
		return type(t) == "table" and rawget(t, "__index") == t and rawget(t, "super") ~= nil
	end
	for _, v in pairs(_G) do
		if is_class(v) then classes[#classes + 1] = v end
	end
	local copied = 0
	for _, cls in ipairs(classes) do
		local parent = rawget(cls, "super")
		local depth = 0
		while type(parent) == "table" and depth < 32 do
			for k, v in pairs(parent) do
				if type(v) == "function" and type(k) == "string" and k:sub(1, 2) ~= "__"
					and rawget(cls, k) == nil then
					rawset(cls, k, v)
					copied = copied + 1
				end
			end
			parent = rawget(parent, "super")
			depth = depth + 1
		end
	end
	return copied, #classes
end

-- The swirling backgrounds (background.fs in a run, splash.fs on the title
-- screen) cover the screen in blocks of about two pixels, and are each
-- frame's most costly draw after the CRT pass: draw them at half size.
local HALF_RES_SHADERS = { ["background.fs"] = true, ["splash.fs"] = true }

-- The CRT effect's bloom (Settings > Graphics) sums a 7x7 grid of samples
-- for every pixel of the screen: 49 texture reads in a loop, about 75 ms a
-- frame on the console. These 9 reads, every other one of the grid's inner
-- 5x5, weighted to give the same total, look nearly the same for a soft
-- glow. B360_CRT_BLOOM = "original" keeps the game's loop.
-- Each tap is the game's: the darkest channel past 0.6, stretched to 0..1
-- (max(2.5*c - 1.5, 0) per channel, then the minimum, is the same thing).
-- Its weight is the game's 2 - |i+j|/6 for the tap's place in the grid,
-- times 79.33/15.33 (the 7x7's weights over these 9's), over 9.
local BLOOM_TAPS = {
	{ -2, -2, "0.766506" }, { 0, -2, "0.958132" }, { 2, -2, "1.149758" },
	{ -2, 0, "0.958132" }, { 0, 0, "1.149758" }, { 2, 0, "0.958132" },
	{ -2, 2, "1.149758" }, { 0, 2, "0.958132" }, { 2, 2, "0.766506" },
}
local function bloom_code()
	local lines = {
		"        MY_HIGHP_OR_MEDIUMP vec4 samp;",
		"        MY_HIGHP_OR_MEDIUMP float glow = 0.0;",
	}
	for _, t in ipairs(BLOOM_TAPS) do
		lines[#lines + 1] = string.format("        samp = Texel(tex, tc + vec2(%.4f, %.4f));", 0.0015 * t[1], 0.0015 * t[2])
		lines[#lines + 1] = "        glow += max(2.5*min(min(samp.r, samp.g), samp.b) - 1.5, 0.)*" .. t[3] .. ";"
	end
	lines[#lines + 1] = "        col = vec4(glow);"
	return table.concat(lines, "\n") .. "\n"
end

local function fast_bloom(source)
	local first = source:find("MY_HIGHP_OR_MEDIUMP float bloom_dist", 1, true)
	local last_s, last_e = source:find("col /= float(BLOOM_AMT*BLOOM_AMT);", 1, true)
	if not first or not last_s or last_s < first then return nil end
	-- Back to the start of the line, so the replacement keeps its indent.
	while first > 1 and source:sub(first - 1, first - 1) ~= "\n" do first = first - 1 end
	return source:sub(1, first - 1) .. bloom_code() .. source:sub(last_e + 1)
end

local function install_shader_hooks(cfg)
	local graphics = love.graphics
	local half_res = cfg.B360_HALF_RES_BACKGROUND ~= false and graphics._b360_setHalfResolution
	local bloom = cfg.B360_CRT_BLOOM ~= "original"
	-- Steamodded patches each game shader with lovely.apply_patches and
	-- passes newShader the patched code: note which file each code is.
	local shader_file = {}
	local ok, lovely = pcall(require, "lovely")
	if ok and type(lovely) == "table" and type(lovely.apply_patches) == "function" then
		local apply = lovely.apply_patches
		lovely.apply_patches = function(name, code, ...)
			local r, err = apply(name, code, ...)
			if type(name) == "string" and type(r) == "string" and (name == "CRT.fs" or HALF_RES_SHADERS[name]) then
				shader_file[r] = name
			end
			return r, err
		end
	end
	local new_shader = graphics.newShader
	graphics.newShader = function(code, ...)
		local file = type(code) == "string" and (shader_file[code] or not code:find("\n") and code:match("([^/]+)$"))
		if file == "CRT.fs" and bloom then
			local source = shader_file[code] and code or love.filesystem.read(code)
			local patched = source and fast_bloom(source)
			if patched then
				code = patched
			else
				print("[b360] CRT.fs: the bloom loop wasn't found; drawing the game's own")
			end
		end
		local shader = new_shader(code, ...)
		if half_res and file and HALF_RES_SHADERS[file] then
			graphics._b360_setHalfResolution(shader, true)
		end
		return shader
	end
end

-- Analog sticks (see l_joystick.cpp): round dead zones of XInput's sizes
-- by default. B360_STICK_DEADZONE sets both sticks' (0 to 0.9 of their
-- travel; false or 0 for none) and B360_STICKS = false turns them off, for
-- a stick that drifts and puts Balatro's cursor on the screen (issue #8).
local function apply_stick_config(cfg)
	local set = love.joystick and love.joystick._b360_setSticks
	if not set then return end
	local dz = cfg.B360_STICK_DEADZONE
	if dz == false then dz = 0 end
	if dz ~= nil and type(dz) ~= "number" then
		print("b360_config.lua: B360_STICK_DEADZONE should be a number or false")
		dz = nil
	end
	set(cfg.B360_STICKS ~= false, dz)
	if cfg.B360_STICKS == false then
		print("[b360] analog sticks off")
	elseif dz then
		print(string.format("[b360] stick dead zone %.2f", dz))
	end
end

-- love.resize: Balatro calls it at every stage change (the main menu, a
-- run) and makes its screen canvas again; Steamodded makes two shader
-- canvases and a stencil buffer there too. The old ones stay in memory
-- until the garbage collector frees them, so each change briefly needed
-- both sets (~3.6 MB a canvas at 720p): a console run with mods, at 5 MB
-- free, left the screen black after Exit to Menu. The console's screen
-- never changes size, so a canvas asked for there with the size and
-- format of one being replaced is that one, handed back. A canvas made
-- there and later kept elsewhere is never replaced by these, so handing
-- one back can't take it from anything.
local function reuse_canvases_on_resize()
	local orig = love.resize
	if type(orig) ~= "function" then return end
	local made_here = setmetatable({}, { __mode = "k" })   -- canvas -> format
	love.resize = function(...)
		local spare = {}
		local function keep(c)
			if made_here[c] then spare[#spare + 1] = c end
		end
		if G then
			keep(G.CANVAS)
			keep(G.AA_CANVAS)
			keep(G.SHADER_CANVAS_A)
			keep(G.SHADER_CANVAS_B)
		end
		if SMODS then keep(SMODS.stencil_canvas) end
		local newCanvas = love.graphics.newCanvas
		love.graphics.newCanvas = function(w, h, settings, ...)
			local gw, gh = love.graphics.getDimensions()
			local dpi = type(settings) == "table" and settings.dpiscale or 1
			local fmt = type(settings) == "table" and settings.format or "normal"
			local pw = math.floor((w or gw) * dpi + 0.5)
			local ph = math.floor((h or gh) * dpi + 0.5)
			for i = 1, #spare do
				local c = spare[i]
				local cw, ch = c:getPixelDimensions()
				if cw == pw and ch == ph and made_here[c] == fmt and c:getDPIScale() == dpi then
					table.remove(spare, i)
					return c
				end
			end
			local c = newCanvas(w, h, settings, ...)
			made_here[c] = fmt
			return c
		end
		local ok, a, b = pcall(orig, ...)
		love.graphics.newCanvas = newCanvas
		if not ok then error(a, 0) end
		return a, b
	end
end

-- Balatro's nuGC (each frame) gives Lua's collector 0.3 ms and stops it
-- otherwise; it collects in full only past 300 MB of Lua heap, a PC figure.
-- With mods there can be more garbage a frame than the console gets through
-- in 0.3 ms: in a booster pack with Lost Edition (before the should_hide_front
-- speedup) the heap went from 15 to 115 MB in half a minute, the memory was
-- never given back, and an earlier guard then collected in full every 2 s
-- (150 ms each) for the rest of the session. With mods, this nuGC keeps
-- the collector's pace: each frame's budget grows with how far the heap is
-- past what was live at the end of the last cycle (up to 8 times, 2.4 ms),
-- and when a cycle ends the heap regions it emptied are given back
-- (lua_alloc.cpp). Below B360_MEMORY_RESERVE MB free (32) with the heap at
-- twice that, it collects in full, 10 s apart at most. On PC, B360_MEMORY_RESERVE set acts as if
-- memory were always short, for testing.
local function install_gc_pace(cfg)
	if type(nuGC) ~= "function" then return end
	local graphics, timer = love.graphics, love.timer
	local free_mb = graphics._b360_freeMemory
	local trim = graphics._b360_trimLuaHeap
	local reserve = type(cfg.B360_MEMORY_RESERVE) == "number" and cfg.B360_MEMORY_RESERVE or 32
	if not (free_mb and free_mb()) then
		if type(cfg.B360_MEMORY_RESERVE) == "number" then
			free_mb = function() return reserve / 2 end
		else
			free_mb = function() return nil end
		end
	end
	local live = collectgarbage("count")
	local frames, mb, last_full, logged, trimmed = 0, nil, -1e9, -1e9, 0
	local function cycle_done()
		live = collectgarbage("count")
		if trim then trimmed = trimmed + trim() end
	end
	nuGC = function(time_budget, memory_ceiling, disable_otherwise)
		time_budget = time_budget or 3e-4
		memory_ceiling = memory_ceiling or 300
		frames = frames + 1
		if frames % 15 == 1 then mb = free_mb() end
		local kb = collectgarbage("count")
		local target = live * 1.5 + 2048
		if kb > target then time_budget = time_budget * math.min(8, 2 * kb / target) end
		local now = timer.getTime()
		if mb and mb < reserve and kb > live * 2 + 4096 and now - last_full > 10 then
			if now - logged > 60 then
				logged = now
				print(string.format("[mem] %.0f MB free (reserve %d): collecting Lua's garbage in full (heap %.1f MB)",
					mb, reserve, kb / 1024))
			end
			last_full = now
			collectgarbage("collect")
			cycle_done()
		else
			local steps = 0
			while timer.getTime() - now < time_budget and steps < 1000 do
				if collectgarbage("step", 1) then cycle_done() end
				steps = steps + 1
			end
			if collectgarbage("count") / 1024 > memory_ceiling then
				collectgarbage("collect")
				cycle_done()
			end
		end
		if trimmed >= 8 * 1048576 then
			print(string.format("[mem] gave back %.0f MB of Lua heap regions", trimmed / 1048576))
			trimmed = 0
		end
		if disable_otherwise then collectgarbage("stop") end
	end
end

-- Called by boot.lua after main.lua (and every module it requires) loaded.
function love._b360_postmain()
	if modded() then
		-- Mods replace base classes' methods after this point; copies in the
		-- subclasses would hide those changes.
		print("[b360] mods loaded: class methods left unflattened")
		install_gc_pace(config())
		-- Steamodded opens and closes the credits overlay while the splash
		-- screen is prepared, which leaves the cursor's place before it (the
		-- corner, as the pad isn't in use yet) on the base layer. The first
		-- button press then put the cursor there instead of on PLAY, and A did
		-- nothing until the D-pad picked a button. The main menu snaps to PLAY
		-- itself, so a context left behind on the base layer goes.
		if type(set_main_menu_UI) == "function" then
			local orig_menu = set_main_menu_UI
			set_main_menu_UI = function(...)
				local c = G and G.CONTROLLER
				if c and c.cursor_context and c.cursor_context.layer == 1 then
					c.cursor_context.stack = {}
				end
				return orig_menu(...)
			end
		end
		-- Mods add screens that don't put the cursor on a button (Lost
		-- Edition's intro). On PC the mouse is somewhere on the screen; here
		-- the cursor sits in the top-left corner, so the D-pad measured
		-- directions from there and Down didn't reach a button below the
		-- middle. With nothing focused, directions count from the centre.
		if Controller and type(Controller.update_focus) == "function" then
			local orig_focus = Controller.update_focus
			Controller.update_focus = function(self, dir, ...)
				if dir and self.HID.controller and not self.focused.target
						and not (self.hovering.target and self.hovering.target.states.focus.can)
						and G.CURSOR and G.ROOM then
					G.CURSOR.T.x = G.ROOM.T.x + G.ROOM.T.w / 2
					G.CURSOR.T.y = G.ROOM.T.y + G.ROOM.T.h / 2
				end
				return orig_focus(self, dir, ...)
			end
		end
	else
		local copied, n = flatten_classes()
		print(string.format("[b360] flattened %d methods into %d classes", copied or 0, n or 0))
	end
	local cfg = config()
	if type(cfg.B360_SAFE_AREA) == "number" and love.graphics._b360_setSafeArea then
		love.graphics._b360_setSafeArea(cfg.B360_SAFE_AREA)
	end
	reuse_canvases_on_resize()
	apply_frame_rate(cfg)
	install_perf_tools(cfg)
	install_shader_hooks(cfg)
	apply_stick_config(cfg)
end

-- Wrap require so hooks run once their module has loaded.
local orig_require = require
function require(name)
	local first = package.loaded[name] == nil
	local result = orig_require(name)
	if first and hooks[name] then
		local h = hooks[name]
		hooks[name] = nil
		h()
	end
	return result
end
