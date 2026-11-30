// Modern minimalist HUD drawn directly with the engine's 2D primitives.
#include <stdio.h>
#include <string.h>
#include <math.h>

#include "hud.h"
#include "cl_util.h"
#include "ammohistory.h"
#include "parsemsg.h"

static const char *ModernWeaponName( const char *name )
{
	if( !name || !name[0] )
		return "UNARMED";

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
	m_pCvarMetrics = gEngfuncs.pfnRegisterVariable( "sbox_metrics", "1", 0 );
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
	float physMs = READ_COORD( );

	gHUD.m_Modern.SetStats( props, npcs, bodies, physMs );
	return 1;
}

void CHudModern::DrawMetrics( void )
{
	if( !m_pCvarMetrics || m_pCvarMetrics->value <= 0.0f )
		return;

	float s = ScreenHeight / 1080.0f;
	if( s < 0.55f ) s = 0.55f;
	if( s > 2.0f ) s = 2.0f;

	char line[160];
	snprintf( line, sizeof( line ), "FPS %3d   PROPS %3d   NPC %2d   PHYS %.2f ms",
		(int)( m_flFpsSmooth + 0.5f ), m_iSboxProps, m_iSboxNPCs, m_flSboxPhysMs );

	int w = 0, h = 0;
	GetConsoleStringSize( line, &w, &h );

	int margin = (int)( 18 * s );
	int pad = (int)( 7 * s );
	int x = ScreenWidth - margin - w - pad * 2;
	int y = margin + pad;

	if( x < 0 )
		x = 0;

	gEngfuncs.pfnFillRGBABlend( x, y - pad, w + pad * 2, h + pad * 2, 8, 10, 14, 185 );
	gEngfuncs.pfnFillRGBABlend( x, y - pad, w + pad * 2, 1, 255, 255, 255, 22 );
	DrawLabel( x + pad, y, line, 180, 210, 190 );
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
	int start = x + ( n > 0 ? 0 : 0 );

	for( int i = 0; i < n; i++ )
	{
		int digit = buf[i] - '0';
		int dx = start + i * ( w + gap );
		// soft drop shadow
		DrawSegment( dx + Q_max( 1, w / 14 ), y + Q_max( 1, w / 14 ),
			w, h, digit, 0, 0, 0, 110 );
		DrawSegment( dx, y, w, h, digit, r, g, b, a );
	}
}

void CHudModern::DrawCard( int x, int y, int w, int h, int ar, int ag, int ab )
{
	// soft shadow
	gEngfuncs.pfnFillRGBABlend( x + 5, y + 5, w, h, 0, 0, 0, 110 );
	// body
	gEngfuncs.pfnFillRGBABlend( x, y, w, h, 12, 15, 20, 205 );
	// subtle top highlight and border
	gEngfuncs.pfnFillRGBABlend( x, y, w, 1, 255, 255, 255, 18 );
	gEngfuncs.pfnFillRGBABlend( x, y + h - 1, w, 1, 0, 0, 0, 140 );
	gEngfuncs.pfnFillRGBABlend( x, y, 1, h, 255, 255, 255, 12 );
	gEngfuncs.pfnFillRGBABlend( x + w - 1, y, 1, h, 0, 0, 0, 120 );
	// accent stripe + soft glow
	FillRGBA( x, y + 8, 4, h - 16, ar, ag, ab, 255 );
	gEngfuncs.pfnFillRGBABlend( x + 4, y + 8, 3, h - 16, ar, ag, ab, 70 );
}

void CHudModern::DrawLabel( int x, int y, const char *text, int r, int g, int b )
{
	int xpos = x;
	for( const char *p = text; *p; p++ )
	{
		xpos += gEngfuncs.pfnDrawCharacter( xpos, y, (unsigned char)*p, r, g, b );
		xpos += 1;
	}
}

