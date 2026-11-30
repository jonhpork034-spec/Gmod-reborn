// Sandbox spawn menu (Q).
//
// The model list is parsed once from spawnlist.txt into a fixed array; the
// draw routine only touches rows that fit in the viewport. Input is taken
// from HUD_Key_Event (mouse/wheel/escape) and CL_CreateMove freezes the
// player while the menu is open, so no key rebinding is needed.

#include <stdio.h>
#include <string.h>
#include <math.h>

#include "hud.h"
#include "cl_util.h"
#include "keydefs.h"
#include "usercmd.h"
#include "cvardef.h"

extern cvar_t *m_pitch;
extern cvar_t *m_yaw;

// pfnGetMousePos takes a Windows-style tagPOINT; the engine only uses x/y.
struct tagPOINT
{
	int x;
	int y;
};

struct MenuEntry
{
	const char *name;
	const char *id;
};

static const MenuEntry g_NPCs[] =
{
	{ "Headcrab",      "monster_headcrab" },
	{ "Zombie",        "monster_zombie" },
	{ "Barney",        "monster_barney" },
	{ "Scientist",     "monster_scientist" },
	{ "Houndeye",      "monster_houndeye" },
	{ "Bullsquid",     "monster_bullchicken" },
	{ "Alien Slave",   "monster_alien_slave" },
	{ "Alien Grunt",   "monster_alien_grunt" },
	{ "Human Grunt",   "monster_human_grunt" },
	{ "Gargantua",     "monster_gargantua" },
};

static const MenuEntry g_Weapons[] =
{
	{ "Physics Gun",   "weapon_physgun" },
	{ "Crowbar",       "weapon_crowbar" },
	{ "9mm Pistol",    "weapon_9mmhandgun" },
	{ "Python .357",   "weapon_357" },
	{ "MP5 / 9mm AR",  "weapon_9mmAR" },
	{ "Shotgun",       "weapon_shotgun" },
	{ "Crossbow",      "weapon_crossbow" },
	{ "RPG",           "weapon_rpg" },
	{ "Gauss",         "weapon_gauss" },
	{ "Egon",          "weapon_egon" },
	{ "Hivehand",      "weapon_hornetgun" },
	{ "Grenade",       "weapon_handgrenade" },
	{ "Satchel",       "weapon_satchel" },
	{ "Tripmine",      "weapon_tripmine" },
	{ "Snark",         "weapon_squeak" },
};

static const char *g_Tabs[] = { "PROPS", "NPC", "WEAPONS" };

#define NPC_COUNT    ((int)( sizeof( g_NPCs ) / sizeof( g_NPCs[0] )))
#define WEAPON_COUNT ((int)( sizeof( g_Weapons ) / sizeof( g_Weapons[0] )))

static void Trim( char *s )
{
	char *p = s;
	size_t len;

	while( *p == ' ' || *p == '\t' )
		p++;
	if( p != s )
		memmove( s, p, strlen( p ) + 1 );

	len = strlen( s );
	while( len > 0 && ( s[len - 1] == ' ' || s[len - 1] == '\t' ))
		s[--len] = 0;
}

static void DrawText( int x, int y, const char *text, int r, int g, int b )
{
	gEngfuncs.pfnDrawSetTextColor( r / 255.0f, g / 255.0f, b / 255.0f );
	gEngfuncs.pfnDrawConsoleString( x, y, (char *)text );
}

static bool HitRect( const int rect[4], int x, int y )
{
	return x >= rect[0] && x < rect[0] + rect[2] && y >= rect[1] && y < rect[1] + rect[3];
}

// --------------------------------------------------------------- commands
static void Cmd_Toggle( void ) { gHUD.m_SpawnMenu.Toggle( ); }
static void Cmd_Noop( void ) {}
static void Cmd_Undo( void ) { gEngfuncs.pfnServerCmd( "gmod_undo" ); }
static void Cmd_Cleanup( void ) { gEngfuncs.pfnServerCmd( "gmod_cleanup" ); }
static void Cmd_Reload( void ) { gHUD.m_SpawnMenu.Reload( ); }

