#!/usr/bin/env bash
# Build LuaJIT 2.1 (GC64, no FFI) through the 3rdparty/lua CMake driver.
#
# Usage:
#   tools/build_lua.sh [--clean]
#
# Environment:
#   CMAKE   cmake executable (default: cmake)

set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
CMAKE="${CMAKE:-cmake}"
BUILD="$ROOT/3rdparty/lua/Build/Linux_Release"

for arg in "$@"; do
	case "$arg" in
		--clean) rm -rf "$BUILD" ;;
		--help|-h)
			sed -n '2,10p' "${BASH_SOURCE[0]}" | sed 's/^# \{0,1\}//'
			exit 0
			;;
		*)
			echo "error: unknown argument: $arg" >&2
			exit 2
			;;
	esac
done

if ! command -v "$CMAKE" >/dev/null 2>&1; then
	echo "error: cmake not found (install cmake or set CMAKE=/path/to/cmake)" >&2
	exit 1
fi

echo "==> configure lua deps"
"$CMAKE" -S "$ROOT/3rdparty/lua" -B "$BUILD" \
	-DCMAKE_BUILD_TYPE=Release

echo "==> build LuaJIT (GC64, no FFI)"
"$CMAKE" --build "$BUILD" -j"${JOBS:-$(nproc)}"

LIB="$ROOT/3rdparty/lua/luajit/src/libluajit.a"
[ -f "$LIB" ] || { echo "error: missing $LIB" >&2; exit 1; }
HDR="$ROOT/3rdparty/lua/sol2/include/sol/sol.hpp"
[ -f "$HDR" ] || { echo "error: missing $HDR" >&2; exit 1; }

echo "==> lua deps OK: $LIB"
