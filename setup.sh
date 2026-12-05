#!/usr/bin/env bash
# One-command bootstrap for the Sandbox (Gmod-reborn) project.
#
# Clones the matching engine, initializes submodules, builds Jolt/LuaJIT,
# builds both game libraries and the engine, and deploys the engine binaries
# into game_build. The game assets (maps/models/sounds) are not source code
# and must already be present in $GAME_BUILD/sandbox; the script creates the
# directory tree and warns when it is empty.
#
# Usage:
#   ./setup.sh
#
# Environment:
#   XASH_ROOT         project root (default: parent of this repository)
#   ENGINE_DIR        engine checkout (default: $XASH_ROOT/xash3d-fwgs)
#   XASH_GAME_BUILD   game_build directory (default: $XASH_ROOT/game_build)
#   JOBS              parallel build jobs (default: nproc)

set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
XASH_ROOT="${XASH_ROOT:-$(cd "$ROOT/.." && pwd)}"
ENGINE_DIR="${ENGINE_DIR:-$XASH_ROOT/xash3d-fwgs}"
GAME_BUILD="${XASH_GAME_BUILD:-$XASH_ROOT/game_build}"
ENGINE_REPO="${ENGINE_REPO:-https://github.com/jonhpork034-spec/Gmod-reborn-engine.git}"
JOBS="${JOBS:-$(nproc)}"

info() { printf '\n==> %s\n' "$*"; }
fail() { printf 'error: %s\n' "$*" >&2; exit 1; }

command -v git >/dev/null || fail "git is required"
command -v cmake >/dev/null || fail "cmake is required"
command -v make >/dev/null || fail "make is required"

info "project root: $XASH_ROOT"
info "engine:       $ENGINE_DIR"
info "game_build:   $GAME_BUILD"

# ------------------------------------------------------------------ engine
if [ ! -d "$ENGINE_DIR/.git" ]; then
	if [ -e "$ENGINE_DIR" ]; then
		fail "$ENGINE_DIR exists but is not a git checkout"
	fi
	info "cloning engine"
	git clone "$ENGINE_REPO" "$ENGINE_DIR"
else
	info "engine checkout already present"
fi

info "initializing engine submodules"
git -C "$ENGINE_DIR" submodule update --init --recursive

# The hlsdk repository has the freevgui submodule.
info "initializing hlsdk submodules"
git -C "$ROOT" submodule update --init --recursive

# ------------------------------------------------------------------ Jolt
JOLT_DIR="$ROOT/3rdparty/JoltPhysics"
JOLT_BUILD="$JOLT_DIR/Build/Linux_Release"
JOLT_LIB="$JOLT_BUILD/libJolt.a"

if [ ! -f "$JOLT_LIB" ]; then
	if [ ! -d "$JOLT_DIR/.git" ]; then
		info "cloning Jolt Physics 5.2.0"
		mkdir -p "$ROOT/3rdparty"
		git clone --depth 1 --branch v5.2.0 \
			https://github.com/jrouwe/JoltPhysics.git "$JOLT_DIR"
	fi

	info "building Jolt Physics"
	cmake -S "$JOLT_DIR/Build" -B "$JOLT_BUILD" \
		-DCMAKE_BUILD_TYPE=Release \
		-DCMAKE_POSITION_INDEPENDENT_CODE=ON \
		-DBUILD_SHARED_LIBS=OFF \
		-DUSE_SSE4_2=ON -DUSE_AVX=OFF -DUSE_AVX2=OFF -DUSE_AVX512=OFF \
		-DENABLE_ALL_WARNINGS=OFF -DINTERPROCEDURAL_OPTIMIZATION=OFF \
		-DTARGET_UNIT_TESTS=OFF -DTARGET_HELLO_WORLD=OFF \
		-DTARGET_PERFORMANCE_TEST=OFF -DTARGET_SAMPLES=OFF \
		-DTARGET_VIEWER=OFF
	cmake --build "$JOLT_BUILD" --target Jolt -j"$JOBS"
fi

# ------------------------------------------------------------------ Lua
if [ ! -f "$ROOT/3rdparty/lua/luajit/src/libluajit.a" ]; then
	info "building LuaJIT/sol2"
	"$ROOT/tools/build_lua.sh"
fi

# ------------------------------------------------------------------ hlsdk
cd "$ROOT"

if [ ! -f .lock-waf_linux_build ]; then
	info "configuring hlsdk (64-bit release)"
	./waf configure -8 -T release
fi

info "building game libraries"
./waf build -j"$JOBS"

# ------------------------------------------------------------------ engine
cd "$ENGINE_DIR"

if [ ! -f .lock-waf_linux_build ]; then
	info "configuring engine (64-bit release)"
	./waf configure -T release -8
fi

info "building engine"
./waf build -j"$JOBS"

# ------------------------------------------------------------------ deploy
info "deploying engine binaries"
mkdir -p "$GAME_BUILD" "$GAME_BUILD/sandbox/dlls" "$GAME_BUILD/sandbox/cl_dlls"

install -m 755 "$ENGINE_DIR/build/engine/libxash.so" "$GAME_BUILD/libxash.so"
install -m 755 "$ENGINE_DIR/build/game_launch/xash3d" "$GAME_BUILD/xash3d"
install -m 755 "$ENGINE_DIR/build/filesystem/filesystem_stdio.so" "$GAME_BUILD/filesystem_stdio.so"
install -m 755 "$ENGINE_DIR/build/ref/gl/libref_gl.so" "$GAME_BUILD/libref_gl.so"

if [ -f "$ENGINE_DIR/build/3rdparty/mainui/libmenu.so" ]; then
	install -m 755 "$ENGINE_DIR/build/3rdparty/mainui/libmenu.so" \
		"$GAME_BUILD/sandbox/cl_dlls/menu_amd64.so"
fi

info "deploying game libraries"
XASH_GAME_BUILD="$GAME_BUILD" "$ROOT/tools/build.sh" --no-smoke

if [ ! -f "$GAME_BUILD/sandbox/maps/test.bsp" ]; then
	info "warning: game assets are missing in $GAME_BUILD/sandbox"
	echo "         put maps/models/sounds/sprites there (or set XASH_GAME_BUILD)"
fi

cat <<EOF

==> done

Run the client:
  $GAME_BUILD/run.sh

Run a dedicated server:
  $GAME_BUILD/run_dedicated.sh

Source checkouts:
  hlsdk:  $ROOT
  engine: $ENGINE_DIR
EOF
