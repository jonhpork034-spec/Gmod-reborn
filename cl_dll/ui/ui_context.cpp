#include "ui_context.h"

#include "hud.h"
#include "cl_util.h"

CUiContext gUi;

void CUiContext::Update( void )
{
	m_flScale = ScreenHeight / 1080.0f;
	if( m_flScale < 0.65f ) m_flScale = 0.65f;
	if( m_flScale > 2.0f )  m_flScale = 2.0f;
}

int CUiContext::Px( int value ) const
{
	return (int)( value * m_flScale + 0.5f );
}

int CUiContext::Width( void ) const { return ScreenWidth; }
int CUiContext::Height( void ) const { return ScreenHeight; }

void CUiContext::Dim( int alpha ) const
{
	gEngfuncs.pfnFillRGBABlend( 0, 0, Width( ), Height( ), 0, 0, 0, alpha );
}

void CUiContext::Fill( const UiRect &r, int red, int green, int blue, int alpha ) const
{
	Fill( r.x, r.y, r.w, r.h, red, green, blue, alpha );
}

void CUiContext::Fill( int x, int y, int w, int h, int red, int green, int blue, int alpha ) const
{
	gEngfuncs.pfnFillRGBABlend( x, y, w, h, red, green, blue, alpha );
}

void CUiContext::Text( int x, int y, const char *text, int red, int green, int blue ) const
{
	if( !text )
		return;
	gEngfuncs.pfnDrawSetTextColor( red / 255.0f, green / 255.0f, blue / 255.0f );
	gEngfuncs.pfnDrawConsoleString( x, y, text );
}

int CUiContext::TextWidth( const char *text ) const
{
	int w = 0, h = 0;
	gEngfuncs.pfnDrawConsoleStringLen( text ? text : "", &w, &h );
	return w;
}

int CUiContext::TextHeight( const char *text ) const
{
	int w = 0, h = 0;
	gEngfuncs.pfnDrawConsoleStringLen( text ? text : "", &w, &h );
	return h;
}

void CUiContext::Cursor( int x, int y ) const
{
	Fill( x - 1, y - Px( 8 ), 2, Px( 16 ), 255, 255, 255, 230 );
	Fill( x - Px( 8 ), y - 1, Px( 16 ), 2, 255, 255, 255, 230 );
	Fill( x - 2, y - 2, 4, 4, 245, 170, 60, 255 );
}
