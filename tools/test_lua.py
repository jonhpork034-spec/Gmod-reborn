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
"""

BIG_INCLUDE_SCRIPT = (
    "-- Multi-chunk (> 2 KB) script synced via AddCSLuaFile(path)\n"
    + ("-- chunk padding line 0123456789abcdef0123456789abcdef\n" * 60)
    + "SBOX_BIG_INCLUDE_SUM = 12345\n"
    + 'print("SBOX_CL_BIG_LOADED")\n'
)

CLIENT_EXEC_CFG = """wait 2500
lua_mem_cl
lua_run_cl "print('SBOX_CL_RUN', Vector(3,4,0):Length(), QAngle(0,0,0):Forward())"
lua_run_cl "local function f() error('SBOX_CL_RUN_ERROR') end f()"
lua_run_cl "while true do end"
lua_run_cl "print('SBOX_CL_AFTER_HANG', 6*7)"
lua_reload_cl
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
