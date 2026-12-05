#!/usr/bin/env bash
# Assemble a portable Linux x86_64 release archive.
#
# The binaries are expected to come from the "Release builds" GitHub Actions
# workflow (or from a local build). The game assets are copied from the game
# directory as hard links, so the 46 identically-named WAD files are stored
# only once inside the archive.
#
# Usage:
#   tools/package_linux.sh --binaries DIR [options]
#
# Options:
#   --binaries DIR   directory with xash3d, libxash.so, libSDL2-2.0.so.0, ...
#   --game DIR       game directory with assets (default: ../game_build/sandbox)
#   --version VER    version string (default: git describe --tags or 0.1.0)
#   --out DIR        output directory (default: ../release)
#   --help
#
# Environment:
#   STAGE_DIR        staging directory (default: ../release_stage)

set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BINARIES=""
GAME="${XASH_GAME_DIR:-$ROOT/../game_build/sandbox}"
VERSION=""
OUT="${XASH_RELEASE_DIR:-$ROOT/../release}"
STAGE="${STAGE_DIR:-$ROOT/../release_stage}"

usage()
{
	sed -n '2,20p' "${BASH_SOURCE[0]}" | sed 's/^# \{0,1\}//'
}

fail()
{
	echo "error: $*" >&2
	exit 1
}

while [ $# -gt 0 ]; do
	case "$1" in
		--binaries) BINARIES="$2"; shift 2 ;;
		--game)     GAME="$2"; shift 2 ;;
		--version)  VERSION="$2"; shift 2 ;;
		--out)      OUT="$2"; shift 2 ;;
		--help|-h)  usage; exit 0 ;;
		*)          echo "error: unknown argument: $1" >&2; usage >&2; exit 2 ;;
	esac
done

[ -n "$BINARIES" ] || fail "--binaries is required (run the release workflow first)"
[ -d "$BINARIES" ] || fail "binaries directory not found: $BINARIES"
[ -d "$GAME" ]     || fail "game directory not found: $GAME"

if [ -z "$VERSION" ]; then
	VERSION="$(git -C "$ROOT" describe --tags --always 2>/dev/null || echo 0.1.0)"
fi

for f in xash3d libxash.so libref_gl.so filesystem_stdio.so libmenu.so \
	hl_amd64.so client_amd64.so; do
	[ -f "$BINARIES/$f" ] || fail "missing $f in $BINARIES"
done

NAME="Gmod-reborn-linux-x86_64"
DEST="$STAGE/$NAME"
TARBALL_NAME="Gmod-reborn-$VERSION-linux-x86_64"

echo "==> staging $NAME"
rm -rf "$DEST"
mkdir -p "$DEST"

# Hard-link the assets when the staging directory is on the same filesystem as
# the game directory; this keeps the WAD hard-link cluster intact for tar.
if ! cp -al "$GAME" "$DEST/sandbox" 2>/dev/null; then
	echo "==> warning: hard-link copy failed, falling back to a full copy"
	rm -rf "$DEST/sandbox"
	cp -a "$GAME" "$DEST/sandbox"
fi

# Runtime state and per-user files must not be shipped.
rm -rf "$DEST/sandbox/.fontcache" \
	"$DEST/sandbox/.xash_id" \
	"$DEST/sandbox/config.cfg" \
	"$DEST/sandbox/config.cfg.bak" \
	"$DEST/sandbox/video.cfg" \
	"$DEST/sandbox/video.cfg.bak" \
	"$DEST/sandbox/opengl.cfg" \
	"$DEST/sandbox/opengl.cfg.bak" \
	"$DEST/sandbox/console_history.txt" \
	"$DEST/sandbox/voice_ban.dt" \
	"$DEST/sandbox/sbox_test.cfg"

mkdir -p "$DEST/sandbox/dlls" "$DEST/sandbox/cl_dlls"

echo "==> installing binaries"
install -m 755 "$BINARIES/xash3d"                 "$DEST/xash3d"
install -m 755 "$BINARIES/libxash.so"             "$DEST/libxash.so"
install -m 755 "$BINARIES/libref_gl.so"           "$DEST/libref_gl.so"
install -m 755 "$BINARIES/filesystem_stdio.so"    "$DEST/filesystem_stdio.so"
install -m 755 "$BINARIES/libmenu.so"             "$DEST/sandbox/cl_dlls/menu_amd64.so"
install -m 755 "$BINARIES/hl_amd64.so"            "$DEST/sandbox/dlls/hl_amd64.so"
install -m 755 "$BINARIES/client_amd64.so"        "$DEST/sandbox/cl_dlls/client_amd64.so"

