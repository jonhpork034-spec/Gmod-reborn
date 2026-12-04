// Compact modern HUD drawn with the engine's 2D primitives.
//
// Layout is intentionally small: health/armor in the bottom-left corner and
// weapon/ammo in the bottom-right. Metrics are opt-in via sbox_metrics.

#include <stdio.h>
#include <string.h>
#include <math.h>

#include "hud.h"
#include "cl_util.h"
#include "ammohistory.h"
#include "parsemsg.h"

// Defined in hl/hl_objects.cpp: current physgun beam mode for the local player.
extern int Physgun_LocalBeamState( int *distance );

static const char *ModernWeaponName( const char *name )
{
	if( !name || !name[0] )
		return "UNARMED";

	if( strstr( name, "physgun" ))   return "PHYSGUN";
	if( strstr( name, "9mmhandgun" )) return "9MM PISTOL";
	if( strstr( name, "python" ) || strstr( name, "357" )) return "PYTHON .357";
	if( strstr( name, "9mmAR" ) || strstr( name, "9mmar" ) || strstr( name, "mp5" )) return "MP5 / 9MM AR";
	if( strstr( name, "shotgun" ))    return "SHOTGUN";
	if( strstr( name, "crossbow" ))   return "CROSSBOW";
	if( strstr( name, "crowbar" ))    return "CROWBAR";
	if( strstr( name, "egon" ))       return "EGON";
	if( strstr( name, "gauss" ))      return "GAUSS";
	if( strstr( name, "rpg" ))        return "RPG";
	if( strstr( name, "hornetgun" ))  return "HIVEHAND";
	if( strstr( name, "handgrenade" ))return "GRENADE";
	if( strstr( name, "satchel" ))    return "SATCHEL";
	if( strstr( name, "tripmine" ))   return "TRIPMINE";
	if( strstr( name, "squeak" ))     return "SNARK";
	return name;
}

static void ModernHealthColor( int health, int &r, int &g, int &b )
{
	if( health > 50 )
	{
		r = 76;  g = 208; b = 128; // green
	}
	else if( health > 25 )
	{
		r = 245; g = 190; b = 70;  // amber
	}
	else
	{
		r = 245; g = 72;  b = 72;  // red
	}
}

static int ModernClamp( int value, int low, int high )
{
	if( value < low ) return low;
	if( value > high ) return high;
	return value;
}

// 7-segment digit. Segment bits: a=1, b=2, c=4, d=8, e=16, f=32, g=64.
static const int g_ModernSegments[10] =
{
	0x3F, 0x06, 0x5B, 0x4F, 0x66, 0x6D, 0x7D, 0x07, 0x7F, 0x6F
};

static int ModernDigitWidth( int value, int w, int gap )
{
	char buf[16];
	snprintf( buf, sizeof( buf ), "%d", value < 0 ? 0 : value );
	int n = (int)strlen( buf );
	return n > 0 ? n * w + ( n - 1 ) * gap : w;
}

int CHudModern::Init( void )
{
	m_flHealthBar = 100.0f;
	m_flArmorBar = 0.0f;
	m_flAmmoBar = 0.0f;
	m_iLastHealth = 100;
	m_iLastArmor = 0;
	m_iSboxProps = 0;
	m_iSboxNPCs = 0;
	m_iSboxBodies = 0;
	m_flSboxPhysMs = 0.0f;
	m_flFpsSmooth = 0.0f;
	m_pCvarMetrics = gEngfuncs.pfnRegisterVariable( "sbox_metrics", "0", 0 );
	m_iFlags = HUD_ACTIVE;

	// The modern HUD draws its own crosshair.
	gEngfuncs.pfnClientCmd( "crosshair 0\n" );

	gHUD.AddHudElem( this );
	return 1;
}

int CHudModern::VidInit( void )
{
	m_flHealthBar = (float)gHUD.m_Health.m_iHealth;
	m_flArmorBar = (float)gHUD.m_Battery.GetArmor();
	return 1;
}

