#!/usr/bin/env python3
"""Headless test for the Sandbox server and client Lua integration.

Part 1 starts a dedicated server to verify server-only autorun, realm globals,
sandbox restrictions, entity/timer/hook APIs, watchdog, lua_reload, lua_run,
lua_mem, and AddCSLuaFile/include path-traversal rejection.

Part 2 starts the offscreen Xash3D client (listen server) with shared, server,
and client scripts (including a >2 KB multi-chunk include script), verifies
realm separation, AddCSLuaFile with and without arguments, chunked LuaSync
delivery, Think/HUDPaint/timer execution, lua_run_cl, lua_mem_cl, lua_reload_cl,
and the client instruction-limit watchdog.

Run after tools/build.sh (hl_amd64.so and client_amd64.so must contain LuaJIT/sol2).
"""

from __future__ import annotations

import argparse
import os
import re
import subprocess
import sys
import tempfile
import time
from pathlib import Path

ANSI_RE = re.compile(r"\x1b\[[0-9;]*m")

CRASH_PATTERNS = (
    "Host_Error",
    "Sys_Error",
    "Segmentation fault",
    "core dumped",
    "FATAL ERROR",
)

SERVER_SCRIPT = r"""
print("SBOX_LUA_TEST_BEGIN")
print("SBOX_LUA_TEST_LIBS ffi=" .. type(ffi) .. " io=" .. type(io) ..
	" debug=" .. type(debug) .. " osexec=" .. tostring(os.execute) ..
	" ostime=" .. tostring(os.time ~= nil) .. " osclock=" .. tostring(os.clock ~= nil) ..
	" loadlib=" .. tostring(package.loadlib) .. " cpath='" .. tostring(package.cpath) .. "'")

local ffi_ok = pcall(require, "ffi")
print("SBOX_LUA_TEST_FFI ok=" .. tostring(ffi_ok))
print("SBOX_LUA_TEST_BIT band=" .. tostring(bit.band(6, 3)))
print("SBOX_LUA_TEST_QANGLE len=" .. tostring(QAngle(3, 4, 0):Length()) ..
	" norm=" .. tostring(QAngle(3, 4, 0):Normalize():Length()))

print("SBOX_LUA_TEST_GLOBALS server=" .. tostring(SERVER) ..
	" client=" .. tostring(CLIENT) ..
	" curt=" .. tostring(type(CurTime())) ..
	" positive=" .. tostring(CurTime() >= 0))

print("SBOX_LUA_TEST_TRAVERSAL_1=" .. tostring(pcall(include, "../cfg/skill.cfg")))
print("SBOX_LUA_TEST_TRAVERSAL_2=" .. tostring(pcall(include, "/etc/passwd")))
print("SBOX_LUA_TEST_TRAVERSAL_3=" .. tostring(AddCSLuaFile("../server_only.lua")))

local e = ents.Create("info_target", Vector(1, 2, 3))
print("SBOX_LUA_TEST_ENT valid=" .. tostring(e and e:IsValid()) ..
	" class=" .. tostring(e and e:GetClassname()) ..
	" pos=" .. tostring(e and e:GetPos()))

local all_found = false
local all_entities = ents.GetAll()
for _, ent in ipairs(all_entities) do
	if e and ent:GetIndex() == e:GetIndex() then
		all_found = true
	end
end

local by_class = ents.FindByClass("info_target")
local class_found = false
for _, ent in ipairs(by_class) do
	if e and ent:GetIndex() == e:GetIndex() then
		class_found = true
	end
end

print("SBOX_LUA_TEST_QUERY all=" .. tostring(all_found) ..
	" class=" .. tostring(class_found) ..
	" all_count=" .. tostring(#all_entities) ..
	" class_count=" .. tostring(#by_class))

local p = ents.SpawnProp("models/props/fridge.mdl", Vector(-190, 0, 50), QAngle(0, 90, 0))
print("SBOX_LUA_TEST_PROP valid=" .. tostring(p and p:IsValid()) ..
	" pos=" .. tostring(p and p:GetPos()))
if p then
	p:SetPos(Vector(-180, 0, 60))
	p:SetAngles(QAngle(0, 45, 0))
	p:SetVelocity(Vector(1, 0, 0))
	p:ApplyForceCenter(Vector(10, 0, 0))
	print("SBOX_LUA_TEST_MOVE pos=" .. tostring(p:GetPos()) ..
		" ang=" .. tostring(p:GetAngles()))
end

local bad = ents.SpawnProp("models/props/does_not_exist.mdl", Vector(0, 0, 0))
print("SBOX_LUA_TEST_BAD nil=" .. tostring(bad == nil))

hook.Add("EntityRemoved", "sbox_lua_test", function(ent)
	print("SBOX_LUA_TEST_REMOVED class=" .. tostring(ent:GetClassname()) ..
		" valid=" .. tostring(ent:IsValid()))
end)
if e then
	e:Remove()
end

timer.Simple(0.1, function()
	print("SBOX_LUA_TEST_TIMER_SIMPLE curt=" .. tostring(CurTime() > 0))
end)

local timer_repeat = 0
timer.Create("sbox_lua_test_repeat", 0.05, 3, function()
	timer_repeat = timer_repeat + 1
	if timer_repeat == 3 then
		print("SBOX_LUA_TEST_TIMER_REPEAT n=3")
	end
end)

timer.Create("sbox_lua_test_remove", 0.05, 0, function() end)
timer.Simple(0.3, function()
	local before = timer.Exists("sbox_lua_test_remove")
	timer.Remove("sbox_lua_test_remove")
	print("SBOX_LUA_TEST_TIMER_REMOVE before=" .. tostring(before) ..
		" after=" .. tostring(timer.Exists("sbox_lua_test_remove")))
end)
timer.Simple(0.1, function() error("SBOX_LUA_TEST_TIMER_ERROR") end)
timer.Simple(0.15, function() print("SBOX_LUA_TEST_TIMER_OK") end)

local frames = 0
hook.Add("Think", "sbox_lua_test", function()
	frames = frames + 1
	if frames == 10 then
		print("SBOX_LUA_TEST_THINK frames=" .. tostring(frames))
	end
end)

local hook_errors = 0
hook.Add("Think", "sbox_lua_test_error", function()
	hook_errors = hook_errors + 1
	if hook_errors == 2 then
		hook.Remove("Think", "sbox_lua_test_error")
		local function inner()
			error("SBOX_LUA_TEST_HOOK_ERROR")
		end
		inner()
	end
end)

hook.Add("PlayerInitialSpawn", "sbox_lua_test", function(ply)
	print("SBOX_LUA_TEST_PLAYER index=" .. tostring(ply:GetIndex()))
end)

print("SBOX_LUA_TEST_OK")
"""

