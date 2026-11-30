#pragma once

#include "ui_context.h"

class CUiButton
{
public:
	UiRect		rect;
	const char	*label;
	bool		active;

	CUiButton() : label( "" ), active( false ) { rect.x = rect.y = rect.w = rect.h = 0; }

	bool Contains( int x, int y ) const { return rect.Contains( x, y ); }
	void Draw( CUiContext &ctx, bool hovered ) const;
};
