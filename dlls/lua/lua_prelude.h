// Lua-side prelude shared by the server and client realms.
//
// It is a header instead of a .cpp so both runtimes execute the exact same
// hook/print/include wrapper and cannot drift apart.

#pragma once

static const char *s_pSBoxLuaPrelude = R"LUA(
-- GMod-style value constructors: Vector(x,y,z) instead of Vector.new(...).
-- sol2 stores the constructor as the "new" member, so extend the existing
-- userdata metatable instead of replacing it.
do
	local vector_new = Vector.new
	local qangle_new = QAngle.new
	local vector_mt = getmetatable(Vector)
	local qangle_mt = getmetatable(QAngle)
	if vector_mt then
		vector_mt.__call = function(_, ...) return vector_new(...) end
	end
	if qangle_mt then
		qangle_mt.__call = function(_, ...) return qangle_new(...) end
	end
end

-- C++ retains a reference to debug.traceback for protected calls. The Lua
-- side needs it too so that one broken hook callback does not abort the rest.
local traceback = __sbox_traceback
__sbox_traceback = nil

if type(traceback) ~= "function" then
	traceback = function(err) return tostring(err) end
end

local registered = {}

hook = hook or {}
hook._registered = registered

local function check(event, id, fn)
	if type(event) ~= "string" or event == "" then
		error("hook: event name must be a non-empty string", 3)
	end
	if type(id) ~= "string" or id == "" then
		error("hook: id must be a non-empty string", 3)
	end
	if fn ~= nil and type(fn) ~= "function" then
		error("hook: callback must be a function", 3)
	end
end

function hook.Add(event, id, fn)
	check(event, id, fn)
	local list = registered[event]
	if not list then
		list = {}
		registered[event] = list
	end
	for i = 1, #list do
		if list[i].id == id then
			list[i].fn = fn
			return
		end
	end
	list[#list + 1] = { id = id, fn = fn }
end

function hook.Remove(event, id)
	local list = registered[event]
	if not list then
		return
	end
	for i = #list, 1, -1 do
		if list[i].id == id then
			table.remove(list, i)
		end
	end
	if #list == 0 then
		registered[event] = nil
	end
end

function hook.Run(event, ...)
	local list = registered[event]
	if not list then
		return
	end
	for i = 1, #list do
		local entry = list[i]
		local ok, err = xpcall(entry.fn, traceback, ...)
		if not ok then
			-- A broken Think hook runs every frame; report it at most once
			-- per second instead of flooding the console.
			local now = sbox.curtime()
			if not entry.last_error or now - entry.last_error >= 1.0 then
				entry.last_error = now
				sbox.log("[lua] hook " .. event .. "/" .. entry.id .. ": " .. tostring(err))
			end
		end
	end
end

function hook.GetTable(event)
	if event == nil then
		return registered
	end
	return registered[event] or {}
end

local function sbox_print(...)
	local parts = {}
	for i = 1, select("#", ...) do
		parts[i] = tostring(select(i, ...))
	end
	sbox.log(table.concat(parts, "\t"))
end

print = sbox_print
Msg = sbox_print

-- include() is implemented in C++ and returns a boolean. Raise a normal Lua
-- error on failure so callers can use pcall() to handle it.
local raw_include = include
if type(raw_include) == "function" then
	include = function(path)
		if not raw_include(path) then
			error("include failed: " .. tostring(path), 2)
		end
	end
end

-- Shared value helpers. Color has both named and positional fields so scripts
-- can use either style.
TEXT_ALIGN_LEFT = 0
TEXT_ALIGN_CENTER = 1
TEXT_ALIGN_RIGHT = 2

function Color(r, g, b, a)
	r = r or 255
	g = g or 255
	b = b or 255
	a = a or 255
	return { r = r, g = g, b = b, a = a, [1] = r, [2] = g, [3] = b, [4] = a }
end

if CLIENT and surface then
	local function rgba(color)
		if not color then
			return 255, 255, 255, 255
		end
		return color.r or color[1] or 255,
			color.g or color[2] or 255,
			color.b or color[3] or 255,
			color.a or color[4] or 255
	end

	draw = draw or {}

	function draw.NoTexture()
		surface.SetMaterial(nil)
	end

	function draw.SimpleText(text, font, x, y, color, align)
		surface.SetFont(font)
		local r, g, b, a = rgba(color)
		surface.SetTextColor(r, g, b, a)

		local w, h = surface.GetTextSize(tostring(text or ""))
		if align == TEXT_ALIGN_CENTER then
			x = x - w * 0.5
		elseif align == TEXT_ALIGN_RIGHT then
			x = x - w
		end

		surface.SetTextPos(x, y)
		surface.DrawText(tostring(text or ""))
		return w, h
	end

	function draw.SimpleTextOutlined(text, font, x, y, color, align, outline)
		local r, g, b, a = rgba(outline or Color(0, 0, 0, 255))
		surface.SetTextColor(r, g, b, a)

		local w, h = surface.GetTextSize(tostring(text or ""))
		local dx = x
		if align == TEXT_ALIGN_CENTER then
			dx = x - w * 0.5
		elseif align == TEXT_ALIGN_RIGHT then
			dx = x - w
		end

		surface.SetTextPos(dx + 1, y + 1)
		surface.DrawText(tostring(text or ""))
		surface.SetTextPos(dx - 1, y - 1)
		surface.DrawText(tostring(text or ""))

		return draw.SimpleText(text, font, x, y, color, align)
	end

	function draw.RoundedBox(x, y, w, h, radius, color)
		local r, g, b, a = rgba(color)
		surface.SetDrawColor(r, g, b, a)

		radius = math.max(0, math.min(radius or 0, w * 0.5, h * 0.5))
		if radius <= 0 then
			surface.DrawRect(x, y, w, h)
			return
		end

		surface.DrawRect(x + radius, y, w - radius * 2, h)
		surface.DrawRect(x, y + radius, w, h - radius * 2)
		surface.DrawPoly({
			{ x, y + radius }, { x + radius, y },
			{ x + w - radius, y }, { x + w, y + radius },
			{ x + w, y + h - radius }, { x + w - radius, y + h },
			{ x + radius, y + h }, { x, y + h - radius },
		})
	end
end
)LUA";
