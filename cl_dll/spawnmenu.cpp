// Sandbox spawn menu (Q).
//
// The model list is parsed once from spawnlist.txt into a fixed array; the
// draw routine only touches rows that fit in the viewport. Input is taken
// from HUD_Key_Event (mouse/wheel/escape) and CL_CreateMove freezes the
// player while the menu is open, so no key rebinding is needed.
//
// Widgets live in cl_dll/ui/ and scale from the screen resolution.

#include "sandbox_lua_cl.h"
#include <stdio.h>
#include <string.h>
#include <math.h>
#include <ctype.h>

#include "hud.h"
#include "cl_util.h"
#include "keydefs.h"
#include "usercmd.h"
#include "cvardef.h"
#include "ui/ui_context.h"
#include "ui/ui_panel.h"
#include "ui/ui_list.h"
#include "ui/ui_button.h"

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

static const char *g_Tabs[] = { "PROPS", "NPC", "WEAPONS", "TOOLS" };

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

static bool ContainsI( const char *haystack, const char *needle )
{
	if( !haystack || !needle || !needle[0] )
		return true;

	size_t nlen = strlen( needle );
	for( const char *p = haystack; *p; p++ )
	{
		size_t i = 0;
		for( ; i < nlen; i++ )
		{
			if( !p[i] || tolower( (unsigned char)p[i] ) != tolower( (unsigned char)needle[i] ) )
				break;
		}
		if( i == nlen )
			return true;
	}
	return false;
}

static void MakeCategory( const char *path, char *out, size_t outSize )
{
	const char *p;
	const char *slash;
	size_t n = 0;

	out[0] = 0;
	if( !path )
		return;

	p = path;
	if( !strncmp( p, "models/", 7 ))
		p += 7;

	slash = strchr( p, '/' );
	if( !slash )
	{
		strncpy( out, "MODELS", outSize - 1 );
		out[outSize - 1] = 0;
		return;
	}

	n = (size_t)( slash - p );
	if( n >= outSize )
		n = outSize - 1;
	for( size_t i = 0; i < n; i++ )
		out[i] = (char)toupper( (unsigned char)p[i] );
	out[n] = 0;
}

static const char *SpawnListText( void *user, int index )
{
	return ((CHudSpawnMenu *)user)->DisplayName( index );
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
	m_bRawLook = false;
	m_bListLoaded = false;
	m_iPropCount = 0;
	m_iTab = TAB_PROPS;
	m_iScroll = 0;
	m_szStatus[0] = 0;
	m_flStatusTime = 0;
	m_flCursorX = m_flCursorY = -1.0f;
	m_szSearch[0] = 0;
	m_bSearchFocus = true;
	m_iCategory = 0;
	m_iCategoryCount = 0;
	m_iFilteredCount = 0;
	m_List.rowHeight = 24;
	m_iFlags = HUD_ACTIVE;

	memset( m_TabButtons, 0, sizeof( m_TabButtons ));
	memset( m_CategoryButtons, 0, sizeof( m_CategoryButtons ));
	memset( &m_UndoButton, 0, sizeof( m_UndoButton ));
	memset( &m_CleanupButton, 0, sizeof( m_CleanupButton ));
	memset( &m_CloseButton, 0, sizeof( m_CloseButton ));

	gEngfuncs.pfnAddCommand( "+spawnmenu", Cmd_Toggle );
	gEngfuncs.pfnAddCommand( "-spawnmenu", Cmd_Noop );
	gEngfuncs.pfnAddCommand( "+menu", Cmd_Toggle );
	gEngfuncs.pfnAddCommand( "-menu", Cmd_Noop );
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
		BuildCategories( );
		RebuildFilter( );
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
					MakeCategory( item->path, item->category, sizeof( item->category ));

					m_iPropCount++;
				}
			}
		}

		while( i < len && ( data[i] == '\n' || data[i] == '\r' ))
			i++;
	}

	gEngfuncs.COM_FreeFile( data );

	BuildCategories( );
	RebuildFilter( );
	SetStatus( "spawnlist loaded" );
}

int CHudSpawnMenu::GetRawCount( void ) const
{
	switch( m_iTab )
	{
	case TAB_PROPS:   return m_iPropCount;
	case TAB_NPC:     return NPC_COUNT;
	case TAB_WEAPONS: return WEAPON_COUNT;
	case TAB_TOOLS:   return 0;
	}
	return 0;
}

const char *CHudSpawnMenu::GetRawName( int index ) const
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

const char *CHudSpawnMenu::GetRawPath( int index ) const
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