SHARED_SCRIPT = r"""
AddCSLuaFile()
print("SBOX_REALM_SHARED server=" .. tostring(SERVER) .. " client=" .. tostring(CLIENT))
if SERVER then
	AddCSLuaFile("sbox_test_pkg/cl_big_include.lua")
	util.AddNetworkString("sbox_net_ping")
	util.AddNetworkString("sbox_net_pong")
	util.AddNetworkString("sbox_net_big")
	util.AddNetworkString("sbox_net_trunc")
	util.AddNetworkString("sbox_net_flood")
	util.AddNetworkString("sbox_net_len")

	local unreg_ok = pcall(function() net.Start("sbox_net_not_registered") end)
	print("SBOX_NET_UNREG ok=" .. tostring(unreg_ok))

	local net_ent = ents.Create("info_target", Vector(11, 22, 33))
	if net_ent then
		net_ent:SetModel("models/props/fridge.mdl")
	end

	net.Receive("sbox_net_ping", function(len, ply)
		local b = net.ReadBit()
		local bl = net.ReadBool()
		local i5 = net.ReadInt(5)
		local u13 = net.ReadUInt(13)
		local f = net.ReadFloat()
		local d = net.ReadDouble()
		local s = net.ReadString()
		local raw = net.ReadData(4)
		local v = net.ReadVector()
		local a = net.ReadAngle()
		local ent = net.ReadEntity()
		local tbl = net.ReadTable()

		local s_ok = (s == "hi\0zero")
		local d_ok = (raw == "\1\0\2\255")
		local ent_ok = (ent ~= nil and ent:IsValid() and net_ent ~= nil and ent:GetIndex() == net_ent:GetIndex())
		local tbl_ok = (tbl and tbl.a == 1 and tbl.nested and tbl.nested.z == "ok" and tbl.nested.vec and tbl.nested.vec.x == 7)
		print("SBOX_NET_SRV_RX len=" .. tostring(len) ..
			" ply=" .. tostring(ply and ply:IsValid()) ..
			" b=" .. tostring(b) ..
			" bl=" .. tostring(bl) ..
			" i5=" .. tostring(i5) ..
			" u13=" .. tostring(u13) ..
			" f=" .. string.format("%.2f", f) ..
			" d=" .. string.format("%.5f", d) ..
			" s=" .. tostring(s_ok) ..
			" raw=" .. tostring(d_ok) ..
			" v=" .. tostring(v) ..
			" a=" .. tostring(a) ..
			" ent=" .. tostring(ent_ok) ..
			" tbl=" .. tostring(tbl_ok))

		net.Start("sbox_net_pong")
		net.WriteString("srv\0pong")
		net.WriteUInt(u13 + 1, 13)
		net.WriteEntity(net_ent)
		net.WriteTable({ reply = true, sub = { k = 42 } })
		net.Send(ply)

		-- Send > 8 KB packet to exercise engine fragmentation & reassembly
		local big_str = string.rep("A", 9000)
		net.Start("sbox_net_big")
		net.WriteString(big_str)
		net.Broadcast()

		-- Truncated packet safety check (receiver reads past payload end)
		net.Start("sbox_net_trunc")
		net.WriteUInt(5, 8)
		net.Send(ply)

		-- net.Receive must report the payload length in bytes.
		net.Start("sbox_net_len")
		net.WriteData("abcd", 4)
		net.Send(ply)
	end)

	net.Receive("sbox_net_len", function(len, ply)
		print("SBOX_NET_LEN_SRV len=" .. tostring(len))
	end)

	local flood_rx = 0
	net.Receive("sbox_net_flood", function(len, ply)
		flood_rx = flood_rx + 1
	end)

	hook.Add("PlayerSpawn", "sbox_net_init", function(ply)
		timer.Simple(0.8, function()
			local target = nil
			for _, e in ipairs(ents.FindByClass("player")) do
				if e and e:IsValid() then target = e break end
			end
			if not target then return end
			net.Start("sbox_net_pong")
			net.WriteString("init\0ent")
			net.WriteUInt(77, 13)
			net.WriteEntity(net_ent)
			net.WriteTable({ init = true, sub = { k = 9 } })
			net.Send(target)
		end)
	end)
end
"""

SERVER_ONLY_SCRIPT = r"""
print("SBOX_REALM_SERVER_ONLY server=" .. tostring(SERVER) .. " client=" .. tostring(CLIENT))
"""

