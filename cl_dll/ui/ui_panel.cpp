#include "ui_panel.h"

void CUiPanel::Draw( CUiContext &ctx ) const
{
	ctx.Fill( rect, 12, 14, 18, 235 );
	ctx.Fill( rect.x, rect.y, rect.w, ctx.Px( 2 ), 245, 170, 60, 255 );
	ctx.Fill( rect.x, rect.y + rect.h - ctx.Px( 2 ), rect.w, ctx.Px( 2 ), 60, 66, 80, 255 );
	ctx.Fill( rect.x, rect.y, ctx.Px( 2 ), rect.h, 60, 66, 80, 255 );
	ctx.Fill( rect.x + rect.w - ctx.Px( 2 ), rect.y, ctx.Px( 2 ), rect.h, 60, 66, 80, 255 );

	if( title && title[0] )
		ctx.Text( rect.x + ctx.Px( 14 ), rect.y + ctx.Px( 10 ), title, 245, 200, 120 );
}
