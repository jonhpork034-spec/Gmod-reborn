#!/usr/bin/env python3
"""Headless test stand for the Sandbox server library.

Runs a dedicated server with SBOX_TEST_MODE=1. The server performs a
deterministic selftest (spawn -> physgun -> undo -> cleanup), then an
80 prop + 15 NPC stress run, and finally prints machine-readable markers.

Checks:
  * prop precache count and configured limit (must stay <= 120);
  * selftest PASS marker;
  * stress counters;
  * final stats (props / NPC / bodies);
  * Host_Error, Sys_Error or crash markers in the log.

Exit code is non-zero on any failure.
"""

from __future__ import annotations

import argparse
import os
import re
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

ANSI_RE = re.compile(r"\x1b\[[0-9;]*m")

CRASH_PATTERNS = (
    "Host_Error",
    "Sys_Error",
    "Segmentation fault",
    "core dumped",
    "Server was killed due to an error",
    "FATAL ERROR",
)

EXPECTED_PROPS = 80
EXPECTED_NPCS = 15
MAX_PRECACHE = 120


def info(msg: str) -> None:
    print(f"  {msg}")


def bsp_model_min_z(path: Path) -> float | None:
    """Return model 0's minimum Z from a BSP30 file, if it can be read.

    The fall-through check must be relative to the map: crossfire legitimately
    sits thousands of units below test.bsp, so a fixed threshold is wrong.
    """
    try:
        data = path.read_bytes()
    except OSError:
        return None

    if len(data) < 124 or struct.unpack_from("<i", data, 0)[0] != 30:
        return None

    offset, length = struct.unpack_from("<2i", data, 4 + 14 * 8)
    if offset < 0 or length < 64 or offset + length > len(data):
        return None

    min_z = struct.unpack_from("<f", data, offset + 8)[0]
    return min_z if min_z == min_z else None  # reject NaN


def fail(msg: str) -> None:
    print(f"FAIL: {msg}", file=sys.stderr)


def main() -> int:
    root = Path(__file__).resolve().parents[1]
    game_build = Path(
        os.environ.get("XASH_GAME_BUILD", root.parent / "game_build")
    ).resolve()

    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--game-build", type=Path, default=game_build)
    parser.add_argument("--map", default="test")
    parser.add_argument("--port", type=int, default=27099)
    parser.add_argument("--timeout", type=float, default=60.0)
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

    log_fd, log_name = tempfile.mkstemp(prefix="sbox-test-", suffix=".log", dir="/tmp")
    os.close(log_fd)
    log_path = Path(log_name)

    env = dict(os.environ)
    env["SBOX_TEST_MODE"] = "1"
    env["LD_LIBRARY_PATH"] = (
        str(game_build) + ":" + env.get("LD_LIBRARY_PATH", "")
    )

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

    print("==> sandbox server test")
    info(f"engine: {engine}")
    info(f"game:   {game_dir}")
    info("mode:   selftest + stress (80 props, 15 NPC)")

    timed_out = False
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
    except OSError as exc:
        fail(f"could not start server: {exc}")
        log_path.unlink(missing_ok=True)
        return 2

    text = ANSI_RE.sub("", log_path.read_text(encoding="utf-8", errors="replace"))
    errors: list[str] = []

    crash_hits = [p for p in CRASH_PATTERNS if p in text]
    if crash_hits:
        errors.append("crash patterns in log: " + ", ".join(crash_hits))
    if timed_out:
        errors.append(f"server did not finish within {args.timeout:.0f}s")
    if proc.returncode != 0:
        errors.append(f"server exit code {proc.returncode}")

    m = re.search(r"\[sbox\] precached (\d+) prop models \(limit (\d+)\)", text)
    if not m:
        errors.append("precache marker missing")
    else:
        count, limit = int(m.group(1)), int(m.group(2))
        info(f"precache: {count} models (limit {limit})")
        if count <= 0:
            errors.append("no prop models precached")
        if limit > MAX_PRECACHE:
            errors.append(f"precache limit {limit} exceeds safe maximum {MAX_PRECACHE}")
        if count > limit:
            errors.append(f"precached {count} models above configured limit {limit}")

    if "[phys] Jolt ready" not in text:
        errors.append("Jolt did not initialize")
    m = re.search(r"\[phys\] BSP collision: ([^\n]+), (\d+) triangles", text)
    if not m:
        errors.append("BSP collision mesh marker missing")
    else:
        info(f"collision: {m.group(1)} ({m.group(2)} triangles)")
        if int(m.group(2)) <= 0:
            errors.append("BSP collision mesh has no triangles")

    m = re.search(r"\[sbox\] selftest PASS checks=(\d+)", text)
    if m:
        info(f"selftest: PASS ({m.group(1)} checks)")
        if int(m.group(1)) <= 0:
            errors.append("selftest reported zero checks")
    elif "[sbox] selftest FAIL" in text:
        detail = re.search(r"\[sbox\] selftest FAIL[^\n]*", text)
        errors.append(detail.group(0) if detail else "selftest failed")
    else:
        errors.append("selftest PASS marker missing")

    m = re.search(
        r"\[sbox\] stress props=(\d+)/(\d+) npcs=(\d+)/(\d+)", text
    )
    if not m:
        errors.append("stress marker missing")
    else:
        props, want_props, npcs, want_npcs = (int(x) for x in m.groups())
        info(f"stress: {props} props, {npcs} NPC")
        if props != EXPECTED_PROPS or want_props != EXPECTED_PROPS:
            errors.append(f"stress props {props}/{want_props}, expected {EXPECTED_PROPS}")
        if npcs != EXPECTED_NPCS or want_npcs != EXPECTED_NPCS:
            errors.append(f"stress NPC {npcs}/{want_npcs}, expected {EXPECTED_NPCS}")

    m = re.search(
        r"\[sbox\] test-final props=(\d+) npcs=(\d+) free_edicts=(\d+) "
        r"physics_bodies=(\d+) phys_ms=([0-9.]+) prop_min_z=(-?[0-9.]+)",
        text,
    )
    if not m:
        errors.append("final stats marker missing")
    else:
        props, npcs, free_edicts, bodies, phys_ms, min_z = m.groups()
        info(
            f"final: props={props} npcs={npcs} free_edicts={free_edicts} "
            f"bodies={bodies} phys={phys_ms} ms"
        )
        if int(props) < EXPECTED_PROPS:
            errors.append(f"final prop count {props} below {EXPECTED_PROPS}")
        if int(npcs) < EXPECTED_NPCS:
            errors.append(f"final NPC count {npcs} below {EXPECTED_NPCS}")
        if int(bodies) < EXPECTED_PROPS:
            errors.append(f"physics body count {bodies} below {EXPECTED_PROPS}")
        if int(free_edicts) <= 0:
            errors.append("no free edicts left")
        if float(phys_ms) <= 0.0:
            errors.append("physics step time is zero")

        min_z_limit = -500.0
        bsp_min_z = bsp_model_min_z(game_dir / "maps" / f"{args.map}.bsp")
        if bsp_min_z is not None:
            min_z_limit = bsp_min_z - 64.0
            info(f"map min z: {bsp_min_z:.0f} (fall threshold {min_z_limit:.0f})")

        if float(min_z) < min_z_limit:
            errors.append(
                f"props fell through map: min_z={min_z} (limit {min_z_limit:.0f})"
            )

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

    print("\n==> sandbox test OK")
    return 0


if __name__ == "__main__":
    sys.exit(main())