int CHudSpawnMenu::Init( void )
{
	m_bOpen = false;
	m_bListLoaded = false;
	m_iPropCount = 0;
	m_iTab = TAB_PROPS;
	m_iScroll = 0;
	m_szStatus[0] = 0;
	m_flStatusTime = 0;
	m_flCursorX = m_flCursorY = -1.0f;
	m_PanelX = m_PanelY = m_PanelW = m_PanelH = 0;
	m_ListX = m_ListY = m_ListW = m_ListH = 0;
	m_RowH = 24;
	m_iFlags = HUD_ACTIVE;

	memset( m_TabRect, 0, sizeof( m_TabRect ));
	memset( m_UndoRect, 0, sizeof( m_UndoRect ));
	memset( m_CleanupRect, 0, sizeof( m_CleanupRect ));
	memset( m_CloseRect, 0, sizeof( m_CloseRect ));

	gEngfuncs.pfnAddCommand( "+spawnmenu", Cmd_Toggle );
	gEngfuncs.pfnAddCommand( "-spawnmenu", Cmd_Noop );
	gEngfuncs.pfnAddCommand( "gmod_undo", Cmd_Undo );
	gEngfuncs.pfnAddCommand( "gmod_cleanup", Cmd_Cleanup );
	gEngfuncs.pfnAddCommand( "gmod_reload_spawnlist", Cmd_Reload );

	gHUD.AddHudElem( this );

	return 1;
}

int CHudSpawnMenu::VidInit( void )
{
	if( !m_bListLoaded )
		LoadList( );
	return 1;
}

void CHudSpawnMenu::Reset( void )
{
	Close( );
}

void CHudSpawnMenu::Reload( void )
{
	m_bListLoaded = false;
	LoadList( );
}

// --------------------------------------------------------------- list cache
void CHudSpawnMenu::LoadList( void )
{
	int len = 0;
	byte *data;
	int i = 0;

	m_iPropCount = 0;
	m_bListLoaded = true;

	data = gEngfuncs.COM_LoadFile( "spawnlist.txt", 5, &len );
	if( !data )
	{
		SetStatus( "spawnlist.txt not found" );
		return;
	}

	while( i < len && m_iPropCount < MAX_SPAWN_ITEMS )
	{
		int start = i;
		int n;
		char line[160];
		char *name, *path, *bar;

		while( i < len && data[i] != '\n' && data[i] != '\r' )
			i++;

		n = i - start;
		if( n > 0 )
		{
			if( n > 159 ) n = 159;
			memcpy( line, data + start, n );
			line[n] = 0;
			Trim( line );

			if( line[0] && line[0] != '#' && line[0] != ';' )
			{
				name = line;
				path = line;
				bar = strchr( line, '|' );
				if( bar )
				{
					*bar = 0;
					path = bar + 1;
					Trim( name );
					Trim( path );
				}

				if( strncmp( path, "models/", 7 ) == 0 && strstr( path, ".mdl" ) && !strstr( path, ".." ))
				{
					Item *item = &m_Props[m_iPropCount];

					if( name[0] )
						strncpy( item->name, name, sizeof( item->name ) - 1 );
					else
						strncpy( item->name, path, sizeof( item->name ) - 1 );
					item->name[sizeof( item->name ) - 1] = 0;

					strncpy( item->path, path, sizeof( item->path ) - 1 );
					item->path[sizeof( item->path ) - 1] = 0;

					m_iPropCount++;
				}
			}
		}

		while( i < len && ( data[i] == '\n' || data[i] == '\r' ))
			i++;
	}

	gEngfuncs.COM_FreeFile( data );

	SetStatus( "spawnlist loaded: props" );
}

int CHudSpawnMenu::GetCount( void ) const
{
	switch( m_iTab )
	{
	case TAB_PROPS:   return m_iPropCount;
	case TAB_NPC:     return NPC_COUNT;
	case TAB_WEAPONS: return WEAPON_COUNT;
	}
	return 0;
}

