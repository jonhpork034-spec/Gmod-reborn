// Shared, sandboxed filesystem helpers for the server and client Lua realms.
//
// Paths handed to scripts are always relative to the mod's lua/ directory and
// use '/' separators. Absolute paths, drive letters, '..' components and
// symlinks that escape lua/ are rejected before a file is opened.
//
// This header intentionally does not depend on Lua, sol2 or engine headers so
// both dlls/lua/ and cl_dll/lua/ can use the same rules.

#pragma once

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <system_error>
#include <vector>

namespace sboxfs
{
	namespace fs = std::filesystem;

	const size_t	kMaxLuaFileSize = 4ull * 1024ull * 1024ull;
	const size_t	kMaxLuaPathLength = 120;

	inline bool HasLuaExtension( const std::string &path )
	{
		if( path.size( ) < 4 )
			return false;

		std::string ext = path.substr( path.size( ) - 4 );

		for( char &c : ext )
			c = (char)tolower( (unsigned char)c );

		return ext == ".lua";
	}

	inline std::string slashes( std::string path )
	{
		std::replace( path.begin( ), path.end( ), '\\', '/' );
		return path;
	}

	// Normalize a path below lua/. Returns false for absolute paths, drive
	// letters, any '..' component, control characters, non-.lua files and
	// paths that are too long for the LuaSync user message.
	inline bool NormalizeRelative( const std::string &input, std::string &out )
	{
		out.clear( );

		if( input.empty( ) || input.size( ) > 512 )
			return false;

		std::string path;
		path.reserve( input.size( ));

		for( char c : input )
		{
			unsigned char value = (unsigned char)c;

			if( value == 0 || value < 0x20 )
				return false;

			if( c == '\\' )
				path.push_back( '/' );
			else
				path.push_back( c );
		}

		if( path.empty( ) || path[0] == '/' || path.find( ':' ) != std::string::npos )
			return false;

		std::vector<std::string> parts;
		size_t start = 0;

		while( start <= path.size( ))
		{
			size_t slash = path.find( '/', start );
			std::string part = path.substr( start,
				slash == std::string::npos ? std::string::npos : slash - start );

			if( part.empty( ) || part == "." )
			{
				// Collapse repeated separators and current-directory parts.
			}
			else if( part == ".." )
			{
				return false;
			}
			else
			{
				parts.push_back( part );
			}

			if( slash == std::string::npos )
				break;

			start = slash + 1;
		}

		if( parts.empty( ))
			return false;

		for( size_t i = 0; i < parts.size( ); i++ )
		{
			if( i > 0 )
				out.push_back( '/' );

			out += parts[i];
		}

		if( out.size( ) > kMaxLuaPathLength || !HasLuaExtension( out ))
			return false;

		return true;
	}

	inline bool ResolveLuaDir( const char *gameDir, std::string &out )
	{
		std::error_code ec;

		if( !gameDir || !*gameDir )
			return false;

		fs::path root = fs::path( gameDir );

		if( root.is_relative( ))
			root = fs::absolute( root, ec );

		if( ec )
			return false;

		root = fs::weakly_canonical( root, ec );

		if( ec )
			return false;

		out = ( root / "lua" ).lexically_normal( ).string( );
		return true;
	}

	inline bool IsUnderRoot( const fs::path &root, const fs::path &path )
	{
		std::error_code ec;
		std::string rootStr = fs::weakly_canonical( root, ec ).string( );

		if( ec )
			return false;

		std::string pathStr = fs::weakly_canonical( path, ec ).string( );

		if( ec || pathStr.size( ) <= rootStr.size( ))
			return false;

		if( pathStr.compare( 0, rootStr.size( ), rootStr ) != 0 )
			return false;

		return pathStr[rootStr.size( )] == '/' || pathStr[rootStr.size( )] == '\\';
	}