const char *CHudSpawnMenu::GetRawCategory( int index ) const
{
	switch( m_iTab )
	{
	case TAB_PROPS:   return index >= 0 && index < m_iPropCount ? m_Props[index].category : "";
	case TAB_NPC:     return "NPC";
	case TAB_WEAPONS: return "WEAPONS";
	case TAB_TOOLS:   return "TOOLS";
	}
	return "";
}

void CHudSpawnMenu::BuildCategories( void )
{
	m_iCategoryCount = 0;
	strcpy( m_Categories[m_iCategoryCount++], "ALL" );

	if( m_iTab != TAB_PROPS )
	{
		if( m_iCategory >= m_iCategoryCount )
			m_iCategory = 0;
		return;
	}

	for( int i = 0; i < m_iPropCount && m_iCategoryCount < MAX_CATEGORIES; i++ )
	{
		const char *cat = m_Props[i].category;
		bool found = false;

		if( !cat[0] )
			continue;
		for( int j = 1; j < m_iCategoryCount; j++ )
		{
			if( !strcmp( m_Categories[j], cat ))
			{
				found = true;
				break;
			}
		}
		if( !found )
			strncpy( m_Categories[m_iCategoryCount++], cat, sizeof( m_Categories[0] ) - 1 );
	}

	if( m_iCategory >= m_iCategoryCount )
		m_iCategory = 0;
}

bool CHudSpawnMenu::MatchesFilter( int rawIndex ) const
{
	if( rawIndex < 0 || rawIndex >= GetRawCount( ))
		return false;

	if( m_iCategory > 0 && m_iCategory < m_iCategoryCount )
	{
		if( strcmp( GetRawCategory( rawIndex ), m_Categories[m_iCategory] ) != 0 )
			return false;
	}

	if( m_szSearch[0] )
	{
		if( !ContainsI( GetRawName( rawIndex ), m_szSearch ) &&
		    !ContainsI( GetRawPath( rawIndex ), m_szSearch ))
			return false;
	}

	return true;
}

void CHudSpawnMenu::RebuildFilter( void )
{
	m_iFilteredCount = 0;

	for( int i = 0; i < GetRawCount( ) && m_iFilteredCount < MAX_SPAWN_ITEMS; i++ )
	{
		if( MatchesFilter( i ))
			m_Filtered[m_iFilteredCount++] = i;
	}

	m_iScroll = 0;
}

void CHudSpawnMenu::SetTab( int tab )
{
	if( tab < 0 || tab >= TAB_COUNT )
		return;

	m_iTab = tab;
	m_iCategory = 0;
	m_iScroll = 0;
	m_bSearchFocus = true;
	BuildCategories( );
	RebuildFilter( );
}

void CHudSpawnMenu::AppendSearch( int ch )
{
	size_t len = strlen( m_szSearch );

	if( len + 1 >= sizeof( m_szSearch ))
		return;

	m_szSearch[len] = (char)ch;
	m_szSearch[len + 1] = 0;
	m_bSearchFocus = true;
	RebuildFilter( );
}

void CHudSpawnMenu::BackspaceSearch( void )
{
	size_t len = strlen( m_szSearch );

	if( len > 0 )
	{
		m_szSearch[len - 1] = 0;
		RebuildFilter( );
	}
}

// --------------------------------------------------------------- state
void CHudSpawnMenu::Open( void )
{
	if( m_bOpen )
		return;

	m_bOpen = true;
	m_bRawLook = false;
	SBox_LuaCl_GuiSpawnMenu( true );
	m_List.scroll = 0;
	m_flCursorX = ScreenWidth * 0.5f;
	m_flCursorY = ScreenHeight * 0.5f;
	gEngfuncs.GetViewAngles( m_flOpenAngles );
	SetTab( TAB_PROPS );
	SetStatus( "Type to search, Q/Esc close, click to spawn" );
}

void CHudSpawnMenu::Close( void )
{
	bool wasOpen = m_bOpen;

	m_bOpen = false;
	m_bSearchFocus = false;

	if( wasOpen )
		SBox_LuaCl_GuiSpawnMenu( false );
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
	int maxScroll = m_List.MaxScroll( count );

	m_iScroll += delta;
	if( m_iScroll < 0 )
		m_iScroll = 0;
	if( m_iScroll > maxScroll )
		m_iScroll = maxScroll;
	m_List.scroll = m_iScroll;
}

int CHudSpawnMenu::GetCount( void ) const
{
	return m_iFilteredCount;
}