const char *CHudSpawnMenu::GetName( int index ) const
{
	if( index < 0 )
		return "";

	switch( m_iTab )
	{
	case TAB_PROPS:   return index < m_iPropCount ? m_Props[index].name : "";
	case TAB_NPC:     return index < NPC_COUNT ? g_NPCs[index].name : "";
	case TAB_WEAPONS: return index < WEAPON_COUNT ? g_Weapons[index].name : "";
	}
	return "";
}

const char *CHudSpawnMenu::GetPath( int index ) const
{
	if( index < 0 )
		return "";

	switch( m_iTab )
	{
	case TAB_PROPS:   return index < m_iPropCount ? m_Props[index].path : "";
	case TAB_NPC:     return index < NPC_COUNT ? g_NPCs[index].id : "";
	case TAB_WEAPONS: return index < WEAPON_COUNT ? g_Weapons[index].id : "";
	}
	return "";
}

// --------------------------------------------------------------- state
void CHudSpawnMenu::Open( void )
{
	if( m_bOpen )
		return;

	m_bOpen = true;
	m_iTab = TAB_PROPS;
	m_iScroll = 0;
	m_flCursorX = ScreenWidth * 0.5f;
	m_flCursorY = ScreenHeight * 0.5f;
	gEngfuncs.GetViewAngles( m_flOpenAngles );
	SetStatus( "Q/Esc close, mouse click spawn, wheel scroll" );
}

void CHudSpawnMenu::Close( void )
{
	m_bOpen = false;
}

void CHudSpawnMenu::SetStatus( const char *text )
{
	if( !text )
		return;
	strncpy( m_szStatus, text, sizeof( m_szStatus ) - 1 );
	m_szStatus[sizeof( m_szStatus ) - 1] = 0;
	m_flStatusTime = gEngfuncs.GetClientTime( ) + 3.0f;
}

void CHudSpawnMenu::Scroll( int delta )
{
	int count = GetCount( );
	int visible = m_RowH > 0 ? ( m_ListH / m_RowH ) : 8;
	int maxScroll;

	if( visible < 1 )
		visible = 1;
	maxScroll = count - visible;
	if( maxScroll < 0 )
		maxScroll = 0;

	m_iScroll += delta;
	if( m_iScroll < 0 )
		m_iScroll = 0;
	if( m_iScroll > maxScroll )
		m_iScroll = maxScroll;
}

void CHudSpawnMenu::SpawnItem( int index )
{
	char cmd[128];
	char status[96];

	if( index < 0 || index >= GetCount( ))
		return;

	const char *id = GetPath( index );
	if( !id || !id[0] )
		return;

	if( m_iTab == TAB_PROPS )
		snprintf( cmd, sizeof( cmd ), "gmod_spawn %s", id );
	else if( m_iTab == TAB_NPC )
		snprintf( cmd, sizeof( cmd ), "gmod_spawn_npc %s", id );
	else
		snprintf( cmd, sizeof( cmd ), "gmod_give %s", id );

	gEngfuncs.pfnServerCmd( cmd );

	snprintf( status, sizeof( status ), "Spawn: %s", GetName( index ));
	SetStatus( status );
}

