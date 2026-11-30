#pragma once

#include "ui_context.h"

class CUiPanel
{
public:
	UiRect		rect;
	const char	*title;

	CUiPanel() : title( "" ) { rect.x = rect.y = rect.w = rect.h = 0; }

	void Draw( CUiContext &ctx ) const;
};