void CHudModern::Think( void )
{
}

void CHudModern::SetStats( int props, int npcs, int bodies, float physMs )
{
	m_iSboxProps = props;
	m_iSboxNPCs = npcs;
	m_iSboxBodies = bodies;
	m_flSboxPhysMs = physMs;
}

int __MsgFunc_SboxStats( const char *pszName, int iSize, void *pbuf )
{
	(void)pszName;

	BEGIN_READ( pbuf, iSize );
	int props = READ_SHORT( );
	int npcs = READ_SHORT( );
	int bodies = READ_SHORT( );
	float physMs = READ_FLOAT( );

	gHUD.m_Modern.SetStats( props, npcs, bodies, physMs );
	return 1;
}

void CHudModern::DrawMetrics( void )
{
	if( !m_pCvarMetrics || m_pCvarMetrics->value <= 0.0f )
		return;

	char line[160];
	snprintf( line, sizeof( line ), "FPS %3d   PROPS %3d   NPC %2d   PHYS %.2f ms",
		(int)( m_flFpsSmooth + 0.5f ), m_iSboxProps, m_iSboxNPCs, m_flSboxPhysMs );

	int w = gUi.TextWidth( line );
	int h = gUi.TextHeight( line );
	int margin = gUi.Px( 18 );
	int x = ScreenWidth - margin - w;
	int y = margin;

	if( x < 0 )
		x = 0;

	gUi.Fill( x - gUi.Px( 6 ), y - gUi.Px( 4 ),
		w + gUi.Px( 12 ), h + gUi.Px( 8 ), 8, 10, 14, 175 );
	gUi.Text( x, y, line, 175, 205, 190 );
}

void CHudModern::DrawSegment( int x, int y, int w, int h, int digit,
	int r, int g, int b, int a )
{
	if( digit < 0 || digit > 9 )
		return;

	int mask = g_ModernSegments[digit];
	int t = Q_max( 2, w / 5 );
	int half = h / 2;

	// a top, g middle, d bottom
	if( mask & 1 )  FillRGBA( x + t, y, w - 2 * t, t, r, g, b, a );
	if( mask & 64 ) FillRGBA( x + t, y + half - t / 2, w - 2 * t, t, r, g, b, a );
	if( mask & 8 )  FillRGBA( x + t, y + h - t, w - 2 * t, t, r, g, b, a );
	// f top-left, b top-right, e bottom-left, c bottom-right
	if( mask & 32 ) FillRGBA( x, y + t, t, half - t, r, g, b, a );
	if( mask & 2 )  FillRGBA( x + w - t, y + t, t, half - t, r, g, b, a );
	if( mask & 16 ) FillRGBA( x, y + half, t, half - t, r, g, b, a );
	if( mask & 4 )  FillRGBA( x + w - t, y + half, t, half - t, r, g, b, a );
}

void CHudModern::DrawBigNumber( int x, int y, int w, int h, int value,
	int r, int g, int b, int a )
{
	char buf[16];
	snprintf( buf, sizeof( buf ), "%d", value < 0 ? 0 : value );
	int n = (int)strlen( buf );
	int gap = Q_max( 2, w / 6 );

	for( int i = 0; i < n; i++ )
	{
		int digit = buf[i] - '0';
		int dx = x + i * ( w + gap );

		// Keep digits readable on bright backgrounds without a bulky shadow.
		DrawSegment( dx + 1, y + 1, w, h, digit, 0, 0, 0, 90 );
		DrawSegment( dx, y, w, h, digit, r, g, b, a );
	}
}

void CHudModern::DrawPanel( int x, int y, int w, int h, int ar, int ag, int ab )
{
	gEngfuncs.pfnFillRGBABlend( x, y, w, h, 10, 13, 18, 195 );
	gEngfuncs.pfnFillRGBABlend( x, y, w, 1, 255, 255, 255, 14 );
	gEngfuncs.pfnFillRGBABlend( x, y + h - 1, w, 1, 0, 0, 0, 140 );
	FillRGBA( x, y, 3, h, ar, ag, ab, 220 );
}