// --------------------------------------------------------------- input
bool CHudSpawnMenu::HandleKey( int down, int keynum, const char *binding )
{
	if( !m_bOpen )
		return false;

	(void)binding;

	switch( keynum )
	{
	case K_ESCAPE:
		if( down )
			Close( );
		return true;

	case K_MOUSE1:
		if( down )
			OnClick((int)m_flCursorX, (int)m_flCursorY );
		return true;

	case K_MWHEELUP:
		if( down )
			Scroll( -3 );
		return true;

	case K_MWHEELDOWN:
		if( down )
			Scroll( 3 );
		return true;

	case '1':
		if( down ) { m_iTab = TAB_PROPS; m_iScroll = 0; }
		return true;

	case '2':
		if( down ) { m_iTab = TAB_NPC; m_iScroll = 0; }
		return true;

	case '3':
		if( down ) { m_iTab = TAB_WEAPONS; m_iScroll = 0; }
		return true;

	case K_LEFTARROW:
		if( down ) m_flCursorX -= 40.0f;
		break;
	case K_RIGHTARROW:
		if( down ) m_flCursorX += 40.0f;
		break;
	case K_UPARROW:
		if( down ) m_flCursorY -= 40.0f;
		break;
	case K_DOWNARROW:
		if( down ) m_flCursorY += 40.0f;
		break;
	case K_ENTER:
	case K_KP_ENTER:
		if( down )
			OnClick((int)m_flCursorX, (int)m_flCursorY );
		return true;
	}

	if( keynum == K_LEFTARROW || keynum == K_RIGHTARROW ||
	    keynum == K_UPARROW || keynum == K_DOWNARROW )
	{
		if( m_flCursorX < 0.0f ) m_flCursorX = 0.0f;
		if( m_flCursorY < 0.0f ) m_flCursorY = 0.0f;
		if( m_flCursorX > ScreenWidth - 1 ) m_flCursorX = ScreenWidth - 1;
		if( m_flCursorY > ScreenHeight - 1 ) m_flCursorY = ScreenHeight - 1;
		return true;
	}

	return false;
}

void CHudSpawnMenu::BlockInput( struct usercmd_s *cmd )
{
	float cur[3];

	if( !m_bOpen || !cmd )
		return;

	// The engine captures the mouse and feeds it into the view angles. Use
	// that delta to drive a virtual cursor, then snap the view back.
	gEngfuncs.GetViewAngles( cur );

	// Engine input (xash3d input.c):
	//   yaw   -= m_yaw   * mouse_x
	//   pitch += m_pitch * mouse_y
	// Recover raw mouse units by dividing by the cvars, so the cursor always
	// follows the physical mouse: right -> right, down -> down. Dividing by
	// m_pitch also keeps the Y axis correct when the player inverted the mouse.
	float yawScale = ( m_yaw && fabsf( m_yaw->value ) > 0.0001f ) ? m_yaw->value : 0.022f;
	float pitchScale = ( m_pitch && fabsf( m_pitch->value ) > 0.0001f ) ? m_pitch->value : 0.022f;

	float dyaw = cur[1] - m_flOpenAngles[1];
	if( dyaw > 180.0f ) dyaw -= 360.0f;
	if( dyaw < -180.0f ) dyaw += 360.0f;

	float dpitch = cur[0] - m_flOpenAngles[0];
	if( dpitch > 180.0f ) dpitch -= 360.0f;
	if( dpitch < -180.0f ) dpitch += 360.0f;

	// 0.65 px per raw mouse unit at the default 0.022 scale.
	m_flCursorX += ( -dyaw / yawScale ) * 0.65f;
	m_flCursorY += ( dpitch / pitchScale ) * 0.65f;

	if( m_flCursorX < 0.0f ) m_flCursorX = 0.0f;
	if( m_flCursorY < 0.0f ) m_flCursorY = 0.0f;
	if( m_flCursorX > ScreenWidth - 1 ) m_flCursorX = ScreenWidth - 1;
	if( m_flCursorY > ScreenHeight - 1 ) m_flCursorY = ScreenHeight - 1;

	gEngfuncs.SetViewAngles( m_flOpenAngles );
	cmd->viewangles[0] = m_flOpenAngles[0];
	cmd->viewangles[1] = m_flOpenAngles[1];
	cmd->viewangles[2] = m_flOpenAngles[2];
	cmd->forwardmove = 0;
	cmd->sidemove = 0;
	cmd->upmove = 0;
	cmd->buttons = 0;
	cmd->impulse = 0;
	cmd->weaponselect = 0;
}

