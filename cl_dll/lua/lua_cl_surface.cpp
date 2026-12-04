// Thin 2D surface/material/font bridge for the client Lua state.
//
// Everything here is a direct call into the engine's HUD drawing primitives:
// pfnFillRGBABlend for solid rectangles, pTriAPI for polygons/lines,
// pfnPIC_* for PNG/TGA/BMP materials and pfnDrawConsoleString for text.
// Draw calls are hard no-ops outside HUDPaint.

#include "lua_cl_internal.h"
#include "lua_cl_math.h"
#include "sandbox_lua_cl.h"

#include "hud.h"
#include "cl_util.h"
#include "triangleapi.h"
#include "keydefs.h"

#include <cmath>
#include <cstring>
#include <string>
#include <tuple>
#include <unordered_map>

// Implemented in input_mouse.cpp; on GoldSource these actually release the
// mouse, on FWGS the engine's relative-mode path is used as a fallback.
extern "C" void IN_ActivateMouse( void );
extern "C" void IN_DeactivateMouse( void );

namespace sboxluacl
{
	namespace
	{
		struct MaterialState
		{
			int	handle;
			int	width;
			int	height;
			bool	sprite;
			bool	valid;

			MaterialState( ) : handle( 0 ), width( 0 ), height( 0 ),
				sprite( false ), valid( false ) {}

			bool IsValid( void ) const { return valid; }
			int GetWidth( void ) const { return width; }
			int GetHeight( void ) const { return height; }
		};

		struct FontState
		{
			std::string	name;
			int		size;
			int		weight;
			bool		antialias;
			bool		shadow;

			FontState( ) : size( 16 ), weight( 400 ), antialias( true ),
				shadow( false ) {}
		};

		bool		s_bInPaint = false;
		int		s_iDrawColor[4] = { 255, 255, 255, 255 };
		int		s_iTextColor[4] = { 255, 255, 255, 255 };
		int		s_iTextX = 0;
		int		s_iTextY = 0;
		FontState	s_Font;
		MaterialState	s_Material;
		std::unordered_map<std::string, MaterialState> s_Materials;

		float	SBox_LuaClClampf( float value, float low, float high )
		{
			if( value < low ) return low;
			if( value > high ) return high;
			return value;
		}

		void SBox_LuaClDrawQuad( float x0, float y0, float x1, float y1,
			float x2, float y2, float x3, float y3 )
		{
			if( !s_bInPaint || !gEngfuncs.pTriAPI )
				return;

			gEngfuncs.pTriAPI->RenderMode( kRenderNormal );
			gEngfuncs.pTriAPI->CullFace( TRI_NONE );
			gEngfuncs.pTriAPI->Begin( TRI_POLYGON );
			gEngfuncs.pTriAPI->Color4f( s_iDrawColor[0] / 255.0f,
				s_iDrawColor[1] / 255.0f, s_iDrawColor[2] / 255.0f,
				s_iDrawColor[3] / 255.0f );
			gEngfuncs.pTriAPI->Vertex3f( x0, y0, 0.0f );
			gEngfuncs.pTriAPI->Vertex3f( x1, y1, 0.0f );
			gEngfuncs.pTriAPI->Vertex3f( x2, y2, 0.0f );
			gEngfuncs.pTriAPI->Vertex3f( x3, y3, 0.0f );
			gEngfuncs.pTriAPI->End( );
		}

		void SBox_LuaClDrawLine( float x1, float y1, float x2, float y2 )
		{
			float dx = x2 - x1;
			float dy = y2 - y1;
			float len = sqrtf( dx * dx + dy * dy );

			if( len < 0.0001f )
				return;

			// Half-pixel perpendicular gives a 1px line without a separate
			// line rasterizer.
			float nx = -dy / len * 0.5f;
			float ny = dx / len * 0.5f;

			SBox_LuaClDrawQuad( x1 + nx, y1 + ny, x2 + nx, y2 + ny,
				x2 - nx, y2 - ny, x1 - nx, y1 - ny );
		}

		void SBox_LuaClReadVertex( const sol::object &value, float &x, float &y )
		{
			x = 0.0f;
			y = 0.0f;

			if( !value.is<sol::table>( ))
				return;

			sol::table vertex = value.as<sol::table>( );
			sol::object vx = vertex[1];
			sol::object vy = vertex[2];

			if( !vx.valid( ) || vx.get_type( ) == sol::type::nil )
				vx = vertex["x"];
			if( !vy.valid( ) || vy.get_type( ) == sol::type::nil )
				vy = vertex["y"];

			if( vx.is<double>( )) x = (float)vx.as<double>( );
			if( vy.is<double>( )) y = (float)vy.as<double>( );
		}