# Bundle every shared library that came with the binaries (SDL2, zlib-ng,
# codecs, ...). libmenu.so is the engine's mainui and is installed as the
# game's menu_amd64.so above.
for lib in "$BINARIES"/lib*.so*; do
	[ -e "$lib" ] || continue
	base="$(basename "$lib")"
	[ "$base" = "libmenu.so" ] && continue
	install -m 755 "$lib" "$DEST/$base"
done

echo "==> writing default config"
cat > "$DEST/sandbox/config.cfg" <<'EOF'
// Gmod-reborn default configuration.
// Settings are stored here after the first exit; delete this file to reset.
unbindall
bind "TAB" "+showscores"
bind "ESCAPE" "cancelselect"
bind "SPACE" "+jump"
bind "0" "slot10"
bind "1" "slot1"
bind "2" "slot2"
bind "3" "slot3"
bind "4" "slot4"
bind "5" "slot5"
bind "6" "slot6"
bind "7" "slot7"
bind "8" "slot8"
bind "9" "slot9"
bind "`" "toggleconsole"
bind "a" "+moveleft"
bind "c" "+menu_context"
bind "d" "+moveright"
bind "e" "+use"
bind "q" "+spawnmenu"
bind "s" "+back"
bind "w" "+forward"
bind "z" "gmod_undo"
bind "CTRL" "+duck"
bind "SHIFT" "+speed"
bind "F1" "cmd help"
bind "F6" "savequick"
bind "F7" "loadquick"
bind "F10" "menu_main"
bind "START" "cancelselect"
bind "MWHEELDOWN" "invnext"
bind "MWHEELUP" "invprev"
bind "MOUSE1" "+attack"
bind "MOUSE2" "+attack2"

cl_charset "utf-8"
con_charset "cp1251"
fps_max "0"
m_rawinput "1"
name "Player"
sensitivity "3.0"

sbox_debug "0"
sbox_lua "1"
sbox_maxnpcs "15"
sbox_maxprops "80"
sbox_physics "1"
sbox_precache_limit "120"
sbox_spawndelay "0.15"
sbox_test_mode "0"
EOF

echo "==> writing launchers"
cat > "$DEST/run.sh" <<'EOF'
#!/bin/sh
# Start Gmod-reborn (Xash3D FWGS Sandbox).
cd "$(dirname "$0")" || exit 1
export LD_LIBRARY_PATH="$PWD${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
exec ./xash3d -game sandbox "$@"
EOF

cat > "$DEST/run_dedicated.sh" <<'EOF'
#!/bin/sh
# Start a dedicated Gmod-reborn server without a window.
cd "$(dirname "$0")" || exit 1
export LD_LIBRARY_PATH="$PWD${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
exec ./xash3d -dedicated -game sandbox +map test "$@"
EOF

chmod 755 "$DEST/run.sh" "$DEST/run_dedicated.sh"

cat > "$DEST/README.txt" <<'EOF'
Gmod-reborn — Sandbox на движке Xash3D FWGS
===========================================

Быстрый старт
-------------
  ./run.sh

Игра запустится в полноэкранном режиме с разрешением рабочего стола.
Главное меню -> "New Game" / "Multiplayer" или консоль (~):
  map <название>

Отдельный сервер:
  ./run_dedicated.sh

Требования
----------
  Arch Linux или Arch-подобный дистрибутив (CachyOS, Manjaro, EndeavourOS,
  Garuda, SteamOS), x86_64, OpenGL 2.1+.
  SDL2 и остальные библиотеки уже в архиве.
  Steam Deck: добавьте run.sh как "Non-Steam Game".

Управление
----------
  WASD          движение
  Мышь          обзор, ЛКМ/ПКМ — огонь/альт
  Space         прыжок
  E             использовать
  Q             спавн-меню (Props / NPC / Weapons)
  C             контекстное меню
  Z             Undo
  ~             консоль
  Tab           счёт

Решение проблем
---------------
  * "error while loading shared libraries" — запускайте через ./run.sh,
    он выставляет LD_LIBRARY_PATH на библиотеки рядом с игрой.
  * Чёрный экран / нет OpenGL — обновите драйвер видеокарты.
  * Сбросить настройки — удалите sandbox/config.cfg и sandbox/video.cfg.

Исходники: https://github.com/jonhpork034-spec/Gmod-reborn
EOF

echo "==> packaging"
mkdir -p "$OUT"
TARBALL="$OUT/$TARBALL_NAME.tar.gz"

rm -f "$TARBALL" "$TARBALL.sha256"
tar -C "$STAGE" \
	--owner=0 --group=0 --numeric-owner \
	-czf "$TARBALL" "$NAME"

(
	cd "$OUT"
	sha256sum "$(basename "$TARBALL")" > "$(basename "$TARBALL").sha256"
)

echo "==> done"
ls -lh "$TARBALL"
cat "$TARBALL.sha256"