void CHudSpawnMenu::OnClick( int mx, int my )
{
	int visible;
	int index;

	for( int i = 0; i < TAB_COUNT; i++ )
	{
		if( HitRect( m_TabRect[i], mx, my ))
		{
			m_iTab = i;
			m_iScroll = 0;
			return;
		}
	}

	if( HitRect( m_UndoRect, mx, my ))
	{
		gEngfuncs.pfnServerCmd( "gmod_undo" );
		SetStatus( "Undo" );
		return;
	}

	if( HitRect( m_CleanupRect, mx, my ))
	{
		gEngfuncs.pfnServerCmd( "gmod_cleanup" );
		SetStatus( "Cleanup" );
		return;
	}

	if( HitRect( m_CloseRect, mx, my ))
	{
		Close( );
		return;
	}

	if( m_RowH <= 0 || m_ListW <= 0 || m_ListH <= 0 )
		return;

	visible = m_ListH / m_RowH;
	if( visible < 1 )
		visible = 1;

	if( mx >= m_ListX && mx < m_ListX + m_ListW &&
	    my >= m_ListY && my < m_ListY + visible * m_RowH )
	{
		index = m_iScroll + ( my - m_ListY ) / m_RowH;
		if( index >= 0 && index < GetCount( ))
			SpawnItem( index );
	}
}

