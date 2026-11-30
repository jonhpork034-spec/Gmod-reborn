#include "ui_list.h"

int CUiList::VisibleRows( void ) const
{
	int visible = rowHeight > 0 ? rect.h / rowHeight : 0;
	return visible > 0 ? visible : 1;
}

int CUiList::MaxScroll( int count ) const
{
	int maxScroll = count - VisibleRows( );
	return maxScroll > 0 ? maxScroll : 0;
}

int CUiList::IndexAt( int mx, int my, int count ) const
{
	if( !rect.Contains( mx, my ) || rowHeight <= 0 )
		return -1;

	int visible = VisibleRows( );
	int localY = my - rect.y;
	if( localY < 0 || localY >= visible * rowHeight )
		return -1;

	int index = scroll + localY / rowHeight;
	return ( index >= 0 && index < count ) ? index : -1;
}

int CUiList::Draw( CUiContext &ctx, int count, UiListTextFn textFn, void *user, int cursorX, int cursorY )
{
	int visible = VisibleRows( );
	int maxScroll = MaxScroll( count );

	if( scroll < 0 ) scroll = 0;
	if( scroll > maxScroll ) scroll = maxScroll;

	int hover = IndexAt( cursorX, cursorY, count );
	int shown = count - scroll;
	if( shown > visible ) shown = visible;
	if( shown < 0 ) shown = 0;

	ctx.Fill( rect.x + rect.w - ctx.Px( 8 ), rect.y, ctx.Px( 6 ), rect.h, 30, 34, 42, 220 );

	if( count > visible )
	{
		int thumbH = rect.h * visible / count;
		if( thumbH < ctx.Px( 16 ) ) thumbH = ctx.Px( 16 );
		int thumbY = rect.y + ( rect.h - thumbH ) * scroll / ( maxScroll > 0 ? maxScroll : 1 );
		ctx.Fill( rect.x + rect.w - ctx.Px( 8 ), thumbY, ctx.Px( 6 ), thumbH, 180, 140, 70, 230 );
	}

	for( int i = 0; i < shown; i++ )
	{
		int index = scroll + i;
		int ry = rect.y + i * rowHeight;

		if( index == hover )
			ctx.Fill( rect.x, ry, rect.w - ctx.Px( 12 ), rowHeight - ctx.Px( 2 ), 50, 56, 68, 230 );
		else if( i & 1 )
			ctx.Fill( rect.x, ry, rect.w - ctx.Px( 12 ), rowHeight - ctx.Px( 2 ), 18, 20, 26, 180 );

		const char *text = textFn ? textFn( user, index ) : "";
		ctx.Text( rect.x + ctx.Px( 10 ), ry + ctx.Px( 5 ), text, 220, 225, 235 );
	}

	return visible;
}