void CHudModern::DrawCrosshair( void )
{
	if( gHUD.m_fPlayerDead || gEngfuncs.IsSpectateOnly( ))
		return;

	int cx = ScreenWidth / 2;
	int cy = ScreenHeight / 2;
	int gap = gUi.Px( 5 );
	int len = gUi.Px( 10 );
	int th = Q_max( 1, gUi.Px( 2 ));
	int dot = Q_max( 2, gUi.Px( 2 ));

	int r = 230, g = 245, b = 235, a = 225;
	int physgunDist = 0;
	int physgunMode = Physgun_LocalBeamState( &physgunDist );

	if( physgunMode == 2 )      { r = 80;  g = 235; b = 255; }
	else if( physgunMode == 1 ) { r = 160; g = 205; b = 255; }
	else if( physgunMode == 3 ) { r = 235; g = 250; b = 255; }

	FillRGBA( cx - gap - len, cy - th / 2, len, th, r, g, b, a );
	FillRGBA( cx + gap, cy - th / 2, len, th, r, g, b, a );
	FillRGBA( cx - th / 2, cy - gap - len, th, len, r, g, b, a );
	FillRGBA( cx - th / 2, cy + gap, th, len, r, g, b, a );
	FillRGBA( cx - dot / 2, cy - dot / 2, dot, dot, r, g, b, 255 );

	if( physgunMode != 0 )
	{
		// Corner brackets show that the physgun has a live beam.
		int br = gap + len + gUi.Px( 4 );
		int bl = gUi.Px( 7 );

		FillRGBA( cx - br, cy - br, bl, th, r, g, b, 200 );
		FillRGBA( cx - br, cy - br, th, bl, r, g, b, 200 );
		FillRGBA( cx + br - bl, cy - br, bl, th, r, g, b, 200 );
		FillRGBA( cx + br - th, cy - br, th, bl, r, g, b, 200 );
		FillRGBA( cx - br, cy + br - th, bl, th, r, g, b, 200 );
		FillRGBA( cx - br, cy + br - bl, th, bl, r, g, b, 200 );
		FillRGBA( cx + br - bl, cy + br - th, bl, th, r, g, b, 200 );
		FillRGBA( cx + br - th, cy + br - bl, th, bl, r, g, b, 200 );

		char buf[16];
		snprintf( buf, sizeof( buf ), "%d", physgunDist );
		int tw = gUi.TextWidth( buf );
		gUi.Text( cx - tw / 2, cy + br + gUi.Px( 3 ), buf, r, g, b );
	}
}

void CHudModern::DrawStatus( int health, int armor )
{
	int margin = gUi.Px( 20 );
	int panelW = gUi.Px( 230 );
	int panelH = gUi.Px( 66 );
	int x = margin;
	int y = ScreenHeight - margin - panelH;
	int pad = gUi.Px( 12 );

	int hr, hg, hb;
	ModernHealthColor( health, hr, hg, hb );

	DrawPanel( x, y, panelW, panelH, hr, hg, hb );

	gUi.Text( x + pad, y + gUi.Px( 7 ), "HEALTH", 150, 160, 175 );

	int numW = gUi.Px( 14 );
	int numH = gUi.Px( 25 );
	int gap = gUi.Px( 4 );
	DrawBigNumber( x + pad, y + gUi.Px( 19 ), numW, numH, health, hr, hg, hb, 255 );

	if( armor > 0 )
	{
		int armorW = ModernDigitWidth( armor, numW, gap );
		int ax = x + panelW - pad - armorW;

		gUi.Text( ax, y + gUi.Px( 7 ), "ARMOR", 120, 160, 205 );
		DrawBigNumber( ax, y + gUi.Px( 19 ), numW, numH, armor, 90, 170, 245, 255 );
	}

	int bx = x + pad;
	int bw = panelW - pad * 2;
	int bh = gUi.Px( 4 );
	int by = y + panelH - gUi.Px( 12 );

	gUi.Fill( bx, by, bw, bh, 34, 40, 48, 210 );
	int fill = (int)( bw * ( Q_min( 100.0f, Q_max( 0.0f, m_flHealthBar )) / 100.0f ));
	FillRGBA( bx, by, fill, bh, hr, hg, hb, 240 );

	if( armor > 0 )
	{
		int aby = by + gUi.Px( 6 );
		gUi.Fill( bx, aby, bw, gUi.Px( 3 ), 34, 40, 48, 210 );
		int afill = (int)( bw * ( Q_min( 100.0f, Q_max( 0.0f, m_flArmorBar )) / 100.0f ));
		FillRGBA( bx, aby, afill, gUi.Px( 3 ), 70, 150, 240, 235 );
	}
}