// --------------------------------------------------------------- drawing
int CHudSpawnMenu::Draw( float flTime )
{
	int sw, sh, pw, ph, px, py;
	int tabW, tabY, tabH;
	int listX, listY, listW, listH;
	int visible, count, maxScroll;
	int shown, btnY, btnH;
	struct tagPOINT pt;

	if( !m_bOpen )
		return 1;

	if( gHUD.m_fPlayerDead || gHUD.m_Health.m_iHealth <= 0 ||
	    ( gHUD.m_iHideHUDDisplay & HIDEHUD_ALL ))
	{
		Close( );
		return 1;
	}

	sw = ScreenWidth;
	sh = ScreenHeight;
	pw = Q_min( 640, sw - 80 );
	if( pw < 360 )
		pw = 360;
	ph = sh - 120;
	if( ph < 260 )
		ph = 260;
	px = ( sw - pw ) / 2;
	py = 60;

	m_PanelX = px;
	m_PanelY = py;
	m_PanelW = pw;
	m_PanelH = ph;

	// dim the world a little and draw the panel
	gEngfuncs.pfnFillRGBABlend( 0, 0, sw, sh, 0, 0, 0, 120 );
	gEngfuncs.pfnFillRGBABlend( px, py, pw, ph, 12, 14, 18, 235 );
	FillRGBA( px, py, pw, 2, 245, 170, 60, 255 );
	FillRGBA( px, py + ph - 2, pw, 2, 60, 66, 80, 255 );
	FillRGBA( px, py, 2, ph, 60, 66, 80, 255 );
	FillRGBA( px + pw - 2, py, 2, ph, 60, 66, 80, 255 );

	DrawText( px + 14, py + 10, "SPAWN MENU", 245, 200, 120 );
	DrawText( px + pw - 170, py + 10, "Q / ESC to close", 150, 160, 175 );

	// tabs
	tabW = Q_min( 140, ( pw - 28 ) / 3 );
	tabY = py + 34;
	tabH = 28;
	for( int i = 0; i < TAB_COUNT; i++ )
	{
		int tx = px + 14 + i * ( tabW + 6 );
		bool active = ( i == m_iTab );

		m_TabRect[i][0] = tx;
		m_TabRect[i][1] = tabY;
		m_TabRect[i][2] = tabW;
		m_TabRect[i][3] = tabH;

		gEngfuncs.pfnFillRGBABlend( tx, tabY, tabW, tabH,
			active ? 40 : 20, active ? 44 : 24, active ? 54 : 30, 230 );
		if( active )
			FillRGBA( tx, tabY + tabH - 3, tabW, 3, 245, 170, 60, 255 );
		DrawText( tx + 10, tabY + 6, g_Tabs[i],
			active ? 255 : 170, active ? 220 : 180, active ? 150 : 190 );
	}

	// list geometry
	listX = px + 14;
	listY = tabY + tabH + 10;
	listW = pw - 28;
	listH = ph - ( listY - py ) - 76;
	m_ListX = listX;
	m_ListY = listY;
	m_ListW = listW;
	m_ListH = listH;
	m_RowH = 24;

	visible = listH / m_RowH;
	if( visible < 1 )
		visible = 1;

	count = GetCount( );
	maxScroll = count - visible;
	if( maxScroll < 0 )
		maxScroll = 0;
	if( m_iScroll > maxScroll )
		m_iScroll = maxScroll;
	if( m_iScroll < 0 )
		m_iScroll = 0;

	// scrollbar
	gEngfuncs.pfnFillRGBABlend( listX + listW - 8, listY, 6, listH, 30, 34, 42, 220 );
	if( count > visible )
	{
		int thumbH = Q_max( 16, listH * visible / count );
		int thumbY = listY + ( listH - thumbH ) * m_iScroll / Q_max( 1, maxScroll );
		FillRGBA( listX + listW - 8, thumbY, 6, thumbH, 180, 140, 70, 230 );
	}

	// hover row
	pt.x = (int)m_flCursorX;
	pt.y = (int)m_flCursorY;
	int hover = -1;
	if( pt.x >= listX && pt.x < listX + listW &&
	    pt.y >= listY && pt.y < listY + visible * m_RowH )
	{
		hover = m_iScroll + ( pt.y - listY ) / m_RowH;
		if( hover >= count )
			hover = -1;
	}

	// only visible rows
	shown = Q_min( visible, count - m_iScroll );
	if( shown < 0 )
		shown = 0;
	for( int i = 0; i < shown; i++ )
	{
		int index = m_iScroll + i;
		int ry = listY + i * m_RowH;

		if( index == hover )
			gEngfuncs.pfnFillRGBABlend( listX, ry, listW - 12, m_RowH - 2, 50, 56, 68, 230 );
		else if( i & 1 )
			gEngfuncs.pfnFillRGBABlend( listX, ry, listW - 12, m_RowH - 2, 18, 20, 26, 180 );

		DrawText( listX + 10, ry + 5, GetName( index ), 220, 225, 235 );
	}

	if( count == 0 )
		DrawText( listX + 10, listY + 8, "empty list (gmod_reload_spawnlist)", 200, 120, 120 );

	// buttons
	btnY = py + ph - 44;
	btnH = 30;

	m_UndoRect[0] = px + 14;    m_UndoRect[1] = btnY; m_UndoRect[2] = 140; m_UndoRect[3] = btnH;
	m_CleanupRect[0] = px + 164; m_CleanupRect[1] = btnY; m_CleanupRect[2] = 140; m_CleanupRect[3] = btnH;
	m_CloseRect[0] = px + pw - 14 - 120; m_CloseRect[1] = btnY; m_CloseRect[2] = 120; m_CloseRect[3] = btnH;

	const int rects[3][4] =
	{
		{ m_UndoRect[0], m_UndoRect[1], m_UndoRect[2], m_UndoRect[3] },
		{ m_CleanupRect[0], m_CleanupRect[1], m_CleanupRect[2], m_CleanupRect[3] },
		{ m_CloseRect[0], m_CloseRect[1], m_CloseRect[2], m_CloseRect[3] },
	};
	const char *labels[3] = { "UNDO (Z)", "CLEANUP", "CLOSE" };

	for( int i = 0; i < 3; i++ )
	{
		bool over = HitRect( rects[i], pt.x, pt.y );
		gEngfuncs.pfnFillRGBABlend( rects[i][0], rects[i][1], rects[i][2], rects[i][3],
			over ? 60 : 30, over ? 66 : 34, over ? 80 : 42, 240 );
		DrawText( rects[i][0] + 10, rects[i][1] + 8, labels[i],
			over ? 255 : 210, over ? 220 : 190, over ? 150 : 170 );
	}

	// status line
	if( m_szStatus[0] && m_flStatusTime > flTime )
		DrawText( px + 14, py + ph - 70, m_szStatus, 190, 200, 215 );

	// custom cursor
	FillRGBA( pt.x - 1, pt.y - 8, 2, 16, 255, 255, 255, 230 );
	FillRGBA( pt.x - 8, pt.y - 1, 16, 2, 255, 255, 255, 230 );
	FillRGBA( pt.x - 2, pt.y - 2, 4, 4, 245, 170, 60, 255 );

	return 1;
}
