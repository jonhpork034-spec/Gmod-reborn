#pragma once

#include "ui_context.h"

typedef const char *(*UiListTextFn)( void *user, int index );

class CUiList
{
public:
	UiRect	rect;
	int	rowHeight;
	int	scroll;

	CUiList() : rowHeight( 24 ), scroll( 0 ) { rect.x = rect.y = rect.w = rect.h = 0; }

	int VisibleRows( void ) const;
	int MaxScroll( int count ) const;
	int IndexAt( int mx, int my, int count ) const;

	// Draws the visible rows and scrollbar. Returns the number of visible rows.
	int Draw( CUiContext &ctx, int count, UiListTextFn textFn, void *user, int cursorX, int cursorY );
};