CLIENT_ONLY_SCRIPT = r"""
print("SBOX_REALM_CLIENT_ONLY server=" .. tostring(SERVER) .. " client=" .. tostring(CLIENT))
print("SBOX_CL_LIBS ffi=" .. type(ffi) .. " io=" .. type(io) ..
	" debug=" .. type(debug) .. " osexec=" .. tostring(os.execute) ..
	" ostime=" .. tostring(os.time ~= nil) .. " osclock=" .. tostring(os.clock ~= nil) ..
	" loadlib=" .. tostring(package.loadlib) .. " cpath='" .. tostring(package.cpath) .. "'")
print("SBOX_CL_FFI ok=" .. tostring(pcall(require, "ffi")))
print("SBOX_CL_BIT band=" .. tostring(bit.band(6, 3)))
print("SBOX_CL_CURTIME type=" .. type(CurTime()) .. " nonneg=" .. tostring(CurTime() >= 0))
print("SBOX_CL_TRAVERSAL=" .. tostring(pcall(include, "../../secret.lua")))

print("SBOX_SURFACE_API " .. tostring(surface ~= nil) .. " " .. tostring(draw ~= nil) ..
	" " .. tostring(gui ~= nil) .. " " .. tostring(input ~= nil) ..
	" scr=" .. tostring(surface and surface.ScrW > 0) .. "x=" .. tostring(surface and surface.ScrH > 0))

local col = Color(10, 20, 30, 40)
print("SBOX_SURFACE_COLOR " .. tostring(col.r == 10 and col.g == 20 and col.b == 30 and col.a == 40))

local surf_mat = Material("sprites/laserbeam.spr")
print("SBOX_SURFACE_MAT valid=" .. tostring(surf_mat and surf_mat:IsValid()) ..
	" w=" .. tostring(surf_mat and surf_mat:Width()) ..
	" h=" .. tostring(surf_mat and surf_mat:Height()))

local png_mat = Material("gfx/lambda.png")
print("SBOX_SURFACE_PNG valid=" .. tostring(png_mat and png_mat:IsValid()) ..
	" w=" .. tostring(png_mat and png_mat:Width()) ..
	" h=" .. tostring(png_mat and png_mat:Height()))

-- Draw calls outside HUDPaint must be safe no-ops.
surface.SetDrawColor(255, 0, 0, 255)
surface.DrawRect(0, 0, 10, 10)
surface.DrawOutlinedRect(0, 0, 10, 10, 2)
surface.DrawLine(0, 0, 10, 10)
surface.DrawPoly({ { 0, 0 }, { 10, 0 }, { 5, 10 } })
surface.SetMaterial(surf_mat)
surface.DrawTexturedRect(0, 0, 10, 10)
surface.DrawTexturedRectUV(0, 0, 10, 10, 0, 0, 1, 1)
local surface_font = surface.CreateFont("sbox_test", { size = 16, shadow = true })
surface.SetFont(surface_font)
surface.SetTextColor(255, 255, 255, 255)
surface.SetTextPos(0, 0)
surface.DrawText("outside")
local text_w, text_h = surface.GetTextSize("outside")
print("SBOX_SURFACE_OUTSIDE tw=" .. tostring(text_w > 0) .. " th=" .. tostring(text_h > 0))
draw.NoTexture()
local draw_outside_ok = pcall(draw.RoundedBox, 0, 0, 20, 20, 4, Color(1, 2, 3, 4))
print("SBOX_DRAW_OUTSIDE ok=" .. tostring(draw_outside_ok))

print("SBOX_GUI_INIT visible=" .. tostring(gui.IsScreenClickerVisible()))
gui.EnableScreenClicker(true)
local mx, my = gui.MousePos()
print("SBOX_GUI_ON visible=" .. tostring(gui.IsScreenClickerVisible()) ..
	" pos=" .. tostring(mx >= 0 and my >= 0) ..
	" mx=" .. tostring(gui.MouseX() >= 0) .. " my=" .. tostring(gui.MouseY() >= 0))
gui.EnableScreenClicker(false)
print("SBOX_GUI_OFF visible=" .. tostring(gui.IsScreenClickerVisible()))
print("SBOX_INPUT mouse=" .. tostring(input.IsMouseDown(1)) .. " key=" .. tostring(input.IsKeyDown(65)))

local surface_painted = false
hook.Add("HUDPaint", "sbox_surface_test", function()
	if surface_painted then
		return
	end
	surface_painted = true

	surface.SetDrawColor(10, 20, 30, 220)
	surface.DrawRect(10, 10, 40, 20)
	surface.DrawOutlinedRect(10, 10, 40, 20, 2)
	surface.DrawLine(10, 10, 50, 30)
	surface.DrawPoly({ { 10, 40 }, { 30, 40 }, { 20, 60 } })

	surface.SetMaterial(Material("sprites/laserbeam.spr"))
	surface.DrawTexturedRect(60, 10, 16, 16)
	surface.DrawTexturedRectUV(60, 30, 16, 16, 0, 0, 1, 1)
	surface.SetMaterial(Material("gfx/lambda.png"))
	surface.DrawTexturedRect(60, 50, 32, 32)
	surface.DrawTexturedRectUV(100, 50, 32, 32, 0, 0, 1, 1)

	surface.SetFont(surface.CreateFont("sbox_test", { size = 16, shadow = true }))
	surface.SetTextColor(255, 255, 255, 255)
	surface.SetTextPos(80, 10)
	surface.DrawText("SBOX_SURFACE_TEXT")
	draw.SimpleText("SBOX_DRAW_TEXT", surface.CreateFont("sbox_test", { size = 16 }),
		80, 30, Color(255, 255, 0, 255), TEXT_ALIGN_LEFT)
	draw.SimpleTextOutlined("SBOX_DRAW_OUTLINE", surface.CreateFont("sbox_test", { size = 16 }),
		80, 50, Color(255, 255, 255, 255), TEXT_ALIGN_LEFT, Color(0, 0, 0, 255))
	draw.RoundedBox(10, 80, 70, 100, 6, Color(20, 30, 40, 200))
	draw.NoTexture()

	render.SetScissorRect(0, 0, 200, 200, true)
	render.SetScissorRect(0, 0, 200, 200, false)

	print("SBOX_SURFACE_PAINT ok=true")
end)

hook.Add("OnSpawnMenuOpen", "sbox_surface_test", function() print("SBOX_HOOK_SPAWN_OPEN") end)
hook.Add("OnSpawnMenuClose", "sbox_surface_test", function() print("SBOX_HOOK_SPAWN_CLOSE") end)
hook.Add("OnContextMenuOpen", "sbox_surface_test", function() print("SBOX_HOOK_CONTEXT_OPEN") end)
hook.Add("OnContextMenuClose", "sbox_surface_test", function() print("SBOX_HOOK_CONTEXT_CLOSE") end)

include("sbox_test_pkg/cl_big_include.lua")
print("SBOX_CL_BIG_SUM=" .. tostring(SBOX_BIG_INCLUDE_SUM))

local cl_frames = 0
hook.Add("Think", "sbox_cl_test", function()
	cl_frames = cl_frames + 1
	if cl_frames == 5 then
		print("SBOX_CL_THINK frames=" .. tostring(cl_frames))
	end
end)

local painted = false
hook.Add("HUDPaint", "sbox_cl_test", function()
	if not painted then
		painted = true
		print("SBOX_CL_HUDPAINT")
	end
end)

timer.Simple(0.15, function()
	print("SBOX_CL_TIMER curt=" .. tostring(CurTime() > 0))
end)

local cl_unreg_ok = pcall(function() net.Start("sbox_net_not_registered") end)
print("SBOX_CL_NET_UNREG ok=" .. tostring(cl_unreg_ok))

local ping_sent = false
net.Receive("sbox_net_pong", function(len)
	local s = net.ReadString()
	local u = net.ReadUInt(13)
	local ent = net.ReadEntity()
	local tbl = net.ReadTable()

	if s == "init\0ent" and not ping_sent then
		ping_sent = true
		print("SBOX_CL_NET_INIT ent=" .. tostring(ent ~= nil and ent:IsValid()) .. " u=" .. tostring(u))

		net.Start("sbox_net_ping")
		net.WriteBit(true)
		net.WriteBool(false)
		net.WriteInt(-7, 5)
		net.WriteUInt(5001, 13)
		net.WriteFloat(1.5)
		net.WriteDouble(3.14159)
		net.WriteString("hi\0zero")
		net.WriteData("\1\0\2\255", 4)
		net.WriteVector(Vector(1, 2, 3))
		net.WriteAngle(QAngle(10, 20, 30))
		net.WriteEntity(ent)
		net.WriteTable({ a = 1, nested = { z = "ok", vec = Vector(7, 8, 9) } })
		net.SendToServer()
	elseif s == "srv\0pong" then
		local ok = (ent ~= nil and ent:IsValid() and (u == 5002 or u == 101) and tbl and tbl.reply == true and tbl.sub and tbl.sub.k == 42)
		print("SBOX_CL_NET_PONG ok=" .. tostring(ok) .. " len=" .. tostring(len))
	end
end)

net.Receive("sbox_net_big", function(len)
	local big = net.ReadString()
	print("SBOX_CL_NET_BIG len=" .. tostring(#big) .. " match=" .. tostring(big == string.rep("A", 9000)))
end)

net.Receive("sbox_net_trunc", function(len)
	local a = net.ReadUInt(8)
	local b = net.ReadUInt(32)
	local c = net.ReadString()
	local huge = net.ReadData(1000000000)
	local bad = net.ReadInt(33)
	print("SBOX_CL_NET_TRUNC a=" .. tostring(a) .. " b=" .. tostring(b) .. " c_empty=" .. tostring(c == ""))
	print("SBOX_CL_NET_HUGE empty=" .. tostring(huge == "") .. " badbits=" .. tostring(bad == 0))
end)

net.Receive("sbox_net_len", function(len)
	print("SBOX_CL_NET_LEN len=" .. tostring(len))
end)
"""

