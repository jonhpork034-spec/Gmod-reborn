// Shared 2D UI context: resolution-independent scaling and primitives.
#pragma once

struct UiRect
{
	int x, y, w, h;

	bool Contains( int px, int py ) const
	{
		return px >= x && px < x + w && py >= y && py < y + h;
	}
};

class CUiContext
{
public:
	void Update( void );

	float Scale( void ) const { return m_flScale; }
	int Px( int value ) const;
	int Width( void ) const;
	int Height( void ) const;

	void Dim( int alpha ) const;
	void Fill( const UiRect &r, int red, int green, int blue, int alpha ) const;
	void Fill( int x, int y, int w, int h, int red, int green, int blue, int alpha ) const;
	void Text( int x, int y, const char *text, int red, int green, int blue ) const;
	int TextWidth( const char *text ) const;
	int TextHeight( const char *text ) const;
	void Cursor( int x, int y ) const;

private:
	float m_flScale;
};

extern CUiContext gUi;