const char *CHudSpawnMenu::GetName( int index ) const
{
	if( index < 0 || index >= m_iFilteredCount )
		return "";
	return GetRawName( m_Filtered[index] );
}

const char *CHudSpawnMenu::GetPath( int index ) const
{
	if( index < 0 || index >= m_iFilteredCount )
		return "";
	return GetRawPath( m_Filtered[index] );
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
	else if( m_iTab == TAB_WEAPONS )
		snprintf( cmd, sizeof( cmd ), "gmod_give %s", id );
	else
		return;

	gEngfuncs.pfnServerCmd( cmd );

	snprintf( status, sizeof( status ), "Spawn: %s", GetName( index ));
	SetStatus( status );
}

// --------------------------------------------------------------- input
bool CHudSpawnMenu::HandleKey( int down, int keynum, const char *binding )
{
	if( !m_bOpen )
		return false;

	if( down && binding && strstr( binding, "spawnmenu" ))
	{
		Close( );
		return true;
	}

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

	case K_TAB:
		if( down )
			SetTab(( m_iTab + 1 ) % TAB_COUNT );
		return true;

	case K_BACKSPACE:
		if( down )
			BackspaceSearch( );
		return true;

	case K_ENTER:
	case K_KP_ENTER:
		if( down && GetCount( ) > 0 )
			SpawnItem( 0 );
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
	}

	// Digits switch tabs while the search box is empty; otherwise they are text.
	if( down && !m_szSearch[0] && keynum >= '1' && keynum <= '4' )
	{
		SetTab( keynum - '1' );
		return true;
	}

	if( down && keynum >= 32 && keynum < 127 )
	{
		AppendSearch( keynum );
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

void CHudSpawnMenu::OnRawLook( float relyaw, float relpitch )
{
	if( !m_bOpen )
		return;

	// IN_ClientLookEvent receives yaw/pitch already multiplied by m_yaw /
	// m_pitch, but before sensitivity and acceleration are applied. Recover
	// mouse counts so the cursor is independent of both.
	float yawScale = ( m_yaw && fabsf( m_yaw->value ) > 0.0001f ) ? m_yaw->value : 0.022f;
	float pitchScale = ( m_pitch && fabsf( m_pitch->value ) > 0.0001f ) ? m_pitch->value : 0.022f;

	float scale = ScreenHeight / 1080.0f;
	if( scale < 0.65f ) scale = 0.65f;
	if( scale > 2.0f ) scale = 2.0f;

	m_flCursorX += ( -relyaw / yawScale ) * scale;
	m_flCursorY += ( relpitch / pitchScale ) * scale;

	if( m_flCursorX < 0.0f ) m_flCursorX = 0.0f;
	if( m_flCursorY < 0.0f ) m_flCursorY = 0.0f;
	if( m_flCursorX > ScreenWidth - 1 ) m_flCursorX = ScreenWidth - 1;
	if( m_flCursorY > ScreenHeight - 1 ) m_flCursorY = ScreenHeight - 1;

	m_bRawLook = true;
}

void CHudSpawnMenu::BlockInput( struct usercmd_s *cmd )
{
	float cur[3];

	if( !m_bOpen || !cmd )
		return;

	if( !m_bRawLook )
	{
		// Fallback for backends that don't deliver IN_ClientLookEvent.
		// Xash3D FWGS uses the raw path above.
		gEngfuncs.GetViewAngles( cur );

		float yawScale = ( m_yaw && fabsf( m_yaw->value ) > 0.0001f ) ? m_yaw->value : 0.022f;
		float pitchScale = ( m_pitch && fabsf( m_pitch->value ) > 0.0001f ) ? m_pitch->value : 0.022f;

		float dyaw = cur[1] - m_flOpenAngles[1];
		if( dyaw > 180.0f ) dyaw -= 360.0f;
		if( dyaw < -180.0f ) dyaw += 360.0f;

		float dpitch = cur[0] - m_flOpenAngles[0];
		if( dpitch > 180.0f ) dpitch -= 360.0f;
		if( dpitch < -180.0f ) dpitch += 360.0f;

		m_flCursorX += ( -dyaw / yawScale ) * 0.65f;
		m_flCursorY += ( dpitch / pitchScale ) * 0.65f;

		if( m_flCursorX < 0.0f ) m_flCursorX = 0.0f;
		if( m_flCursorY < 0.0f ) m_flCursorY = 0.0f;
		if( m_flCursorX > ScreenWidth - 1 ) m_flCursorX = ScreenWidth - 1;
		if( m_flCursorY > ScreenHeight - 1 ) m_flCursorY = ScreenHeight - 1;
	}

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
	for( int i = 0; i < TAB_COUNT; i++ )
	{
		if( m_TabButtons[i].Contains( mx, my ))
		{
			SetTab( i );
			return;
		}
	}

	for( int i = 0; i < m_iCategoryCount; i++ )
	{
		if( m_CategoryButtons[i].Contains( mx, my ))
		{
			m_iCategory = i;
			RebuildFilter( );
			return;
		}
	}

	if( m_SearchRect.Contains( mx, my ))
	{
		m_bSearchFocus = true;
		return;
	}

	if( m_UndoButton.Contains( mx, my ))
	{
		gEngfuncs.pfnServerCmd( "gmod_undo" );
		SetStatus( "Undo" );
		return;
	}

	if( m_CleanupButton.Contains( mx, my ))
	{
		gEngfuncs.pfnServerCmd( "gmod_cleanup" );
		SetStatus( "Cleanup" );
		return;
	}

	if( m_CloseButton.Contains( mx, my ))
	{
		Close( );
		return;
	}

	int index = m_List.IndexAt( mx, my, GetCount( ));
	if( index >= 0 )
		SpawnItem( index );
}

// --------------------------------------------------------------- drawing
int CHudSpawnMenu::Draw( float flTime )
{
	if( !m_bOpen )
		return 1;

	if( gHUD.m_fPlayerDead || gHUD.m_Health.m_iHealth <= 0 ||
	    ( gHUD.m_iHideHUDDisplay & HIDEHUD_ALL ))
	{
		Close( );
		return 1;
	}

	gUi.Update( );

	int sw = gUi.Width( );
	int sh = gUi.Height( );
	int pw = Q_min( gUi.Px( 640 ), sw - gUi.Px( 80 ));
	int ph = sh - gUi.Px( 120 );
	if( pw < gUi.Px( 360 )) pw = gUi.Px( 360 );
	if( ph < gUi.Px( 260 )) ph = gUi.Px( 260 );
	int px = ( sw - pw ) / 2;
	int py = gUi.Px( 60 );

	m_Panel.rect.x = px;
	m_Panel.rect.y = py;
	m_Panel.rect.w = pw;
	m_Panel.rect.h = ph;
	m_Panel.title = "SPAWN MENU";

	gUi.Dim( 120 );
	m_Panel.Draw( gUi );

	const char *hint = "Q / ESC close";
	gUi.Text( px + pw - gUi.Px( 14 ) - gUi.TextWidth( hint ), py + gUi.Px( 10 ), hint, 150, 160, 175 );

	// search box
	m_SearchRect.x = px + gUi.Px( 14 );
	m_SearchRect.y = py + gUi.Px( 34 );
	m_SearchRect.w = pw - gUi.Px( 28 );
	m_SearchRect.h = gUi.Px( 28 );
	gUi.Fill( m_SearchRect, 24, 28, 36, 230 );
	if( m_bSearchFocus )
		gUi.Fill( m_SearchRect.x, m_SearchRect.y + m_SearchRect.h - gUi.Px( 2 ), m_SearchRect.w, gUi.Px( 2 ), 245, 170, 60, 220 );

	gUi.Text( m_SearchRect.x + gUi.Px( 10 ), m_SearchRect.y + gUi.Px( 7 ), "SEARCH", 150, 165, 185 );
	int searchTextX = m_SearchRect.x + gUi.Px( 10 ) + gUi.TextWidth( "SEARCH" ) + gUi.Px( 10 );
	if( m_szSearch[0] )
	{
		gUi.Text( searchTextX, m_SearchRect.y + gUi.Px( 7 ), m_szSearch, 235, 235, 235 );
		if( m_bSearchFocus && ((int)( flTime * 2.0f ) & 1 ))
			gUi.Fill( searchTextX + gUi.TextWidth( m_szSearch ) + 1, m_SearchRect.y + gUi.Px( 6 ), 2, m_SearchRect.h - gUi.Px( 12 ), 245, 170, 60, 255 );
	}
	else
	{
		gUi.Text( searchTextX, m_SearchRect.y + gUi.Px( 7 ), "type name / model path...", 120, 128, 140 );
	}

	// tabs
	int tabY = m_SearchRect.y + m_SearchRect.h + gUi.Px( 8 );
	int tabH = gUi.Px( 28 );
	int tabW = ( pw - gUi.Px( 28 ) - gUi.Px( 6 ) * ( TAB_COUNT - 1 )) / TAB_COUNT;
	for( int i = 0; i < TAB_COUNT; i++ )
	{
		m_TabButtons[i].rect.x = px + gUi.Px( 14 ) + i * ( tabW + gUi.Px( 6 ));
		m_TabButtons[i].rect.y = tabY;
		m_TabButtons[i].rect.w = tabW;
		m_TabButtons[i].rect.h = tabH;
		m_TabButtons[i].label = g_Tabs[i];
		m_TabButtons[i].active = ( i == m_iTab );
		m_TabButtons[i].Draw( gUi, m_TabButtons[i].Contains((int)m_flCursorX, (int)m_flCursorY ));
	}

	// categories
	int catY = tabY + tabH + gUi.Px( 6 );
	int catX = px + gUi.Px( 14 );
	int catH = gUi.Px( 24 );
	for( int i = 0; i < m_iCategoryCount && i < MAX_CATEGORIES; i++ )
	{
		int cw = gUi.TextWidth( m_Categories[i] ) + gUi.Px( 20 );
		if( catX + cw > px + pw - gUi.Px( 14 ))
			break;
		m_CategoryButtons[i].rect.x = catX;
		m_CategoryButtons[i].rect.y = catY;
		m_CategoryButtons[i].rect.w = cw;
		m_CategoryButtons[i].rect.h = catH;
		m_CategoryButtons[i].label = m_Categories[i];
		m_CategoryButtons[i].active = ( i == m_iCategory );
		m_CategoryButtons[i].Draw( gUi, m_CategoryButtons[i].Contains((int)m_flCursorX, (int)m_flCursorY ));
		catX += cw + gUi.Px( 6 );
	}

	// list
	int listX = px + gUi.Px( 14 );
	int listY = catY + catH + gUi.Px( 8 );
	int listW = pw - gUi.Px( 28 );
	int listH = py + ph - gUi.Px( 52 ) - listY;
	if( listH < gUi.Px( 24 ))
		listH = gUi.Px( 24 );

	m_List.rect.x = listX;
	m_List.rect.y = listY;
	m_List.rect.w = listW;
	m_List.rect.h = listH;
	m_List.rowHeight = gUi.Px( 24 );
	m_List.scroll = m_iScroll;
	m_List.Draw( gUi, GetCount( ), SpawnListText, this, (int)m_flCursorX, (int)m_flCursorY );

	if( GetCount( ) == 0 )
	{
		const char *empty;
		if( m_iTab == TAB_TOOLS )
			empty = "TOOLGUN — reserved for Stage 3";
		else if( m_szSearch[0] )
			empty = "no matches";
		else
			empty = "empty list (gmod_reload_spawnlist)";
		gUi.Text( listX + gUi.Px( 10 ), listY + gUi.Px( 8 ), empty, 200, 120, 120 );
	}

	// buttons
	int btnY = py + ph - gUi.Px( 40 );
	int btnH = gUi.Px( 28 );
	m_UndoButton.rect.x = px + gUi.Px( 14 );
	m_UndoButton.rect.y = btnY;
	m_UndoButton.rect.w = gUi.Px( 140 );
	m_UndoButton.rect.h = btnH;
	m_UndoButton.label = "UNDO (Z)";
	m_UndoButton.active = false;
	m_UndoButton.Draw( gUi, m_UndoButton.Contains((int)m_flCursorX, (int)m_flCursorY ));

	m_CleanupButton.rect.x = px + gUi.Px( 164 );
	m_CleanupButton.rect.y = btnY;
	m_CleanupButton.rect.w = gUi.Px( 140 );
	m_CleanupButton.rect.h = btnH;
	m_CleanupButton.label = "CLEANUP";
	m_CleanupButton.active = false;
	m_CleanupButton.Draw( gUi, m_CleanupButton.Contains((int)m_flCursorX, (int)m_flCursorY ));

	m_CloseButton.rect.x = px + pw - gUi.Px( 14 ) - gUi.Px( 120 );
	m_CloseButton.rect.y = btnY;
	m_CloseButton.rect.w = gUi.Px( 120 );
	m_CloseButton.rect.h = btnH;
	m_CloseButton.label = "CLOSE";
	m_CloseButton.active = false;
	m_CloseButton.Draw( gUi, m_CloseButton.Contains((int)m_flCursorX, (int)m_flCursorY ));

	// status line
	if( m_szStatus[0] && m_flStatusTime > flTime )
		gUi.Text( px + gUi.Px( 14 ), py + ph - gUi.Px( 66 ), m_szStatus, 190, 200, 215 );

	gUi.Cursor((int)m_flCursorX, (int)m_flCursorY );

	return 1;
}
