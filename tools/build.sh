#!/usr/bin/env bash
# Build the Sandbox game libraries and deploy them into game_build/sandbox.
#
# Usage:
#   tools/build.sh              build, deploy, run the dedicated-server smoke test
#   tools/build.sh --no-smoke   build and deploy only
#   tools/build.sh --help
#
# Environment:
#   XASH_GAME_BUILD   path to the game_build directory (default: ../game_build)
#   JOBS              parallel build jobs (default: nproc)

set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
GAME_BUILD="${XASH_GAME_BUILD:-$ROOT/../game_build}"
GAME_DIR="$GAME_BUILD/sandbox"
JOBS="${JOBS:-$(nproc)}"
SMOKE=1

usage()
{
	sed -n '2,14p' "${BASH_SOURCE[0]}" | sed 's/^# \{0,1\}//'
}

for arg in "$@"; do
	case "$arg" in
		--no-smoke) SMOKE=0 ;;
		--help|-h)  usage; exit 0 ;;
		*)          echo "error: unknown argument: $arg" >&2; usage >&2; exit 2 ;;
	esac
done

fail()
{
	echo "error: $*" >&2
	exit 1
}

cd "$ROOT"

# LuaJIT 2.1 (GC64, no FFI) + sol2. The waf link step needs the static library.
if [ ! -f "$ROOT/3rdparty/lua/luajit/src/libluajit.a" ]; then
	echo "==> build LuaJIT/sol2 dependencies"
	"$ROOT/tools/build_lua.sh"
fi

# Configure once. Re-run configure manually if the toolchain changes.
if [ ! -f .lock-waf_linux_build ]; then
	echo "==> configure (64-bit release)"
	./waf configure -8 -T release
fi

echo "==> build (-j$JOBS)"
./waf build -j"$JOBS"

SERVER_SO="$ROOT/build/dlls/hl_amd64.so"
CLIENT_SO="$ROOT/build/cl_dll/client_amd64.so"

[ -f "$SERVER_SO" ] || fail "missing $SERVER_SO"
[ -f "$CLIENT_SO" ] || fail "missing $CLIENT_SO"
[ -d "$GAME_DIR" ]  || fail "game directory not found: $GAME_DIR (set XASH_GAME_BUILD)"

echo "==> deploy to $GAME_DIR"
mkdir -p "$GAME_DIR/dlls" "$GAME_DIR/cl_dlls"
install -m 755 "$SERVER_SO" "$GAME_DIR/dlls/hl_amd64.so"
install -m 755 "$CLIENT_SO" "$GAME_DIR/cl_dlls/client_amd64.so"

# Game balance (health kits, weapons, monsters). Without this file every
# sk_* cvar stays at its zero default and e.g. medkits heal 0 health.
if [ -f "$ROOT/game/skill.cfg" ]; then
	install -m 644 "$ROOT/game/skill.cfg" "$GAME_DIR/skill.cfg"
fi

# The sandbox client smooths prop_sandbox entities itself and marks them with
# an eflags bit. Stock delta.lst only transmits one eflags bit, so widen it to
# a full byte for both the server and the client decoder.
if [ -f "$ROOT/game/delta.lst" ]; then
	install -m 644 "$ROOT/game/delta.lst" "$GAME_DIR/delta.lst"
fi

if [ "$SMOKE" -eq 0 ]; then
	echo "==> smoke test skipped"
	exit 0
fi

XASH_BIN="$GAME_BUILD/xash3d"
[ -x "$XASH_BIN" ] || fail "missing engine binary: $XASH_BIN"

SMOKE_LOG="$(mktemp "${TMPDIR:-/tmp}/xash-sandbox-smoke.XXXXXX.log")"
trap 'rm -f "$SMOKE_LOG"' EXIT

echo "==> smoke test (dedicated server, map test)"
set +e
timeout 20 "$XASH_BIN" -dedicated -game sandbox +map test +port 27099 >"$SMOKE_LOG" 2>&1 &
SMOKE_PID=$!
set -e

SMOKE_OK=0
for _ in $(seq 1 100); do
	if grep -q "player server started" "$SMOKE_LOG"; then
		SMOKE_OK=1
		break
	fi
	if ! kill -0 "$SMOKE_PID" 2>/dev/null; then
		break
	fi
	sleep 0.2
done

kill "$SMOKE_PID" 2>/dev/null || true
wait "$SMOKE_PID" 2>/dev/null || true

if [ "$SMOKE_OK" -ne 1 ] || grep -q "Host_Error" "$SMOKE_LOG"; then
	echo "--- smoke log ---" >&2
	tail -50 "$SMOKE_LOG" >&2
	fail "dedicated server did not start correctly"
fi

echo "==> smoke test OK"