BIG_INCLUDE_SCRIPT = (
    "-- Multi-chunk (> 2 KB) script synced via AddCSLuaFile(path)\n"
    + ("-- chunk padding line 0123456789abcdef0123456789abcdef\n" * 60)
    + "SBOX_BIG_INCLUDE_SUM = 12345\n"
    + 'print("SBOX_CL_BIG_LOADED")\n'
)

CLIENT_EXEC_CFG = """wait 2500
+menu
wait 200
+menu
wait 200
+menu_context
wait 200
-menu_context
wait 200
lua_mem_cl
lua_run_cl "print('SBOX_CL_RUN', Vector(3,4,0):Length(), QAngle(0,0,0):Forward())"
lua_run_cl "local function f() error('SBOX_CL_RUN_ERROR') end f()"
lua_run_cl "while true do end"
lua_run_cl "print('SBOX_CL_AFTER_HANG', 6*7)"
lua_run_cl "net.Start('sbox_net_len') net.WriteData('abc',3) net.SendToServer()"
lua_run_cl "net.Start('sbox_net_ping') net.WriteString(string.rep('x',70000)) net.SendToServer()"
lua_run_cl "net.Start('sbox_net_ping',true) net.WriteData(string.rep('y',1200),1200) net.SendToServer()"
lua_run_cl "net.Start('sbox_net_ping') net.WriteInt(1,33) net.WriteTable((function() local t={} for i=1,4097 do t[i]=i end return t end)()) net.SendToServer()"
lua_run_cl "for i=1,350 do net.Start('sbox_net_flood') net.WriteString('spam') net.SendToServer() end"
wait 500
lua_reload_cl
wait 500
lua_run_cl "net.Start('sbox_net_ping') net.WriteBit(false) net.WriteBool(true) net.WriteInt(-3,5) net.WriteUInt(100,13) net.WriteFloat(2.5) net.WriteDouble(2.71828) net.WriteString('hi\\0zero') net.WriteData('\\1\\0\\2\\255',4) net.WriteVector(Vector(4,5,6)) net.WriteAngle(QAngle(1,2,3)) net.WriteEntity(nil) net.WriteTable({a=1,nested={z='ok',vec=Vector(7,8,9)}}) net.SendToServer()"
wait 500
lua_mem_cl
quit
"""