	// Resolve an already-normalized relative path below root. The returned
	// path is canonical, so symlinks that leave the root are rejected.
	inline bool ResolveExisting( const fs::path &root, const std::string &relative,
		fs::path &resolved, size_t maxSize = kMaxLuaFileSize )
	{
		std::string normalized;

		if( !NormalizeRelative( relative, normalized ))
			return false;

		std::error_code ec;
		fs::path candidate = fs::weakly_canonical( root / fs::path( normalized ), ec );

		if( ec || !IsUnderRoot( root, candidate ))
			return false;

		if( !fs::is_regular_file( candidate, ec ) || ec )
			return false;

		uintmax_t size = fs::file_size( candidate, ec );

		if( ec || size > maxSize )
			return false;

		resolved = candidate;
		return true;
	}

	inline bool ReadExisting( const fs::path &root, const std::string &relative,
		std::string &out, fs::path *absolute = nullptr, size_t maxSize = kMaxLuaFileSize )
	{
		fs::path resolved;

		if( !ResolveExisting( root, relative, resolved, maxSize ))
			return false;

		std::ifstream file( resolved, std::ios::binary );

		if( !file )
			return false;

		out.assign( std::istreambuf_iterator<char>( file ), std::istreambuf_iterator<char>( ));

		if( absolute )
			*absolute = resolved;

		return true;
	}

	// Collect regular .lua files directly inside root/relativeDir. Results are
	// paths relative to root, sorted alphabetically.
	inline void CollectLuaDir( const fs::path &root, const std::string &relativeDir,
		std::vector<std::string> &out )
	{
		std::error_code ec;
		fs::path dir = root / fs::path( relativeDir );

		if( !fs::is_directory( dir, ec ) || ec )
			return;

		for( fs::directory_iterator it( dir, ec ), end; it != end; it.increment( ec ))
		{
			if( ec )
				break;

			const fs::directory_entry &entry = *it;
			std::error_code fileEc;

			if( !entry.is_regular_file( fileEc ) || fileEc )
				continue;

			if( !HasLuaExtension( entry.path( ).extension( ).string( )))
				continue;

			std::string relative = entry.path( ).lexically_relative( root ).generic_string( );
			std::string normalized;

			if( !NormalizeRelative( relative, normalized ))
				continue;

			out.push_back( normalized );
		}

		std::sort( out.begin( ), out.end( ));
	}

	// Convert a Lua chunk source ("@/abs/path/lua/foo.lua", "@lua/foo.lua")
	// into a path relative to lua/. Returns false for prelude/run chunks.
	inline bool MakeRelativeToLua( const fs::path &root, const char *source, std::string &out )
	{
		out.clear( );

		if( !source || source[0] != '@' )
			return false;

		std::string path = slashes( source + 1 );

		if( path.empty( ))
			return false;

		if( path.compare( 0, 4, "lua/" ) == 0 )
			path.erase( 0, 4 );

		if( !path.empty( ) && path[0] != '/' && !( path.size( ) > 1 && path[1] == ':' ))
			return NormalizeRelative( path, out );

		std::error_code ec;
		fs::path canonical = fs::weakly_canonical( fs::path( path ), ec );

		if( ec )
			return false;

		fs::path canonicalRoot = fs::weakly_canonical( root, ec );

		if( ec )
			return false;

		std::string fileStr = canonical.string( );
		std::string rootStr = canonicalRoot.string( );

		if( fileStr.size( ) <= rootStr.size( ) ||
		    fileStr.compare( 0, rootStr.size( ), rootStr ) != 0 )
			return false;

		if( fileStr[rootStr.size( )] != '/' && fileStr[rootStr.size( )] != '\\' )
			return false;

		return NormalizeRelative( fileStr.substr( rootStr.size( ) + 1 ), out );
	}

	inline std::string DirName( const std::string &relative )
	{
		size_t slash = relative.rfind( '/' );

		if( slash == std::string::npos )
			return "";

		return relative.substr( 0, slash );
	}

	inline std::string JoinRelative( const std::string &dir, const std::string &name )
	{
		if( dir.empty( ))
			return name;

		return dir + "/" + name;
	}
}