		MaterialState SBox_LuaClLoadMaterial( const std::string &path )
		{
			std::unordered_map<std::string, MaterialState>::const_iterator it =
				s_Materials.find( path );

			if( it != s_Materials.end( ))
				return it->second;

			MaterialState material;

			// Pictures (PNG/TGA/BMP) first; sprites are the fallback for the
			// many .spr assets shipped with the game.
			if( gEngfuncs.pfnPIC_Load )
				material.handle = gEngfuncs.pfnPIC_Load( path.c_str( ), NULL, 0, 0 );

			if( material.handle > 0 )
			{
				material.sprite = false;
				material.width = gEngfuncs.pfnPIC_Width ? gEngfuncs.pfnPIC_Width( material.handle ) : 0;
				material.height = gEngfuncs.pfnPIC_Height ? gEngfuncs.pfnPIC_Height( material.handle ) : 0;
			}
			else
			{
				material.handle = gEngfuncs.pfnSPR_Load ? gEngfuncs.pfnSPR_Load( path.c_str( )) : 0;
				material.sprite = true;
				material.width = material.handle > 0 && gEngfuncs.pfnSPR_Width ?
					gEngfuncs.pfnSPR_Width( material.handle, 0 ) : 0;
				material.height = material.handle > 0 && gEngfuncs.pfnSPR_Height ?
					gEngfuncs.pfnSPR_Height( material.handle, 0 ) : 0;
			}

			material.valid = material.handle > 0 && material.width > 0 && material.height > 0;
			s_Materials[path] = material;
			return material;
		}

		void SBox_LuaClApplyMaterialColor( void )
		{
			if( s_Material.sprite )
			{
				if( gEngfuncs.pfnSPR_Set )
					gEngfuncs.pfnSPR_Set( s_Material.handle, s_iDrawColor[0],
						s_iDrawColor[1], s_iDrawColor[2] );
			}
			else if( gEngfuncs.pfnPIC_Set )
			{
				gEngfuncs.pfnPIC_Set( s_Material.handle, s_iDrawColor[0],
					s_iDrawColor[1], s_iDrawColor[2], s_iDrawColor[3] );
			}
		}

		void SBox_LuaClDrawMaterial( int x, int y, int width, int height,
			const wrect_t *rect )
		{
			if( !s_bInPaint || !s_Material.valid )
				return;

			SBox_LuaClApplyMaterialColor( );

			if( s_Material.sprite )
			{
				if( gEngfuncs.pfnSPR_DrawGeneric )
					gEngfuncs.pfnSPR_DrawGeneric( 0, x, y, rect, 0, 0, width, height );
			}
			else if( gEngfuncs.pfnPIC_DrawTrans )
			{
				gEngfuncs.pfnPIC_DrawTrans( x, y, width, height, rect );
			}
		}
	}

