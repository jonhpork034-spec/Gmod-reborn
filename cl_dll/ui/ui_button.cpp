#include "ui_button.h"

void CUiButton::Draw( CUiContext &ctx, bool hovered ) const
{
	int r = active ? 40 : ( hovered ? 60 : 30 );
	int g = active ? 44 : ( hovered ? 66 : 34 );
	int b = active ? 54 : ( hovered ? 80 : 42 );

	ctx.Fill( rect, r, g, b, 240 );
	if( active )
		ctx.Fill( rect.x, rect.y + rect.h - ctx.Px( 3 ), rect.w, ctx.Px( 3 ), 245, 170, 60, 255 );

	int tx = rect.x + ctx.Px( 10 );
	int ty = rect.y + ( rect.h - ctx.TextHeight( label )) / 2;
	ctx.Text( tx, ty, label, hovered || active ? 255 : 210, hovered || active ? 220 : 190, hovered || active ? 150 : 170 );
}
