#!/usr/bin/env python3
"""Headless test for the Sandbox server Lua integration.

Creates a temporary lua/autorun/server script, starts a dedicated server,
checks the sandbox restrictions and script API, executes lua_reload/lua_run,
then verifies the markers in the server log.

Run after tools/build.sh (the deployed hl_amd64.so must contain LuaJIT/sol2).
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

TEST_SCRIPT = r"""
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

local e = ents.Create("info_target", Vector(1, 2, 3))
print("SBOX_LUA_TEST_ENT valid=" .. tostring(e and e:IsValid()) ..
	" class=" .. tostring(e and e:GetClassname()) ..
	" pos=" .. tostring(e and e:GetPos()))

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

local frames = 0
hook.Add("Think", "sbox_lua_test", function()
	frames = frames + 1
	if frames == 10 then
		print("SBOX_LUA_TEST_THINK frames=" .. tostring(frames))
	end
end)
hook.Add("PlayerInitialSpawn", "sbox_lua_test", function(ply)
	print("SBOX_LUA_TEST_PLAYER index=" .. tostring(ply:GetIndex()))
end)

print("SBOX_LUA_TEST_OK")
"""


def info(msg: str) -> None:
    print(f"  {msg}")


def fail(msg: str) -> None:
    print(f"FAIL: {msg}", file=sys.stderr)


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

    missing = [str(p) for p in (engine, game_dir, server_so) if not p.exists()]
    if missing:
        fail("missing required path(s): " + ", ".join(missing))
        info("run tools/build.sh first, or set XASH_GAME_BUILD")
        return 2

    autorun_dir = game_dir / "lua" / "autorun" / "server"
    script = autorun_dir / "zz_sbox_lua_test.lua"
    if script.exists():
        fail(f"temporary test file already exists: {script}")
        return 2

    autorun_dir.mkdir(parents=True, exist_ok=True)
    script.write_text(TEST_SCRIPT, encoding="utf-8")

    log_fd, log_name = tempfile.mkstemp(prefix="sbox-lua-test-", suffix=".log", dir="/tmp")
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
    info("mode:   autorun -> hooks -> lua_reload -> lua_run")

    timed_out = False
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
            try:
                time.sleep(4.0)
                proc.stdin.write('lua_reload\n')
                proc.stdin.flush()
                time.sleep(2.5)
                proc.stdin.write('lua_run "print(\'SBOX_LUA_TEST_RUN\', Vector(1,2,3):Length())"\n')
                proc.stdin.flush()
                time.sleep(1.5)
                proc.stdin.write("quit\n")
                proc.stdin.flush()
                proc.wait(timeout=args.timeout)
            except subprocess.TimeoutExpired:
                timed_out = True
                proc.kill()
                proc.wait()
    except OSError as exc:
        fail(f"could not start server: {exc}")
        script.unlink(missing_ok=True)
        log_path.unlink(missing_ok=True)
        return 2
    finally:
        if script.exists():
            script.unlink()
        for path in (autorun_dir, autorun_dir.parent, autorun_dir.parent.parent):
            try:
                path.rmdir()
            except OSError:
                pass

    text = ANSI_RE.sub("", log_path.read_text(encoding="utf-8", errors="replace"))
    errors: list[str] = []

    crash_hits = [p for p in CRASH_PATTERNS if p in text]
    if crash_hits:
        errors.append("crash patterns in log: " + ", ".join(crash_hits))
    if timed_out:
        errors.append(f"server did not finish within {args.timeout:.0f}s")
    if proc.returncode != 0:
        errors.append(f"server exit code {proc.returncode}")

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
    if "SBOX_LUA_TEST_ENT valid=true class=info_target pos=Vector(1.000, 2.000, 3.000)" not in text:
        errors.append("ents.Create/Vector API check failed")
    if "SBOX_LUA_TEST_PROP valid=true" not in text:
        errors.append("ents.SpawnProp failed")
    if "SBOX_LUA_TEST_MOVE pos=Vector(-180.000, 0.000, 60.000) ang=QAngle(0.000, 45.000, 0.000)" not in text:
        errors.append("entity transform API check failed")
    if "SBOX_LUA_TEST_BAD nil=true" not in text:
        errors.append("invalid SpawnProp model did not return nil")
    if "hook failed" in text:
        errors.append("a Lua hook raised an error")

    m = re.search(r"SBOX_LUA_TEST_RUN\s+([0-9.]+)", text)
    if m:
        info(f"lua_run vector length: {m.group(1)}")

    if args.keep_log:
        info(f"log: {log_path}")
    else:
        log_path.unlink(missing_ok=True)

    if errors:
        print("\n==> FAILED")
        for err in errors:
            print(f"  - {err}")
        if not args.keep_log:
            print("  (re-run with --keep-log to retain the server log)")
        return 1

    print("\n==> Lua server test OK")
    return 0


if __name__ == "__main__":
    sys.exit(main())
