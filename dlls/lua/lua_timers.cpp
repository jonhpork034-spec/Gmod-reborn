// Server-frame timers (timer.Simple / timer.Create / timer.Remove).

#include "lua_internal.h"

#include <cstdio>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace sboxlua
{
	struct TimerEntry
	{
		std::string	identifier;
		double		delay;
		int		repetitions;	// 0 = infinite
		double		next_time;
		sol::protected_function callback;

		TimerEntry( ) : delay( 0.0 ), repetitions( 0 ), next_time( 0.0 ) {}
	};

	static std::unordered_map<std::string, std::shared_ptr<TimerEntry> >	s_Timers;
	static unsigned long long						s_SimpleCounter = 0;

	static bool SBox_LuaTimerValidIdentifier( const std::string &identifier )
	{
		return !identifier.empty( ) && identifier.size( ) < 128;
	}

	static std::shared_ptr<TimerEntry> SBox_LuaTimerCreateEntry( const std::string &identifier,
		double delay, int repetitions, sol::protected_function callback )
	{
		std::shared_ptr<TimerEntry> entry = std::make_shared<TimerEntry>( );

		if( delay < 0.0 )
			delay = 0.0;

		entry->identifier = identifier;
		entry->delay = delay;
		entry->repetitions = repetitions;
		entry->next_time = ( gpGlobals ? (double)gpGlobals->time : 0.0 ) + delay;
		entry->callback = callback;
		return entry;
	}

	static void SBox_LuaTimerStore( const std::string &identifier, int repetitions,
		double delay, sol::protected_function callback )
	{
		if( !SBox_LuaTimerValidIdentifier( identifier ) || !callback.valid( ))
			return;

		std::shared_ptr<TimerEntry> entry =
			SBox_LuaTimerCreateEntry( identifier, delay, repetitions, callback );

		s_Timers[identifier] = entry;
	}

	void BindTimers( sol::state &lua )
	{
		sol::table timer = lua.create_named_table( "timer" );

		timer.set_function( "Simple", []( double delay, sol::function callback ) -> sol::object
		{
			if( !g_pState || !callback.valid( ))
				return sol::nil;

			char identifier[64];
			snprintf( identifier, sizeof( identifier ), "__sbox_simple_%llu",
				++s_SimpleCounter );

			SBox_LuaTimerStore( identifier, 1, delay, callback );
			return sol::make_object( *g_pState, std::string( identifier ));
		});

		timer.set_function( "Create", []( const std::string &identifier, double delay,
			int repetitions, sol::function callback ) -> bool
		{
			if( !g_pState || !SBox_LuaTimerValidIdentifier( identifier ) ||
			    !callback.valid( ) || repetitions < 0 )
				return false;

			SBox_LuaTimerStore( identifier, repetitions, delay, callback );
			return true;
		});

		timer.set_function( "Remove", []( const std::string &identifier ) -> bool
		{
			return s_Timers.erase( identifier ) > 0;
		});

		timer.set_function( "Exists", []( const std::string &identifier ) -> bool
		{
			return s_Timers.find( identifier ) != s_Timers.end( );
		});
	}

	void TickTimers( double now )
	{
		if( s_Timers.empty( ))
			return;

		std::vector<std::shared_ptr<TimerEntry> > due;

		for( auto &kv : s_Timers )
		{
			if( now >= kv.second->next_time )
				due.push_back( kv.second );
		}

		for( auto &timer : due )
		{
			std::unordered_map<std::string, std::shared_ptr<TimerEntry> >::iterator it =
				s_Timers.find( timer->identifier );

			// The callback of an earlier timer may have removed or replaced it.
			if( it == s_Timers.end( ) || it->second != timer )
				continue;

			if( now < timer->next_time )
				continue;

			if( timer->repetitions == 0 )
			{
				timer->next_time = now + timer->delay;
			}
			else if( timer->repetitions == 1 )
			{
				// One-shot timers are gone before the callback runs, so a
				// callback that calls timer.Exists() sees the real state.
				s_Timers.erase( it );
			}
			else
			{
				timer->repetitions--;
				timer->next_time = now + timer->delay;
			}

			std::string context = "timer '" + timer->identifier + "'";
			CallProtected( context.c_str( ), timer->callback );
		}
	}

	void ShutdownTimers( void )
	{
		s_Timers.clear( );
		s_SimpleCounter = 0;
	}
}
