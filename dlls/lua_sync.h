// LuaSync user-message protocol shared by the server sender and client VFS.
//
// Every Lua script is sent as a FILE header followed by CHUNK frames. A
// BATCH_END frame only closes the transfer; the client executes scripts after
// it has seen a complete batch. Data is chunked because GoldSrc variable-size
// user messages carry their length in a single byte (255 bytes including the
// type/header fields), so a whole script must never be written with
// WRITE_STRING.
//
// Frame layouts (little endian, engine usermessage payload):
//   FILE:      u8 type=1, u16 fileId, u16 chunkCount, u32 size, string path
//   CHUNK:     u8 type=2, u16 fileId, u16 chunkIndex, u8 data[chunkSize]
//   BATCH_END: u8 type=3, u16 fileCount, u32 generation
//
// Paths are relative to the mod's lua/ directory and are validated by both
// sides (no absolute paths, drive letters, '..' components or backslashes
// surviving normalization).

#pragma once

#define SBOX_LUASYNC_MESSAGE "LuaSync"

enum
{
	SBOX_LUASYNC_FILE = 1,
	SBOX_LUASYNC_CHUNK = 2,
	SBOX_LUASYNC_BATCH_END = 3
};

// 180 bytes of payload + 5 bytes of chunk header + the engine's one-byte
// length field keeps every frame below the GoldSrc 255-byte usermessage limit.
const int SBOX_LUASYNC_CHUNK_SIZE = 180;

// SBOX_LUASYNC_MAX_PATH also bounds NormalizeRelative in lua_fs.h.
const int SBOX_LUASYNC_MAX_PATH = 120;