def info(msg: str) -> None:
    print(f"  {msg}")


def fail(msg: str) -> None:
    print(f"FAIL: {msg}", file=sys.stderr)


def cleanup_empty_dirs(paths: list[Path]) -> None:
    for path in paths:
        try:
            path.rmdir()
        except OSError:
            pass


def run_server_test(engine: Path, game_build: Path, game_dir: Path, args: argparse.Namespace) -> tuple[bool, list[str]]:
    autorun_server = game_dir / "lua" / "autorun" / "server"
    script = autorun_server / "zz_sbox_lua_test.lua"
    if script.exists():
        return False, [f"temporary test file already exists: {script}"]

    autorun_server.mkdir(parents=True, exist_ok=True)
    script.write_text(SERVER_SCRIPT, encoding="utf-8")

    log_fd, log_name = tempfile.mkstemp(prefix="sbox-lua-srv-", suffix=".log", dir="/tmp")
    os.close(log_fd)
    log_path = Path(log_name)

    env = dict(os.environ)
    env["LD_LIBRARY_PATH"] = str(game_build) + ":" + env.get("LD_LIBRARY_PATH", "")

    cmd = [
        str(engine),
        "-dedicated",
        "-game",
        "sandbox",
        "-port",
        str(args.port),
        "+map",
        args.map,
    ]

    print("==> Lua server test")
    info(f"engine: {engine}")
    info(f"game:   {game_dir}")
    info("mode:   autorun -> hooks -> timers -> watchdog -> lua_reload -> lua_run")

    timed_out = False
    proc = None
    try:
        with log_path.open("w", encoding="utf-8", errors="replace") as log:
            proc = subprocess.Popen(
                cmd,
                cwd=str(game_build),
                stdin=subprocess.PIPE,
                stdout=log,
                stderr=subprocess.STDOUT,
                env=env,
                text=True,
            )

            def send(line: str, delay: float) -> None:
                assert proc.stdin is not None
                proc.stdin.write(line + "\n")
                proc.stdin.flush()
                time.sleep(delay)

            try:
                time.sleep(4.5)
                send("lua_reload", 2.5)
                send("lua_mem", 0.4)
                send('lua_run "print(\'SBOX_LUA_TEST_RUN\', Vector(1,2,3):Length())"', 0.5)
                send('lua_run "local function f() error(\'SBOX_LUA_TEST_RUN_ERROR\') end f()"', 0.5)
                send(
                    'lua_run "local hit=false; hook.Add(\'Think\',\'sbox_lua_test_loop\', '
                    'function() if not hit then hit=true; while true do end end end)"',
                    1.5,
                )
                send('lua_run "hook.Remove(\'Think\',\'sbox_lua_test_loop\')"', 0.4)
                send('lua_run "while true do end"', 1.0)
                send(
                    'lua_run "timer.Simple(0.1, function() '
                    'print(\'SBOX_LUA_TEST_TIMER_AFTER_HANG\') end)"',
                    0.8,
                )
                send('lua_run "print(\'SBOX_LUA_TEST_AFTER_HANG\', 7*7)"', 0.5)
                send("lua_mem", 0.4)
                send("quit", 0.5)
                proc.wait(timeout=args.timeout)
            except subprocess.TimeoutExpired:
                timed_out = True
                proc.kill()
                proc.wait()
    finally:
        script.unlink(missing_ok=True)
        cleanup_empty_dirs([autorun_server, autorun_server.parent, autorun_server.parent.parent])

    text = ANSI_RE.sub("", log_path.read_text(encoding="utf-8", errors="replace"))
    errors: list[str] = []

    crash_hits = [p for p in CRASH_PATTERNS if p in text]
    if crash_hits:
        errors.append("server crash patterns in log: " + ", ".join(crash_hits))
    if timed_out:
        errors.append(f"server did not finish within {args.timeout:.0f}s")
    if proc is None or proc.returncode != 0:
        errors.append(f"server exit code {proc.returncode if proc else 'unknown'}")

    if text.count("SBOX_LUA_TEST_OK") < 2:
        errors.append("autorun did not run again after lua_reload")
    if "SBOX_LUA_TEST_THINK" not in text:
        errors.append("Think hook did not fire")
    if "SBOX_LUA_TEST_RUN" not in text:
        errors.append("lua_run did not execute")
    if not re.search(r"SBOX_LUA_TEST_LIBS ffi=nil io=nil debug=nil osexec=nil ostime=true osclock=true loadlib=nil cpath=''", text):
        errors.append("sandbox library restrictions are not in effect")
    if "SBOX_LUA_TEST_FFI ok=false" not in text:
        errors.append("require('ffi') unexpectedly succeeded")
    if "SBOX_LUA_TEST_BIT band=2" not in text:
        errors.append("bit library is not available")
    if "SBOX_LUA_TEST_QANGLE len=5 norm=1" not in text:
        errors.append("QAngle Length/Normalize check failed")
    if "SBOX_LUA_TEST_GLOBALS server=true client=false curt=number positive=true" not in text:
        errors.append("SERVER/CLIENT/CurTime globals check failed")
    if "SBOX_LUA_TEST_TRAVERSAL_1=false" not in text or "SBOX_LUA_TEST_TRAVERSAL_2=false" not in text:
        errors.append("server include() did not reject path traversal")
    if "SBOX_LUA_TEST_TRAVERSAL_3=false" not in text:
        errors.append("server AddCSLuaFile() did not reject path traversal")
    if not re.search(r"SBOX_LUA_TEST_QUERY all=true class=true all_count=\d+ class_count=\d+", text):
        errors.append("ents.GetAll/FindByClass did not return the created entity")
    if "SBOX_LUA_TEST_ENT valid=true class=info_target pos=Vector(1.000, 2.000, 3.000)" not in text:
        errors.append("ents.Create/Vector API check failed")
    if "SBOX_LUA_TEST_REMOVED class=info_target valid=true" not in text:
        errors.append("EntityRemoved hook did not fire with a valid entity")
    if "SBOX_LUA_TEST_PROP valid=true" not in text:
        errors.append("ents.SpawnProp failed")
    if "SBOX_LUA_TEST_MOVE pos=Vector(-180.000, 0.000, 60.000) ang=QAngle(0.000, 45.000, 0.000)" not in text:
        errors.append("entity transform API check failed")
    if "SBOX_LUA_TEST_BAD nil=true" not in text:
        errors.append("invalid SpawnProp model did not return nil")
    if "SBOX_LUA_TEST_TIMER_SIMPLE curt=true" not in text:
        errors.append("timer.Simple did not fire")
    if "SBOX_LUA_TEST_TIMER_REPEAT n=3" not in text:
        errors.append("timer.Create did not fire three times")
    if "SBOX_LUA_TEST_TIMER_REMOVE before=true after=false" not in text:
        errors.append("timer.Remove/Exists check failed")
    if "SBOX_LUA_TEST_TIMER_OK" not in text:
        errors.append("a timer error stopped the following timer")
    if not re.search(
        r"SBOX_LUA_TEST_TIMER_ERROR\s*\nstack traceback:\s*\n\s*\[C\]: in function 'error'",
        text,
    ):
        errors.append("timer error did not include a full stack trace")
    if not re.search(
        r"SBOX_LUA_TEST_HOOK_ERROR\s*\nstack traceback:\s*\n\s*\[C\]: in function 'error'"
        r".*zz_sbox_lua_test\.lua:\d+: in function 'inner'",
        text,
        re.S,
    ):
        errors.append("hook error did not include a full stack trace")
    if not re.search(
        r"SBOX_LUA_TEST_RUN_ERROR\s*\nstack traceback:\s*\n\s*\[C\]: in function 'error'"
        r"\s*\n\s*lua_run:1: in function 'f'",
        text,
    ):
        errors.append("lua_run error did not include a full stack trace")
    if text.count("instruction limit exceeded") < 2:
        errors.append("watchdog did not interrupt both the hook and lua_run loops")
    if not re.search(r"SBOX_LUA_TEST_AFTER_HANG\s+49", text):
        errors.append("Lua state was not usable after an infinite loop")
    if "SBOX_LUA_TEST_TIMER_AFTER_HANG" not in text:
        errors.append("timers did not run after an infinite loop")
    if len(re.findall(r"lua_mem: current [0-9.]+ KB \([0-9.]+ MB\), peak [0-9.]+ MB, limit 256 MB", text)) < 2:
        errors.append("lua_mem did not report memory usage")

    m = re.search(r"SBOX_LUA_TEST_RUN\s+([0-9.]+)", text)
    if m:
        info(f"lua_run vector length: {m.group(1)}")

    if args.keep_log:
        info(f"server log: {log_path}")
    else:
        log_path.unlink(missing_ok=True)

    return not errors, errors