void CHudModern::DrawCrosshair( void )
{
	if( gHUD.m_fPlayerDead || gEngfuncs.IsSpectateOnly( ))
		return;

	float s = ScreenHeight / 1080.0f;
	if( s < 0.55f ) s = 0.55f;
	if( s > 2.0f ) s = 2.0f;

	int cx = ScreenWidth / 2;
	int cy = ScreenHeight / 2;
	int gap = Q_max( 3, (int)( 5.0f * s ));
	int len = Q_max( 4, (int)( 10.0f * s ));
	int th = Q_max( 1, (int)( 2.0f * s ));
	int dot = Q_max( 2, (int)( 2.0f * s ));

	int r = 230, g = 245, b = 235, a = 225;

	// shadow
	FillRGBA( cx - gap - len + 1, cy - th / 2 + 1, len, th, 0, 0, 0, 100 );
	FillRGBA( cx + gap + 1, cy - th / 2 + 1, len, th, 0, 0, 0, 100 );
	FillRGBA( cx - th / 2 + 1, cy - gap - len + 1, th, len, 0, 0, 0, 100 );
	FillRGBA( cx - th / 2 + 1, cy + gap + 1, th, len, 0, 0, 0, 100 );

	// cross
	FillRGBA( cx - gap - len, cy - th / 2, len, th, r, g, b, a );
	FillRGBA( cx + gap, cy - th / 2, len, th, r, g, b, a );
	FillRGBA( cx - th / 2, cy - gap - len, th, len, r, g, b, a );
	FillRGBA( cx - th / 2, cy + gap, th, len, r, g, b, a );

	// center dot
	FillRGBA( cx - dot / 2, cy - dot / 2, dot, dot, r, g, b, 255 );
}

void CHudModern::DrawSlots( void )
{
	float s = ScreenHeight / 1080.0f;
	if( s < 0.55f ) s = 0.55f;
	if( s > 2.0f ) s = 2.0f;

	int slotW = (int)( 48 * s );
	int slotH = (int)( 32 * s );
	int gap = (int)( 6 * s );
	int total = 5 * slotW + 4 * gap;
	int x0 = ScreenWidth / 2 - total / 2;
	int y0 = (int)( 12 * s );
	int cur = gHUD.m_Ammo.GetWeaponSlot();

	for( int i = 0; i < 5; i++ )
	{
		int x = x0 + i * ( slotW + gap );
		bool active = ( i == cur );

		gEngfuncs.pfnFillRGBABlend( x, y0, slotW, slotH,
			active ? 36 : 12, active ? 40 : 15, active ? 50 : 20,
			active ? 225 : 170 );

		if( active )
		{
			FillRGBA( x, y0, slotW, 2, 245, 170, 60, 255 );
			FillRGBA( x, y0 + slotH - 2, slotW, 2, 245, 170, 60, 160 );
			gEngfuncs.pfnFillRGBABlend( x, y0, 2, slotH, 245, 170, 60, 180 );
			gEngfuncs.pfnFillRGBABlend( x + slotW - 2, y0, 2, slotH, 245, 170, 60, 180 );
		}
		else
		{
			gEngfuncs.pfnFillRGBABlend( x, y0, slotW, 1, 255, 255, 255, 12 );
		}

		int dw = (int)( 12 * s );
		int dh = (int)( 18 * s );
		int textW = ModernDigitWidth( i + 1, dw, Q_max( 2, dw / 6 ));
		int tx = x + ( slotW - textW ) / 2;
		int ty = y0 + ( slotH - dh ) / 2;
		DrawBigNumber( tx, ty, dw, dh, i + 1,
			active ? 255 : 150, active ? 220 : 160, active ? 150 : 175, 255 );
	}
}

