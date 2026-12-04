// LuaJIT scripting for the Sandbox client.
//
// The client state mirrors the server sandbox but has no entity or server
// authority. Scripts arrive from the server through the LuaSync user message
// and are kept in memory only; if no batch arrives, the client falls back to
// its local lua/autorun directories for singleplayer development.
//
// This header is sol- and Lua-free so the rest of cl_dll does not re-parse the
// sol2 headers.

#pragma once

void SBox_LuaCl_Init( void );
void SBox_LuaCl_OnConnect( void );
void SBox_LuaCl_Shutdown( void );
void SBox_LuaCl_Frame( double time );
void SBox_LuaCl_Paint( float time );
bool SBox_LuaCl_IsActive( void );