def run_client_test(engine: Path, game_build: Path, game_dir: Path, args: argparse.Namespace) -> tuple[bool, list[str]]:
    lua_root = game_dir / "lua"
    autorun_dir = lua_root / "autorun"
    autorun_server = autorun_dir / "server"
    autorun_client = autorun_dir / "client"
    pkg_dir = lua_root / "sbox_test_pkg"

    shared_file = autorun_dir / "zz_sbox_cltest_shared.lua"
    server_file = autorun_server / "zz_sbox_cltest_server.lua"
    client_file = autorun_client / "zz_sbox_cltest_client.lua"
    big_file = pkg_dir / "cl_big_include.lua"
    cfg_file = game_dir / "sbox_lua_cl_test.cfg"

    for p in (shared_file, server_file, client_file, big_file, cfg_file):
        if p.exists():
            return False, [f"temporary client test file already exists: {p}"]

    autorun_server.mkdir(parents=True, exist_ok=True)
    autorun_client.mkdir(parents=True, exist_ok=True)
    pkg_dir.mkdir(parents=True, exist_ok=True)

    shared_file.write_text(SHARED_SCRIPT, encoding="utf-8")
    server_file.write_text(SERVER_ONLY_SCRIPT, encoding="utf-8")
    client_file.write_text(CLIENT_ONLY_SCRIPT, encoding="utf-8")
    big_file.write_text(BIG_INCLUDE_SCRIPT, encoding="utf-8")
    cfg_file.write_text(CLIENT_EXEC_CFG, encoding="utf-8")

    log_fd, log_name = tempfile.mkstemp(prefix="sbox-lua-cl-", suffix=".log", dir="/tmp")
    os.close(log_fd)
    log_path = Path(log_name)

    env = dict(os.environ)
    env["LD_LIBRARY_PATH"] = str(game_build) + ":" + env.get("LD_LIBRARY_PATH", "")
    env["LIBGL_ALWAYS_SOFTWARE"] = "1"
    env["SDL_VIDEODRIVER"] = "offscreen"
    env["SDL_AUDIODRIVER"] = "dummy"

    cmd = [
        str(engine),
        "-game",
        "sandbox",
        "-console",
        "-window",
        "-width",
        "640",
        "-height",
        "480",
        "+fps_max",
        "30",
        "+map",
        args.map,
        "+exec",
        cfg_file.name,
    ]

    print("==> Lua client test (offscreen + LuaSync)")
    info(f"engine: {engine}")
    info("mode:   AddCSLuaFile -> chunked LuaSync -> realms -> include(>2KB) -> hooks -> watchdog -> lua_reload_cl")

    timed_out = False
    proc = None
    try:
        with log_path.open("w", encoding="utf-8", errors="replace") as log:
            proc = subprocess.Popen(
                cmd,
                cwd=str(game_build),
                stdout=log,
                stderr=subprocess.STDOUT,
                env=env,
                text=True,
            )
            try:
                proc.wait(timeout=args.timeout)
            except subprocess.TimeoutExpired:
                timed_out = True
                proc.kill()
                proc.wait()
    finally:
        for p in (shared_file, server_file, client_file, big_file, cfg_file):
            p.unlink(missing_ok=True)
        cleanup_empty_dirs([pkg_dir, autorun_server, autorun_client, autorun_dir, lua_root])

    text = ANSI_RE.sub("", log_path.read_text(encoding="utf-8", errors="replace"))
    errors: list[str] = []

    crash_hits = [p for p in CRASH_PATTERNS if p in text]
    if crash_hits:
        errors.append("client crash patterns in log: " + ", ".join(crash_hits))
    if timed_out:
        errors.append(f"client did not finish within {args.timeout:.0f}s")
    if proc is None or proc.returncode != 0:
        errors.append(f"client exit code {proc.returncode if proc else 'unknown'}")

    if "SBOX_REALM_SHARED server=true client=false" not in text:
        errors.append("shared autorun did not execute on server")
    if "SBOX_REALM_SERVER_ONLY server=true client=false" not in text:
        errors.append("server autorun did not execute on server")
    if "[lua_cl] SBOX_REALM_SHARED server=false client=true" not in text:
        errors.append("shared autorun did not sync/execute on client")
    if "[lua_cl] SBOX_REALM_CLIENT_ONLY server=false client=true" not in text:
        errors.append("client autorun did not execute on client")
    if "[lua_cl] SBOX_REALM_SERVER_ONLY" in text:
        errors.append("server-only autorun leaked onto client")
    if "SBOX_REALM_CLIENT_ONLY server=true" in text:
        errors.append("client-only autorun executed on server")
    if "script sync: sent 3 file(s)" not in text:
        errors.append("LuaSync did not send the expected 3 files (shared, client, big include)")
    if "[lua_cl] state ready (LuaJIT 2.1.ROLLING, memory limit 256 MB, source server, 2 script(s))" not in text:
        errors.append("client did not initialize from server-synced batch")
    if not re.search(r"\[lua_cl\] SBOX_CL_LIBS ffi=nil io=nil debug=nil osexec=nil ostime=true osclock=true loadlib=nil cpath=''", text):
        errors.append("client sandbox library restrictions are not in effect")
    if "[lua_cl] SBOX_CL_FFI ok=false" not in text:
        errors.append("client require('ffi') unexpectedly succeeded")
    if "[lua_cl] SBOX_CL_BIT band=2" not in text:
        errors.append("client bit library is not available")
    if "[lua_cl] SBOX_CL_CURTIME type=number nonneg=true" not in text:
        errors.append("client CurTime() check failed")
    if "[lua_cl] SBOX_CL_TRAVERSAL=false" not in text:
        errors.append("client include() did not reject path traversal")
    if "[lua_cl] SBOX_CL_BIG_LOADED" not in text or "[lua_cl] SBOX_CL_BIG_SUM=12345" not in text:
        errors.append("client multi-chunk (>2 KB) include via AddCSLuaFile(path) failed")
    if "[lua_cl] SBOX_CL_THINK frames=5" not in text:
        errors.append("client Think hook did not fire")
    if "[lua_cl] SBOX_CL_HUDPAINT" not in text:
        errors.append("client HUDPaint hook did not fire")
    if "[lua_cl] SBOX_CL_TIMER curt=true" not in text:
        errors.append("client timer.Simple did not fire")
    if not re.search(r"\[lua_cl\] SBOX_CL_RUN\s+5\s+Vector\(1\.000, 0\.000, -0\.000\)", text):
        errors.append("client lua_run_cl Vector/QAngle check failed")
    if not re.search(
        r"SBOX_CL_RUN_ERROR\s*\nstack traceback:\s*\n\s*\[C\]: in function 'error'"
        r"\s*\n\s*lua_run_cl:1: in function 'f'",
        text,
    ):
        errors.append("lua_run_cl error did not include a full stack trace")
    if "[lua_cl] =lua_run_cl: instruction limit exceeded (2000000 instructions)" not in text:
        errors.append("client watchdog did not interrupt infinite loop")
    if not re.search(r"\[lua_cl\] SBOX_CL_AFTER_HANG\s+42", text):
        errors.append("client Lua state was not usable after watchdog")
    if "[lua_cl] reload complete" not in text:
        errors.append("lua_reload_cl did not complete")
    if text.count("[lua_cl] SBOX_REALM_CLIENT_ONLY server=false client=true") < 2:
        errors.append("lua_reload_cl did not re-run synced client scripts")
    if len(re.findall(r"lua_mem_cl: current [0-9.]+ KB \([0-9.]+ MB\), peak [0-9.]+ MB, limit 256 MB", text)) < 2:
        errors.append("lua_mem_cl did not report memory usage")
    if "SBOX_NET_UNREG ok=false" not in text:
        errors.append("server net.Start did not reject unregistered string")
    if "[lua_cl] SBOX_CL_NET_UNREG ok=false" not in text:
        errors.append("client net.Start did not reject unregistered string")
    if "[lua_cl] SBOX_CL_NET_INIT ent=true u=77" not in text:
        errors.append("client did not receive initial entity over net")
    if "SBOX_NET_SRV_RX" not in text or "i5=-7 u13=5001 f=1.50 d=3.14159 s=true raw=true" not in text or "ent=true tbl=true" not in text:
        errors.append("server net.Receive roundtrip payload mismatch")
    if "[lua_cl] SBOX_CL_NET_PONG ok=true" not in text:
        errors.append("client net.Receive pong payload mismatch")
    if "[lua_cl] SBOX_CL_NET_BIG len=9000 match=true" not in text:
        errors.append("client >8KB fragmented net message failed")
    if "[lua_cl] SBOX_CL_NET_TRUNC a=5 b=0 c_empty=true" not in text:
        errors.append("client truncated net read safety check failed")
    if "SBOX_NET_LEN_SRV len=3" not in text:
        errors.append("server net.Receive len is not byte length (expected 3)")
    if "[lua_cl] SBOX_CL_NET_LEN len=4" not in text:
        errors.append("client net.Receive len is not byte length (expected 4)")
    if "[lua_cl] SBOX_CL_NET_HUGE empty=true badbits=true" not in text:
        errors.append("net.ReadData/net.ReadInt bounds check failed")
    if "SBOX_SURFACE_API true true true true scr=truex=true" not in text:
        errors.append("surface/draw/gui/input API missing")
    if "SBOX_SURFACE_COLOR true" not in text:
        errors.append("Color() helper failed")
    if "SBOX_SURFACE_MAT valid=true" not in text:
        errors.append("Material(path) failed to load")
    if "SBOX_SURFACE_PNG valid=true" not in text:
        errors.append("Material(PNG) failed to load")
    if "SBOX_SURFACE_OUTSIDE tw=true th=true" not in text:
        errors.append("surface text sizing outside HUDPaint failed")
    if "SBOX_DRAW_OUTSIDE ok=true" not in text:
        errors.append("draw.* outside HUDPaint was not a safe no-op")
    if "SBOX_GUI_INIT visible=false" not in text:
        errors.append("gui screen clicker did not start hidden")
    if "SBOX_GUI_ON visible=true pos=true mx=true my=true" not in text:
        errors.append("gui screen clicker / mouse position failed")
    if "SBOX_GUI_OFF visible=false" not in text:
        errors.append("gui screen clicker did not disable")
    if "SBOX_INPUT mouse=false key=false" not in text:
        errors.append("input.IsMouseDown/IsKeyDown query failed")
    if "[lua_cl] SBOX_SURFACE_PAINT ok=true" not in text:
        errors.append("surface draw inside HUDPaint failed")
    if "[lua_cl] SBOX_HOOK_SPAWN_OPEN" not in text or "[lua_cl] SBOX_HOOK_SPAWN_CLOSE" not in text:
        errors.append("spawn menu open/close hooks did not fire")
    if "[lua_cl] SBOX_HOOK_CONTEXT_OPEN" not in text or "[lua_cl] SBOX_HOOK_CONTEXT_CLOSE" not in text:
        errors.append("context menu open/close hooks did not fire")
    if "net.WriteString: string too long" not in text and "net.SendToServer: write error, message not sent" not in text:
        errors.append("net.WriteString oversize did not abort the message")
    if "net.SendToServer: unreliable payload too large" not in text:
        errors.append("unreliable payload size limit did not trigger")
    if "net.WriteInt: bits 33 outside 1..32" not in text:
        errors.append("net.WriteInt did not reject invalid bit width")
    if "net.WriteTable: element limit" not in text:
        errors.append("net.WriteTable did not reject oversized table")
    if "net.ReadData: length 1000000000 outside payload bounds" not in text:
        errors.append("net.ReadData did not reject hostile length")
    if "net.ReadInt: bits 33 outside 1..32" not in text:
        errors.append("net.ReadInt did not report invalid bit width")
    if "LuaNet: rate-limiting" not in text:
        errors.append("server LuaNet rate limiter did not trigger on flood")
    if "i5=-3 u13=100 f=2.50 d=2.71828 s=true raw=true" not in text:
        errors.append("net.* did not continue working after lua_reload_cl")

    if args.keep_log:
        info(f"client log: {log_path}")
    else:
        log_path.unlink(missing_ok=True)

    return not errors, errors