	void BindSurface( sol::state &lua )
	{
		sol::table surface = lua.create_named_table( "surface" );

		surface["ScrW"] = ScreenWidth;
		surface["ScrH"] = ScreenHeight;

		surface.set_function( "SetDrawColor", []( int r, int g, int b, sol::optional<int> a )
		{
			s_iDrawColor[0] = r;
			s_iDrawColor[1] = g;
			s_iDrawColor[2] = b;
			s_iDrawColor[3] = a.value_or( 255 );
		});

		surface.set_function( "DrawRect", []( float x, float y, float width, float height )
		{
			if( !s_bInPaint || width <= 0.0f || height <= 0.0f )
				return;

			gEngfuncs.pfnFillRGBABlend( (int)x, (int)y, (int)width, (int)height,
				s_iDrawColor[0], s_iDrawColor[1], s_iDrawColor[2], s_iDrawColor[3] );
		});

		surface.set_function( "DrawOutlinedRect", []( float x, float y, float width,
			float height, sol::optional<float> thickness )
		{
			if( !s_bInPaint || width <= 0.0f || height <= 0.0f )
				return;

			float t = thickness.value_or( 1.0f );
			if( t <= 0.0f ) t = 1.0f;
			if( t > width * 0.5f ) t = width * 0.5f;
			if( t > height * 0.5f ) t = height * 0.5f;

			gEngfuncs.pfnFillRGBABlend( (int)x, (int)y, (int)width, (int)t,
				s_iDrawColor[0], s_iDrawColor[1], s_iDrawColor[2], s_iDrawColor[3] );
			gEngfuncs.pfnFillRGBABlend( (int)x, (int)( y + height - t ), (int)width, (int)t,
				s_iDrawColor[0], s_iDrawColor[1], s_iDrawColor[2], s_iDrawColor[3] );
			gEngfuncs.pfnFillRGBABlend( (int)x, (int)y, (int)t, (int)height,
				s_iDrawColor[0], s_iDrawColor[1], s_iDrawColor[2], s_iDrawColor[3] );
			gEngfuncs.pfnFillRGBABlend( (int)( x + width - t ), (int)y, (int)t, (int)height,
				s_iDrawColor[0], s_iDrawColor[1], s_iDrawColor[2], s_iDrawColor[3] );
		});

		surface.set_function( "DrawLine", []( float x1, float y1, float x2, float y2 )
		{
			if( !s_bInPaint )
				return;
			SBox_LuaClDrawLine( x1, y1, x2, y2 );
		});

		surface.set_function( "DrawPoly", []( const sol::table &vertices )
		{
			if( !s_bInPaint || !gEngfuncs.pTriAPI )
				return;

			int count = (int)vertices.size( );
			if( count < 3 )
				return;

			float x = 0.0f, y = 0.0f;

			gEngfuncs.pTriAPI->RenderMode( kRenderNormal );
			gEngfuncs.pTriAPI->CullFace( TRI_NONE );
			gEngfuncs.pTriAPI->Begin( TRI_POLYGON );
			gEngfuncs.pTriAPI->Color4f( s_iDrawColor[0] / 255.0f,
				s_iDrawColor[1] / 255.0f, s_iDrawColor[2] / 255.0f,
				s_iDrawColor[3] / 255.0f );

			for( int i = 1; i <= count; i++ )
			{
				SBox_LuaClReadVertex( vertices[i], x, y );
				gEngfuncs.pTriAPI->Vertex3f( x, y, 0.0f );
			}

			gEngfuncs.pTriAPI->End( );
		});

		surface.set_function( "SetMaterial", []( sol::object value )
		{
			if( value.is<MaterialState>( ))
				s_Material = value.as<const MaterialState &>( );
			else
				s_Material = MaterialState( );
		});

		surface.set_function( "DrawTexturedRect", []( float x, float y, float width, float height )
		{
			SBox_LuaClDrawMaterial( (int)x, (int)y, (int)width, (int)height, NULL );
		});

		surface.set_function( "DrawTexturedRectUV", []( float x, float y, float width,
			float height, float u0, float v0, float u1, float v1 )
		{
			if( !s_Material.valid || s_Material.width <= 0 || s_Material.height <= 0 )
				return;

			u0 = SBox_LuaClClampf( u0, 0.0f, 1.0f );
			v0 = SBox_LuaClClampf( v0, 0.0f, 1.0f );
			u1 = SBox_LuaClClampf( u1, 0.0f, 1.0f );
			v1 = SBox_LuaClClampf( v1, 0.0f, 1.0f );

			wrect_t rect;
			rect.left = (int)( u0 * s_Material.width );
			rect.top = (int)( v0 * s_Material.height );
			rect.right = (int)( u1 * s_Material.width );
			rect.bottom = (int)( v1 * s_Material.height );

			SBox_LuaClDrawMaterial( (int)x, (int)y, (int)width, (int)height, &rect );
		});

		surface.set_function( "CreateFont", [&lua]( const std::string &name, sol::optional<sol::table> options )
		{
			sol::table font = lua.create_table( );
			font["name"] = name;

			if( options )
			{
				sol::table opts = *options;
				font["font"] = opts.get<sol::object>( "font" );
				font["size"] = opts.get_or( "size", 16 );
				font["weight"] = opts.get_or( "weight", 400 );
				font["antialias"] = opts.get_or( "antialias", true );
				font["shadow"] = opts.get_or( "shadow", false );
			}
			else
			{
				font["size"] = 16;
				font["weight"] = 400;
				font["antialias"] = true;
				font["shadow"] = false;
			}

			return font;
		});

		surface.set_function( "SetFont", []( sol::object value )
		{
			if( !value.is<sol::table>( ))
			{
				s_Font = FontState( );
				return;
			}

			sol::table font = value.as<sol::table>( );

			s_Font.name = font.get_or( "name", std::string( ));
			s_Font.size = font.get_or( "size", 16 );
			s_Font.weight = font.get_or( "weight", 400 );
			s_Font.antialias = font.get_or( "antialias", true );
			s_Font.shadow = font.get_or( "shadow", false );
		});

		surface.set_function( "SetTextColor", []( int r, int g, int b, sol::optional<int> a )
		{
			s_iTextColor[0] = r;
			s_iTextColor[1] = g;
			s_iTextColor[2] = b;
			s_iTextColor[3] = a.value_or( 255 );
		});

		surface.set_function( "SetTextPos", []( int x, int y )
		{
			s_iTextX = x;
			s_iTextY = y;
		});

		surface.set_function( "DrawText", []( const std::string &text )
		{
			if( !s_bInPaint || text.empty( ))
				return;

			gEngfuncs.pfnDrawSetTextColor( s_iTextColor[0] / 255.0f,
				s_iTextColor[1] / 255.0f, s_iTextColor[2] / 255.0f );

			if( s_Font.shadow )
			{
				gEngfuncs.pfnDrawSetTextColor( 0.0f, 0.0f, 0.0f );
				gEngfuncs.pfnDrawConsoleString( s_iTextX + 1, s_iTextY + 1, text.c_str( ));
				gEngfuncs.pfnDrawSetTextColor( s_iTextColor[0] / 255.0f,
					s_iTextColor[1] / 255.0f, s_iTextColor[2] / 255.0f );
			}

			gEngfuncs.pfnDrawConsoleString( s_iTextX, s_iTextY, text.c_str( ));
		});

		surface.set_function( "GetTextSize", []( const std::string &text ) -> std::tuple<int, int>
		{
			int width = 0, height = 0;
			gEngfuncs.pfnDrawConsoleStringLen( text.c_str( ), &width, &height );
			return std::make_tuple( width, height );
		});

		lua.new_usertype<MaterialState>( "Material",
			sol::no_constructor,
			"IsValid", &MaterialState::IsValid,
			"Width", &MaterialState::GetWidth,
			"Height", &MaterialState::GetHeight );

		lua.set_function( "Material", []( const std::string &path ) -> MaterialState
		{
			return SBox_LuaClLoadMaterial( path );
		});

		lua.set_function( "ScrW", []( void ) -> int { return ScreenWidth; });
		lua.set_function( "ScrH", []( void ) -> int { return ScreenHeight; });

		sol::table render = lua.create_named_table( "render" );
		render.set_function( "SetScissorRect", []( int x1, int y1, int x2, int y2, bool enabled )
		{
			if( !s_bInPaint )
				return;

			if( !enabled )
			{
				if( gEngfuncs.pfnSPR_DisableScissor )
					gEngfuncs.pfnSPR_DisableScissor( );
				return;
			}

			if( x2 < x1 ) { int t = x1; x1 = x2; x2 = t; }
			if( y2 < y1 ) { int t = y1; y1 = y2; y2 = t; }

			x1 = (int)SBox_LuaClClampf( (float)x1, 0.0f, (float)ScreenWidth );
			y1 = (int)SBox_LuaClClampf( (float)y1, 0.0f, (float)ScreenHeight );
			x2 = (int)SBox_LuaClClampf( (float)x2, 0.0f, (float)ScreenWidth );
			y2 = (int)SBox_LuaClClampf( (float)y2, 0.0f, (float)ScreenHeight );

			if( gEngfuncs.pfnSPR_EnableScissor )
				gEngfuncs.pfnSPR_EnableScissor( x1, y1, x2 - x1, y2 - y1 );
		});
	}

	void SBox_LuaCl_SetInPaint( bool inPaint )
	{
		s_bInPaint = inPaint;

		if( inPaint && g_pState )
		{
			sol::object obj = ( *g_pState )["surface"];

			if( obj.is<sol::table>( ))
			{
				sol::table surface = obj.as<sol::table>( );
				surface["ScrW"] = ScreenWidth;
				surface["ScrH"] = ScreenHeight;
			}
		}
	}

	void SBox_LuaCl_ResetScissor( void )
	{
		if( gEngfuncs.pfnSPR_DisableScissor )
			gEngfuncs.pfnSPR_DisableScissor( );
	}
}

void SBox_LuaCl_SetInPaint( bool inPaint )
{
	sboxluacl::SBox_LuaCl_SetInPaint( inPaint );
}

void SBox_LuaCl_ResetScissor( void )
{
	sboxluacl::SBox_LuaCl_ResetScissor( );
}