int CHudModern::Draw( float flTime )
{
	if( gHUD.m_iHideHUDDisplay & HIDEHUD_ALL )
		return 1;

	// Keep the engine's legacy crosshair disabled.
	wrect_t nullrc = { 0, 0, 0, 0 };
	SetCrosshair( 0, nullrc, 0, 0, 0 );

	float s = ScreenHeight / 1080.0f;
	if( s < 0.55f ) s = 0.55f;
	if( s > 2.0f ) s = 2.0f;

	int margin = (int)( 24 * s );
	int cardW = (int)( 252 * s );
	int cardH = (int)( 92 * s );
	int bottom = (int)( 56 * s );

	int health = gHUD.m_Health.m_iHealth;
	int armor = gHUD.m_Battery.GetArmor();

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

	int baseY = ScreenHeight - bottom - cardH;
	int hr, hg, hb;
	ModernHealthColor( health, hr, hg, hb );

	// ---------------- HEALTH ----------------
	int hx = margin;
	DrawCard( hx, baseY, cardW, cardH, hr, hg, hb );
	DrawLabel( hx + 16, baseY + 12, "HEALTH", 170, 180, 195 );

	int numW = (int)( 22 * s );
	int numH = (int)( 46 * s );
	int numGap = (int)( 4 * s );
	int numDigitsW = ModernDigitWidth( Q_max( 0, health ), numW, numGap );
	int numX = hx + cardW - 18 - numDigitsW;
	int numY = baseY + 24;
	DrawBigNumber( numX, numY, numW, numH, Q_max( 0, health ), hr, hg, hb, 255 );

	int barX = hx + 16;
	int barY = baseY + cardH - 17;
	int barW = cardW - 32;
	int barH = Q_max( 3, (int)( 6 * s ));
	gEngfuncs.pfnFillRGBABlend( barX, barY, barW, barH, 38, 44, 52, 220 );
	int fillW = (int)( barW * ( Q_min( 100.0f, Q_max( 0.0f, m_flHealthBar )) / 100.0f ));
	FillRGBA( barX, barY, fillW, barH, hr, hg, hb, 255 );
	gEngfuncs.pfnFillRGBABlend( barX, barY, fillW, 1, 255, 255, 255, 70 );

	// ---------------- ARMOR ----------------
	if( armor > 0 )
	{
		int ax = hx + cardW + (int)( 12 * s );
		DrawCard( ax, baseY, cardW, cardH, 70, 150, 240 );
		DrawLabel( ax + 16, baseY + 12, "SUIT / ARMOR", 170, 180, 195 );

		int aW = ModernDigitWidth( armor, numW, numGap );
		DrawBigNumber( ax + cardW - 18 - aW, numY, numW, numH, armor, 90, 170, 245, 255 );

		int abX = ax + 16;
		int abY = baseY + cardH - 17;
		int abW = cardW - 32;
		gEngfuncs.pfnFillRGBABlend( abX, abY, abW, barH, 38, 44, 52, 220 );
		int afill = (int)( abW * ( Q_min( 100.0f, Q_max( 0.0f, m_flArmorBar )) / 100.0f ));
		FillRGBA( abX, abY, afill, barH, 70, 150, 240, 255 );
		gEngfuncs.pfnFillRGBABlend( abX, abY, afill, 1, 255, 255, 255, 70 );
	}

	// ---------------- AMMO ----------------
	int aw = (int)( 300 * s );
	int ax = ScreenWidth - margin - aw;
	int ay = baseY;
	DrawCard( ax, ay, aw, cardH, 245, 170, 60 );

	WEAPON *pw = gHUD.m_Ammo.GetCurrentWeapon();
	const char *wname = ModernWeaponName( pw ? pw->szName : NULL );
	DrawLabel( ax + 16, ay + 12, wname, 230, 200, 150 );

	int clip = gHUD.m_Ammo.GetClip();
	int reserve = gHUD.m_Ammo.GetReserveAmmo();

	if( clip >= 0 )
	{
		int cW = (int)( 22 * s );
		int cH = (int)( 46 * s );
		int cGap = (int)( 4 * s );
		int cDigitsW = ModernDigitWidth( clip, cW, cGap );
		int cX = ax + aw - 18 - cDigitsW;
		int cY = ay + 24;
		DrawBigNumber( cX, cY, cW, cH, clip, 245, 190, 90, 255 );

		char res[32];
		snprintf( res, sizeof( res ), "/ %d", reserve );
		int lw = 0, lh = 0;
		GetConsoleStringSize( res, &lw, &lh );
		DrawLabel( ax + aw - 18 - lw, ay + cardH - 22, res, 175, 165, 145 );
	}
	else
	{
		DrawLabel( ax + 16, ay + 42, "MELEE", 245, 190, 90 );
	}

	// ---------------- CROSSHAIR / SLOTS ----------------
	DrawCrosshair();
	DrawSlots();
	DrawMetrics();

	return 1;
}