void CHudModern::DrawAmmo( void )
{
	int margin = gUi.Px( 20 );
	int panelW = gUi.Px( 250 );
	int panelH = gUi.Px( 66 );
	int x = ScreenWidth - margin - panelW;
	int y = ScreenHeight - margin - panelH;
	int pad = gUi.Px( 12 );

	DrawPanel( x, y, panelW, panelH, 245, 170, 60 );

	WEAPON *pw = gHUD.m_Ammo.GetCurrentWeapon( );
	const char *wname = ModernWeaponName( pw ? pw->szName : NULL );
	gUi.Text( x + pad, y + gUi.Px( 7 ), wname, 230, 200, 150 );

	int clip = gHUD.m_Ammo.GetClip( );
	int reserve = gHUD.m_Ammo.GetReserveAmmo( );

	if( clip >= 0 )
	{
		int numW = gUi.Px( 16 );
		int numH = gUi.Px( 30 );
		int gap = gUi.Px( 4 );
		int digitsW = ModernDigitWidth( clip, numW, gap );
		int cx = x + panelW - pad - digitsW;

		DrawBigNumber( cx, y + gUi.Px( 20 ), numW, numH, clip, 245, 190, 90, 255 );

		char res[32];
		snprintf( res, sizeof( res ), "/ %d", reserve );
		int rx = cx - gUi.Px( 4 ) - gUi.TextWidth( res );
		gUi.Text( rx, y + gUi.Px( 34 ), res, 165, 155, 140 );
	}
	else
	{
		gUi.Text( x + pad, y + gUi.Px( 32 ), "MELEE", 245, 190, 90 );
	}
}

int CHudModern::Draw( float flTime )
{
	(void)flTime;

	if( gHUD.m_iHideHUDDisplay & HIDEHUD_ALL )
		return 1;

	// Keep the engine's legacy crosshair disabled.
	wrect_t nullrc = { 0, 0, 0, 0 };
	SetCrosshair( 0, nullrc, 0, 0, 0 );

	gUi.Update( );

	int health = ModernClamp( gHUD.m_Health.m_iHealth, 0, 999 );
	int armor = ModernClamp( gHUD.m_Battery.GetArmor( ), 0, 999 );

	float dt = (float)gHUD.m_flTimeDelta;
	if( dt < 0.0f ) dt = 0.0f;
	if( dt > 0.1f ) dt = 0.1f;
	float lerp = Q_min( 1.0f, dt * 9.0f );

	if( dt > 0.0001f )
	{
		float fps = 1.0f / dt;
		if( m_flFpsSmooth <= 0.0f )
			m_flFpsSmooth = fps;
		else
			m_flFpsSmooth += ( fps - m_flFpsSmooth ) * Q_min( 1.0f, dt * 4.0f );
	}

	m_flHealthBar += ( (float)health - m_flHealthBar ) * lerp;
	m_flArmorBar += ( (float)armor - m_flArmorBar ) * lerp;
	m_iLastHealth = health;
	m_iLastArmor = armor;

	DrawStatus( health, armor );
	DrawAmmo( );
	DrawCrosshair( );
	DrawMetrics( );

	return 1;
}