def main() -> int:
    root = Path(__file__).resolve().parents[1]
    game_build = Path(os.environ.get("XASH_GAME_BUILD", root.parent / "game_build")).resolve()

    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--game-build", type=Path, default=game_build)
    parser.add_argument("--map", default="test")
    parser.add_argument("--port", type=int, default=27140)
    parser.add_argument("--timeout", type=float, default=45.0)
    parser.add_argument("--keep-log", action="store_true")
    args = parser.parse_args()

    game_build = args.game_build.resolve()
    engine = game_build / "xash3d"
    game_dir = game_build / "sandbox"
    server_so = game_dir / "dlls" / "hl_amd64.so"
    client_so = game_dir / "cl_dlls" / "client_amd64.so"

    missing = [str(p) for p in (engine, game_dir, server_so, client_so) if not p.exists()]
    if missing:
        fail("missing required path(s): " + ", ".join(missing))
        info("run tools/build.sh first, or set XASH_GAME_BUILD")
        return 2

    all_errors: list[str] = []

    srv_ok, srv_errors = run_server_test(engine, game_build, game_dir, args)
    if not srv_ok:
        all_errors.extend(srv_errors)

    cl_ok, cl_errors = run_client_test(engine, game_build, game_dir, args)
    if not cl_ok:
        all_errors.extend(cl_errors)

    if all_errors:
        print("\n==> FAILED")
        for err in all_errors:
            print(f"  - {err}")
        if not args.keep_log:
            print("  (re-run with --keep-log to retain the logs)")
        return 1

    print("\n==> Lua server + client test OK")
    return 0


if __name__ == "__main__":
    sys.exit(main())
