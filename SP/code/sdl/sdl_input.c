/*
===========================================================================
Copyright (C) 1999-2005 Id Software, Inc.

This file is part of Quake III Arena source code.

Quake III Arena source code is free software; you can redistribute it
and/or modify it under the terms of the GNU General Public License as
published by the Free Software Foundation; either version 2 of the License,
or (at your option) any later version.

Quake III Arena source code is distributed in the hope that it will be
useful, but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with Quake III Arena source code; if not, write to the Free Software
Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA  02110-1301  USA
===========================================================================
*/

#ifdef USE_LOCAL_HEADERS
#	include "SDL.h"
#else
#	include <SDL.h>
#endif

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>

#include "../client/client.h"
#include "../sys/sys_local.h"

#if !SDL_VERSION_ATLEAST(2, 0, 17)
#define KMOD_SCROLL KMOD_RESERVED
#endif

static cvar_t *in_keyboardDebug     = NULL;

static SDL_GameController *gamepad = NULL;
static SDL_Joystick *stick = NULL;

static qboolean mouseAvailable = qfalse;
static qboolean mouseActive = qfalse;

#if defined( AURORA )
// Orientation -> wl_surface_set_buffer_transform is Wayland/AuroraOS-only.
// The desktop host build links system SDL2 and never needs this:
// r_fboRotate alone is the desktop debug path.
#ifdef USE_LOCAL_HEADERS
#	include "SDL_syswm.h"
#else
#	include <SDL_syswm.h>
#endif
#include <wayland-client.h>
#endif

static cvar_t *in_mouse             = NULL;
static cvar_t *in_nograb;

static cvar_t *in_joystick          = NULL;
static cvar_t *in_joystickThreshold = NULL;
static cvar_t *in_joystickNo        = NULL;
static cvar_t *in_joystickUseAnalog = NULL;

static int vidRestartTime = 0;

static int in_eventTime = 0;

static SDL_Window *SDL_window = NULL;

void IN_GetActualWindowSize( int *width, int *height );

#define CTRL(a) ((a)-'a'+1)

/*
===============
IN_PrintKey
===============
*/
static void IN_PrintKey( const SDL_Keysym *keysym, keyNum_t key, qboolean down )
{
	if( down )
		Com_Printf( "+ " );
	else
		Com_Printf( "  " );

	Com_Printf( "Scancode: 0x%02x(%s) Sym: 0x%02x(%s)",
			keysym->scancode, SDL_GetScancodeName( keysym->scancode ),
			keysym->sym, SDL_GetKeyName( keysym->sym ) );

	if( keysym->mod & KMOD_LSHIFT )   Com_Printf( " KMOD_LSHIFT" );
	if( keysym->mod & KMOD_RSHIFT )   Com_Printf( " KMOD_RSHIFT" );
	if( keysym->mod & KMOD_LCTRL )    Com_Printf( " KMOD_LCTRL" );
	if( keysym->mod & KMOD_RCTRL )    Com_Printf( " KMOD_RCTRL" );
	if( keysym->mod & KMOD_LALT )     Com_Printf( " KMOD_LALT" );
	if( keysym->mod & KMOD_RALT )     Com_Printf( " KMOD_RALT" );
	if( keysym->mod & KMOD_LGUI )     Com_Printf( " KMOD_LGUI" );
	if( keysym->mod & KMOD_RGUI )     Com_Printf( " KMOD_RGUI" );
	if( keysym->mod & KMOD_NUM )      Com_Printf( " KMOD_NUM" );
	if( keysym->mod & KMOD_CAPS )     Com_Printf( " KMOD_CAPS" );
	if( keysym->mod & KMOD_MODE )     Com_Printf( " KMOD_MODE" );
	if( keysym->mod & KMOD_SCROLL )   Com_Printf( " KMOD_SCROLL" );

	Com_Printf( " Q:0x%02x(%s)\n", key, Key_KeynumToString( key, qtrue ) );
}

#define MAX_CONSOLE_KEYS 16

/*
===============
IN_IsConsoleKey

TODO: If the SDL_Scancode situation improves, use it instead of
      both of these methods
===============
*/
static qboolean IN_IsConsoleKey( keyNum_t key, int character )
{
	typedef struct consoleKey_s
	{
		enum
		{
			QUAKE_KEY,
			CHARACTER
		} type;

		union
		{
			keyNum_t key;
			int character;
		} u;
	} consoleKey_t;

	static consoleKey_t consoleKeys[ MAX_CONSOLE_KEYS ];
	static int numConsoleKeys = 0;
	int i;

	// Only parse the variable when it changes
	if( cl_consoleKeys->modified )
	{
		char *text_p, *token;

		cl_consoleKeys->modified = qfalse;
		text_p = cl_consoleKeys->string;
		numConsoleKeys = 0;

		while( numConsoleKeys < MAX_CONSOLE_KEYS )
		{
			consoleKey_t *c = &consoleKeys[ numConsoleKeys ];
			int charCode = 0;

			token = COM_Parse( &text_p );
			if( !token[ 0 ] )
				break;

			charCode = Com_HexStrToInt( token );

			if( charCode > 0 )
			{
				c->type = CHARACTER;
				c->u.character = charCode;
			}
			else
			{
				c->type = QUAKE_KEY;
				c->u.key = Key_StringToKeynum( token );

				// 0 isn't a key
				if( c->u.key <= 0 )
					continue;
			}

			numConsoleKeys++;
		}
	}

	// If the character is the same as the key, prefer the character
	if( key == character )
		key = 0;

	for( i = 0; i < numConsoleKeys; i++ )
	{
		consoleKey_t *c = &consoleKeys[ i ];

		switch( c->type )
		{
			case QUAKE_KEY:
				if( key && c->u.key == key )
					return qtrue;
				break;

			case CHARACTER:
				if( c->u.character == character )
					return qtrue;
				break;
		}
	}

	return qfalse;
}

/*
===============
IN_TranslateSDLToQ3Key
===============
*/
static keyNum_t IN_TranslateSDLToQ3Key( SDL_Keysym *keysym, qboolean down )
{
	keyNum_t key = 0;

	if( keysym->scancode >= SDL_SCANCODE_1 && keysym->scancode <= SDL_SCANCODE_0 )
	{
		// Always map the number keys as such even if they actually map
		// to other characters (eg, "1" is "&" on an AZERTY keyboard).
		// This is required for SDL before 2.0.6, except on Windows
		// which already had this behavior.
		if( keysym->scancode == SDL_SCANCODE_0 )
			key = '0';
		else
			key = '1' + keysym->scancode - SDL_SCANCODE_1;
	}
	else if( keysym->sym >= SDLK_SPACE && keysym->sym < SDLK_DELETE )
	{
		// These happen to match the ASCII chars
		key = (int)keysym->sym;
	}
	else
	{
		switch( keysym->sym )
		{
			case SDLK_PAGEUP:       key = K_PGUP;          break;
			case SDLK_KP_9:         key = K_KP_PGUP;       break;
			case SDLK_PAGEDOWN:     key = K_PGDN;          break;
			case SDLK_KP_3:         key = K_KP_PGDN;       break;
			case SDLK_KP_7:         key = K_KP_HOME;       break;
			case SDLK_HOME:         key = K_HOME;          break;
			case SDLK_KP_1:         key = K_KP_END;        break;
			case SDLK_END:          key = K_END;           break;
			case SDLK_KP_4:         key = K_KP_LEFTARROW;  break;
			case SDLK_LEFT:         key = K_LEFTARROW;     break;
			case SDLK_KP_6:         key = K_KP_RIGHTARROW; break;
			case SDLK_RIGHT:        key = K_RIGHTARROW;    break;
			case SDLK_KP_2:         key = K_KP_DOWNARROW;  break;
			case SDLK_DOWN:         key = K_DOWNARROW;     break;
			case SDLK_KP_8:         key = K_KP_UPARROW;    break;
			case SDLK_UP:           key = K_UPARROW;       break;
			case SDLK_ESCAPE:       key = K_ESCAPE;        break;
			case SDLK_KP_ENTER:     key = K_KP_ENTER;      break;
			case SDLK_RETURN:       key = K_ENTER;         break;
			case SDLK_TAB:          key = K_TAB;           break;
			case SDLK_F1:           key = K_F1;            break;
			case SDLK_F2:           key = K_F2;            break;
			case SDLK_F3:           key = K_F3;            break;
			case SDLK_F4:           key = K_F4;            break;
			case SDLK_F5:           key = K_F5;            break;
			case SDLK_F6:           key = K_F6;            break;
			case SDLK_F7:           key = K_F7;            break;
			case SDLK_F8:           key = K_F8;            break;
			case SDLK_F9:           key = K_F9;            break;
			case SDLK_F10:          key = K_F10;           break;
			case SDLK_F11:          key = K_F11;           break;
			case SDLK_F12:          key = K_F12;           break;
			case SDLK_F13:          key = K_F13;           break;
			case SDLK_F14:          key = K_F14;           break;
			case SDLK_F15:          key = K_F15;           break;

			case SDLK_BACKSPACE:    key = K_BACKSPACE;     break;
			case SDLK_KP_PERIOD:    key = K_KP_DEL;        break;
			case SDLK_DELETE:       key = K_DEL;           break;
			case SDLK_PAUSE:        key = K_PAUSE;         break;

			case SDLK_LSHIFT:
			case SDLK_RSHIFT:       key = K_SHIFT;         break;

			case SDLK_LCTRL:
			case SDLK_RCTRL:        key = K_CTRL;          break;

#ifdef __APPLE__
			case SDLK_RGUI:
			case SDLK_LGUI:         key = K_COMMAND;       break;
#else
			case SDLK_RGUI:
			case SDLK_LGUI:         key = K_SUPER;         break;
#endif

			case SDLK_RALT:
			case SDLK_LALT:         key = K_ALT;           break;

			case SDLK_KP_5:         key = K_KP_5;          break;
			case SDLK_INSERT:       key = K_INS;           break;
			case SDLK_KP_0:         key = K_KP_INS;        break;
			case SDLK_KP_MULTIPLY:  key = K_KP_STAR;       break;
			case SDLK_KP_PLUS:      key = K_KP_PLUS;       break;
			case SDLK_KP_MINUS:     key = K_KP_MINUS;      break;
			case SDLK_KP_DIVIDE:    key = K_KP_SLASH;      break;

			case SDLK_MODE:         key = K_MODE;          break;
			case SDLK_HELP:         key = K_HELP;          break;
			case SDLK_PRINTSCREEN:  key = K_PRINT;         break;
			case SDLK_SYSREQ:       key = K_SYSREQ;        break;
			case SDLK_MENU:         key = K_MENU;          break;
			case SDLK_APPLICATION:	key = K_MENU;          break;
			case SDLK_POWER:        key = K_POWER;         break;
			case SDLK_UNDO:         key = K_UNDO;          break;
			case SDLK_SCROLLLOCK:   key = K_SCROLLOCK;     break;
			case SDLK_NUMLOCKCLEAR: key = K_KP_NUMLOCK;    break;
			case SDLK_CAPSLOCK:     key = K_CAPSLOCK;      break;

			default:
				if( !( keysym->sym & SDLK_SCANCODE_MASK ) && keysym->scancode <= 95 )
				{
					// Map Unicode characters to 95 world keys using the key's scan code.
					// FIXME: There aren't enough world keys to cover all the scancodes.
					// Maybe create a map of scancode to quake key at start up and on
					// key map change; allocate world key numbers as needed similar
					// to SDL 1.2.
					key = K_WORLD_0 + (int)keysym->scancode;
				}
				break;
		}
	}

	if( in_keyboardDebug->integer )
		IN_PrintKey( keysym, key, down );

	if( IN_IsConsoleKey( key, 0 ) )
	{
		// Console keys can't be bound or generate characters
		key = K_CONSOLE;
	}

	return key;
}

/*
===============
IN_GobbleMotionEvents
===============
*/
static void IN_GobbleMotionEvents( void )
{
	SDL_Event dummy[ 1 ];
	int val = 0;

	// Gobble any mouse motion events
	SDL_PumpEvents( );
	while( ( val = SDL_PeepEvents( dummy, 1, SDL_GETEVENT,
		SDL_MOUSEMOTION, SDL_MOUSEMOTION ) ) > 0 ) { }

	if ( val < 0 )
		Com_Printf( "IN_GobbleMotionEvents failed: %s\n", SDL_GetError( ) );
}

/*
===============
IN_ActivateMouse
===============
*/
static void IN_ActivateMouse( qboolean isFullscreen )
{
	if (!mouseAvailable || !SDL_WasInit( SDL_INIT_VIDEO ) )
		return;

	if( !mouseActive )
	{
		SDL_SetRelativeMouseMode( SDL_TRUE );
		SDL_SetWindowGrab( SDL_window, SDL_TRUE );

		IN_GobbleMotionEvents( );
	}

	// in_nograb makes no sense in fullscreen mode
	if( !isFullscreen )
	{
		if( in_nograb->modified || !mouseActive )
		{
			if( in_nograb->integer ) {
				SDL_SetRelativeMouseMode( SDL_FALSE );
				SDL_SetWindowGrab( SDL_window, SDL_FALSE );
			} else {
				SDL_SetRelativeMouseMode( SDL_TRUE );
				SDL_SetWindowGrab( SDL_window, SDL_TRUE );
			}

			in_nograb->modified = qfalse;
		}
	}

	mouseActive = qtrue;
}

/*
===============
IN_DeactivateMouse
===============
*/
static void IN_DeactivateMouse( qboolean isFullscreen )
{
	if( !SDL_WasInit( SDL_INIT_VIDEO ) )
		return;

	// Always show the cursor when the mouse is disabled,
	// but not when fullscreen
	if( !isFullscreen )
		SDL_ShowCursor( SDL_TRUE );

	if( !mouseAvailable )
		return;

	if( mouseActive )
	{
		IN_GobbleMotionEvents( );

		SDL_SetWindowGrab( SDL_window, SDL_FALSE );

		// Don't warp the mouse unless the cursor is within the window; warp before disabling relative mode so the OS cursor doesn't stay parked at screen center
		if( SDL_GetWindowFlags( SDL_window ) & SDL_WINDOW_MOUSE_FOCUS )
		{
			int warpW = 0, warpH = 0;
			IN_GetActualWindowSize( &warpW, &warpH );	// window px, not the FBO size
			SDL_WarpMouseInWindow( SDL_window, warpW / 2, warpH / 2 );
		}

		SDL_SetRelativeMouseMode( SDL_FALSE );

		mouseActive = qfalse;
	}
}

// We translate axes movement into keypresses
static int joy_keys[16] = {
	K_LEFTARROW, K_RIGHTARROW,
	K_UPARROW, K_DOWNARROW,
	K_JOY17, K_JOY18,
	K_JOY19, K_JOY20,
	K_JOY21, K_JOY22,
	K_JOY23, K_JOY24,
	K_JOY25, K_JOY26,
	K_JOY27, K_JOY28
};

// translate hat events into keypresses
// the 4 highest buttons are used for the first hat ...
static int hat_keys[16] = {
	K_JOY29, K_JOY30,
	K_JOY31, K_JOY32,
	K_JOY25, K_JOY26,
	K_JOY27, K_JOY28,
	K_JOY21, K_JOY22,
	K_JOY23, K_JOY24,
	K_JOY17, K_JOY18,
	K_JOY19, K_JOY20
};


struct
{
	qboolean buttons[SDL_CONTROLLER_BUTTON_MAX + 1]; // +1 because old max was 16, current SDL_CONTROLLER_BUTTON_MAX is 15
	unsigned int oldaxes;
	int oldaaxes[MAX_JOYSTICK_AXIS];
	unsigned int oldhats;
} stick_state;


/*
===============
IN_InitJoystick
===============
*/
static void IN_InitJoystick( void )
{
	int i = 0;
	int total = 0;
	char buf[16384] = "";

	if (gamepad)
		SDL_GameControllerClose(gamepad);

	if (stick != NULL)
		SDL_JoystickClose(stick);

	stick = NULL;
	gamepad = NULL;
	memset(&stick_state, '\0', sizeof (stick_state));

	// SDL 2.0.4 requires SDL_INIT_JOYSTICK to be initialized separately from
	// SDL_INIT_GAMECONTROLLER for SDL_JoystickOpen() to work correctly,
	// despite https://wiki.libsdl.org/SDL_Init (retrieved 2016-08-16)
	// indicating SDL_INIT_JOYSTICK should be initialized automatically.
	if (!SDL_WasInit(SDL_INIT_JOYSTICK))
	{
		Com_DPrintf("Calling SDL_Init(SDL_INIT_JOYSTICK)...\n");
		if (SDL_Init(SDL_INIT_JOYSTICK) != 0)
		{
			Com_DPrintf("SDL_Init(SDL_INIT_JOYSTICK) failed: %s\n", SDL_GetError());
			return;
		}
		Com_DPrintf("SDL_Init(SDL_INIT_JOYSTICK) passed.\n");
	}

	if (!SDL_WasInit(SDL_INIT_GAMECONTROLLER))
	{
		Com_DPrintf("Calling SDL_Init(SDL_INIT_GAMECONTROLLER)...\n");
		if (SDL_Init(SDL_INIT_GAMECONTROLLER) != 0)
		{
			Com_DPrintf("SDL_Init(SDL_INIT_GAMECONTROLLER) failed: %s\n", SDL_GetError());
			return;
		}
		Com_DPrintf("SDL_Init(SDL_INIT_GAMECONTROLLER) passed.\n");
	}

	total = SDL_NumJoysticks();
	if ( total )
		Com_Printf("%d possible joysticks\n", total);

	// Print list and build cvar to allow ui to select joystick.
	for (i = 0; i < total; i++)
	{
		Q_strcat(buf, sizeof(buf), SDL_JoystickNameForIndex(i));
		Q_strcat(buf, sizeof(buf), "\n");
	}

	Cvar_Get( "in_availableJoysticks", "", CVAR_ROM );

	// Update cvar on in_restart or controller add/remove.
	Cvar_Set( "in_availableJoysticks", buf );

	if( !in_joystick->integer ) {
		Com_DPrintf( "Joystick is not active.\n" );
		SDL_QuitSubSystem(SDL_INIT_GAMECONTROLLER);
		return;
	}

	in_joystickNo = Cvar_Get( "in_joystickNo", "0", CVAR_ARCHIVE );
	if( in_joystickNo->integer < 0 || in_joystickNo->integer >= total )
		Cvar_Set( "in_joystickNo", "0" );

	in_joystickUseAnalog = Cvar_Get( "in_joystickUseAnalog", "0", CVAR_ARCHIVE );

	stick = SDL_JoystickOpen( in_joystickNo->integer );

	if (stick == NULL) {
		Com_DPrintf( "No joystick opened: %s\n", SDL_GetError() );
		return;
	}

	if (SDL_IsGameController(in_joystickNo->integer))
		gamepad = SDL_GameControllerOpen(in_joystickNo->integer);

	Com_DPrintf( "Joystick %d opened\n", in_joystickNo->integer );
	Com_DPrintf( "Name:       %s\n", SDL_JoystickNameForIndex(in_joystickNo->integer) );
	Com_DPrintf( "Axes:       %d\n", SDL_JoystickNumAxes(stick) );
	Com_DPrintf( "Hats:       %d\n", SDL_JoystickNumHats(stick) );
	Com_DPrintf( "Buttons:    %d\n", SDL_JoystickNumButtons(stick) );
	Com_DPrintf( "Balls:      %d\n", SDL_JoystickNumBalls(stick) );
	Com_DPrintf( "Use Analog: %s\n", in_joystickUseAnalog->integer ? "Yes" : "No" );
	Com_DPrintf( "Is gamepad: %s\n", gamepad ? "Yes" : "No" );

	SDL_JoystickEventState(SDL_QUERY);
	SDL_GameControllerEventState(SDL_QUERY);
}

/*
===============
IN_ShutdownJoystick
===============
*/
static void IN_ShutdownJoystick( void )
{
	if ( !SDL_WasInit( SDL_INIT_GAMECONTROLLER ) )
		return;

	if ( !SDL_WasInit( SDL_INIT_JOYSTICK ) )
		return;

	if (gamepad)
	{
		SDL_GameControllerClose(gamepad);
		gamepad = NULL;
	}

	if (stick)
	{
		SDL_JoystickClose(stick);
		stick = NULL;
	}

	SDL_QuitSubSystem(SDL_INIT_GAMECONTROLLER);
	SDL_QuitSubSystem(SDL_INIT_JOYSTICK);
}


static qboolean KeyToAxisAndSign(int keynum, int *outAxis, int *outSign)
{
	char *bind;

	if (!keynum)
		return qfalse;

	bind = Key_GetBinding(keynum);

	if (!bind || *bind != '+')
		return qfalse;

	*outSign = 0;

	if (Q_stricmp(bind, "+forward") == 0)
	{
		*outAxis = j_forward_axis->integer;
		*outSign = j_forward->value > 0.0f ? 1 : -1;
	}
	else if (Q_stricmp(bind, "+back") == 0)
	{
		*outAxis = j_forward_axis->integer;
		*outSign = j_forward->value > 0.0f ? -1 : 1;
	}
	else if (Q_stricmp(bind, "+moveleft") == 0)
	{
		*outAxis = j_side_axis->integer;
		*outSign = j_side->value > 0.0f ? -1 : 1;
	}
	else if (Q_stricmp(bind, "+moveright") == 0)
	{
		*outAxis = j_side_axis->integer;
		*outSign = j_side->value > 0.0f ? 1 : -1;
	}
	else if (Q_stricmp(bind, "+lookup") == 0)
	{
		*outAxis = j_pitch_axis->integer;
		*outSign = j_pitch->value > 0.0f ? -1 : 1;
	}
	else if (Q_stricmp(bind, "+lookdown") == 0)
	{
		*outAxis = j_pitch_axis->integer;
		*outSign = j_pitch->value > 0.0f ? 1 : -1;
	}
	else if (Q_stricmp(bind, "+left") == 0)
	{
		*outAxis = j_yaw_axis->integer;
		*outSign = j_yaw->value > 0.0f ? 1 : -1;
	}
	else if (Q_stricmp(bind, "+right") == 0)
	{
		*outAxis = j_yaw_axis->integer;
		*outSign = j_yaw->value > 0.0f ? -1 : 1;
	}
	else if (Q_stricmp(bind, "+moveup") == 0)
	{
		*outAxis = j_up_axis->integer;
		*outSign = j_up->value > 0.0f ? 1 : -1;
	}
	else if (Q_stricmp(bind, "+movedown") == 0)
	{
		*outAxis = j_up_axis->integer;
		*outSign = j_up->value > 0.0f ? -1 : 1;
	}

	return *outSign != 0;
}

/*
===============
IN_GamepadMove
===============
*/
static void IN_GamepadMove( void )
{
	int i;
	int translatedAxes[MAX_JOYSTICK_AXIS];
	qboolean translatedAxesSet[MAX_JOYSTICK_AXIS];

	SDL_GameControllerUpdate();

	// check buttons
	for (i = 0; i < SDL_CONTROLLER_BUTTON_MAX; i++)
	{
		qboolean pressed = SDL_GameControllerGetButton(gamepad, SDL_CONTROLLER_BUTTON_A + i);
		if (pressed != stick_state.buttons[i])
		{
#if SDL_VERSION_ATLEAST( 2, 0, 14 )
			if ( i >= SDL_CONTROLLER_BUTTON_MISC1 ) {
				Com_QueueEvent(in_eventTime, SE_KEY, K_PAD0_MISC1 + i - SDL_CONTROLLER_BUTTON_MISC1, pressed, 0, NULL);
			} else
#endif
			{
				Com_QueueEvent(in_eventTime, SE_KEY, K_PAD0_A + i, pressed, 0, NULL);
			}
			stick_state.buttons[i] = pressed;
		}
	}

	// must defer translated axes until all real axes are processed
	// must be done this way to prevent a later mapped axis from zeroing out a previous one
	if (in_joystickUseAnalog->integer)
	{
		for (i = 0; i < MAX_JOYSTICK_AXIS; i++)
		{
			translatedAxes[i] = 0;
			translatedAxesSet[i] = qfalse;
		}
	}

	// check axes
	for (i = 0; i < SDL_CONTROLLER_AXIS_MAX; i++)
	{
		int axis = SDL_GameControllerGetAxis(gamepad, SDL_CONTROLLER_AXIS_LEFTX + i);
		int oldAxis = stick_state.oldaaxes[i];

		// Smoothly ramp from dead zone to maximum value
		float f = ((float)abs(axis) / 32767.0f - in_joystickThreshold->value) / (1.0f - in_joystickThreshold->value);

		if (f < 0.0f)
			f = 0.0f;

		axis = (int)(32767 * ((axis < 0) ? -f : f));

		if (axis != oldAxis)
		{
			const int negMap[SDL_CONTROLLER_AXIS_MAX] = { K_PAD0_LEFTSTICK_LEFT,  K_PAD0_LEFTSTICK_UP,   K_PAD0_RIGHTSTICK_LEFT,  K_PAD0_RIGHTSTICK_UP, 0, 0 };
			const int posMap[SDL_CONTROLLER_AXIS_MAX] = { K_PAD0_LEFTSTICK_RIGHT, K_PAD0_LEFTSTICK_DOWN, K_PAD0_RIGHTSTICK_RIGHT, K_PAD0_RIGHTSTICK_DOWN, K_PAD0_LEFTTRIGGER, K_PAD0_RIGHTTRIGGER };

			qboolean posAnalog = qfalse, negAnalog = qfalse;
			int negKey = negMap[i];
			int posKey = posMap[i];

			if (in_joystickUseAnalog->integer)
			{
				int posAxis = 0, posSign = 0, negAxis = 0, negSign = 0;

				// get axes and axes signs for keys if available
				posAnalog = KeyToAxisAndSign(posKey, &posAxis, &posSign);
				negAnalog = KeyToAxisAndSign(negKey, &negAxis, &negSign);

				// positive to negative/neutral -> keyup if axis hasn't yet been set
				if (posAnalog && !translatedAxesSet[posAxis] && oldAxis > 0 && axis <= 0)
				{
					translatedAxes[posAxis] = 0;
					translatedAxesSet[posAxis] = qtrue;
				}

				// negative to positive/neutral -> keyup if axis hasn't yet been set
				if (negAnalog && !translatedAxesSet[negAxis] && oldAxis < 0 && axis >= 0)
				{
					translatedAxes[negAxis] = 0;
					translatedAxesSet[negAxis] = qtrue;
				}

				// negative/neutral to positive -> keydown
				if (posAnalog && axis > 0)
				{
					translatedAxes[posAxis] = axis * posSign;
					translatedAxesSet[posAxis] = qtrue;
				}

				// positive/neutral to negative -> keydown
				if (negAnalog && axis < 0)
				{
					translatedAxes[negAxis] = -axis * negSign;
					translatedAxesSet[negAxis] = qtrue;
				}
			}

			// keyups first so they get overridden by keydowns later

			// positive to negative/neutral -> keyup
			if (!posAnalog && posKey && oldAxis > 0 && axis <= 0)
				Com_QueueEvent(in_eventTime, SE_KEY, posKey, qfalse, 0, NULL);

			// negative to positive/neutral -> keyup
			if (!negAnalog && negKey && oldAxis < 0 && axis >= 0)
				Com_QueueEvent(in_eventTime, SE_KEY, negKey, qfalse, 0, NULL);

			// negative/neutral to positive -> keydown
			if (!posAnalog && posKey && oldAxis <= 0 && axis > 0)
				Com_QueueEvent(in_eventTime, SE_KEY, posKey, qtrue, 0, NULL);

			// positive/neutral to negative -> keydown
			if (!negAnalog && negKey && oldAxis >= 0 && axis < 0)
				Com_QueueEvent(in_eventTime, SE_KEY, negKey, qtrue, 0, NULL);

			stick_state.oldaaxes[i] = axis;
		}
	}

	// set translated axes
	if (in_joystickUseAnalog->integer)
	{
		for (i = 0; i < MAX_JOYSTICK_AXIS; i++)
		{
			if (translatedAxesSet[i])
				Com_QueueEvent(in_eventTime, SE_JOYSTICK_AXIS, i, translatedAxes[i], 0, NULL);
		}
	}
}


/*
===============
IN_JoyMove
===============
*/
static void IN_JoyMove( void )
{
	unsigned int axes = 0;
	unsigned int hats = 0;
	int total = 0;
	int i = 0;

	if (gamepad)
	{
		IN_GamepadMove();
		return;
	}

	if (!stick)
		return;

	SDL_JoystickUpdate();

	// update the ball state.
	total = SDL_JoystickNumBalls(stick);
	if (total > 0)
	{
		int balldx = 0;
		int balldy = 0;
		for (i = 0; i < total; i++)
		{
			int dx = 0;
			int dy = 0;
			SDL_JoystickGetBall(stick, i, &dx, &dy);
			balldx += dx;
			balldy += dy;
		}
		if (balldx || balldy)
		{
			// !!! FIXME: is this good for stick balls, or just mice?
			// Scale like the mouse input...
			if (abs(balldx) > 1)
				balldx *= 2;
			if (abs(balldy) > 1)
				balldy *= 2;
			Com_QueueEvent( in_eventTime, SE_MOUSE, balldx, balldy, 0, NULL );
		}
	}

	// now query the stick buttons...
	total = SDL_JoystickNumButtons(stick);
	if (total > 0)
	{
		if (total > ARRAY_LEN(stick_state.buttons))
			total = ARRAY_LEN(stick_state.buttons);
		for (i = 0; i < total; i++)
		{
			qboolean pressed = (SDL_JoystickGetButton(stick, i) != 0);
			if (pressed != stick_state.buttons[i])
			{
				Com_QueueEvent( in_eventTime, SE_KEY, K_JOY1 + i, pressed, 0, NULL );
				stick_state.buttons[i] = pressed;
			}
		}
	}

	// look at the hats...
	total = SDL_JoystickNumHats(stick);
	if (total > 0)
	{
		if (total > 4) total = 4;
		for (i = 0; i < total; i++)
		{
			((Uint8 *)&hats)[i] = SDL_JoystickGetHat(stick, i);
		}
	}

	// update hat state
	if (hats != stick_state.oldhats)
	{
		for( i = 0; i < 4; i++ ) {
			if( ((Uint8 *)&hats)[i] != ((Uint8 *)&stick_state.oldhats)[i] ) {
				// release event
				switch( ((Uint8 *)&stick_state.oldhats)[i] ) {
					case SDL_HAT_UP:
						Com_QueueEvent( in_eventTime, SE_KEY, hat_keys[4*i + 0], qfalse, 0, NULL );
						break;
					case SDL_HAT_RIGHT:
						Com_QueueEvent( in_eventTime, SE_KEY, hat_keys[4*i + 1], qfalse, 0, NULL );
						break;
					case SDL_HAT_DOWN:
						Com_QueueEvent( in_eventTime, SE_KEY, hat_keys[4*i + 2], qfalse, 0, NULL );
						break;
					case SDL_HAT_LEFT:
						Com_QueueEvent( in_eventTime, SE_KEY, hat_keys[4*i + 3], qfalse, 0, NULL );
						break;
					case SDL_HAT_RIGHTUP:
						Com_QueueEvent( in_eventTime, SE_KEY, hat_keys[4*i + 0], qfalse, 0, NULL );
						Com_QueueEvent( in_eventTime, SE_KEY, hat_keys[4*i + 1], qfalse, 0, NULL );
						break;
					case SDL_HAT_RIGHTDOWN:
						Com_QueueEvent( in_eventTime, SE_KEY, hat_keys[4*i + 2], qfalse, 0, NULL );
						Com_QueueEvent( in_eventTime, SE_KEY, hat_keys[4*i + 1], qfalse, 0, NULL );
						break;
					case SDL_HAT_LEFTUP:
						Com_QueueEvent( in_eventTime, SE_KEY, hat_keys[4*i + 0], qfalse, 0, NULL );
						Com_QueueEvent( in_eventTime, SE_KEY, hat_keys[4*i + 3], qfalse, 0, NULL );
						break;
					case SDL_HAT_LEFTDOWN:
						Com_QueueEvent( in_eventTime, SE_KEY, hat_keys[4*i + 2], qfalse, 0, NULL );
						Com_QueueEvent( in_eventTime, SE_KEY, hat_keys[4*i + 3], qfalse, 0, NULL );
						break;
					default:
						break;
				}
				// press event
				switch( ((Uint8 *)&hats)[i] ) {
					case SDL_HAT_UP:
						Com_QueueEvent( in_eventTime, SE_KEY, hat_keys[4*i + 0], qtrue, 0, NULL );
						break;
					case SDL_HAT_RIGHT:
						Com_QueueEvent( in_eventTime, SE_KEY, hat_keys[4*i + 1], qtrue, 0, NULL );
						break;
					case SDL_HAT_DOWN:
						Com_QueueEvent( in_eventTime, SE_KEY, hat_keys[4*i + 2], qtrue, 0, NULL );
						break;
					case SDL_HAT_LEFT:
						Com_QueueEvent( in_eventTime, SE_KEY, hat_keys[4*i + 3], qtrue, 0, NULL );
						break;
					case SDL_HAT_RIGHTUP:
						Com_QueueEvent( in_eventTime, SE_KEY, hat_keys[4*i + 0], qtrue, 0, NULL );
						Com_QueueEvent( in_eventTime, SE_KEY, hat_keys[4*i + 1], qtrue, 0, NULL );
						break;
					case SDL_HAT_RIGHTDOWN:
						Com_QueueEvent( in_eventTime, SE_KEY, hat_keys[4*i + 2], qtrue, 0, NULL );
						Com_QueueEvent( in_eventTime, SE_KEY, hat_keys[4*i + 1], qtrue, 0, NULL );
						break;
					case SDL_HAT_LEFTUP:
						Com_QueueEvent( in_eventTime, SE_KEY, hat_keys[4*i + 0], qtrue, 0, NULL );
						Com_QueueEvent( in_eventTime, SE_KEY, hat_keys[4*i + 3], qtrue, 0, NULL );
						break;
					case SDL_HAT_LEFTDOWN:
						Com_QueueEvent( in_eventTime, SE_KEY, hat_keys[4*i + 2], qtrue, 0, NULL );
						Com_QueueEvent( in_eventTime, SE_KEY, hat_keys[4*i + 3], qtrue, 0, NULL );
						break;
					default:
						break;
				}
			}
		}
	}

	// save hat state
	stick_state.oldhats = hats;

	// finally, look at the axes...
	total = SDL_JoystickNumAxes(stick);
	if (total > 0)
	{
		if (in_joystickUseAnalog->integer)
		{
			if (total > MAX_JOYSTICK_AXIS) total = MAX_JOYSTICK_AXIS;
			for (i = 0; i < total; i++)
			{
				Sint16 axis = SDL_JoystickGetAxis(stick, i);
				float f = ( (float) abs(axis) ) / 32767.0f;
				
				if( f < in_joystickThreshold->value ) axis = 0;

				if ( axis != stick_state.oldaaxes[i] )
				{
					Com_QueueEvent( in_eventTime, SE_JOYSTICK_AXIS, i, axis, 0, NULL );
					stick_state.oldaaxes[i] = axis;
				}
			}
		}
		else
		{
			if (total > 16) total = 16;
			for (i = 0; i < total; i++)
			{
				Sint16 axis = SDL_JoystickGetAxis(stick, i);
				float f = ( (float) axis ) / 32767.0f;
				if( f < -in_joystickThreshold->value ) {
					axes |= ( 1 << ( i * 2 ) );
				} else if( f > in_joystickThreshold->value ) {
					axes |= ( 1 << ( ( i * 2 ) + 1 ) );
				}
			}
		}
	}

	/* Time to update axes state based on old vs. new. */
	if (axes != stick_state.oldaxes)
	{
		for( i = 0; i < 16; i++ ) {
			if( ( axes & ( 1 << i ) ) && !( stick_state.oldaxes & ( 1 << i ) ) ) {
				Com_QueueEvent( in_eventTime, SE_KEY, joy_keys[i], qtrue, 0, NULL );
			}

			if( !( axes & ( 1 << i ) ) && ( stick_state.oldaxes & ( 1 << i ) ) ) {
				Com_QueueEvent( in_eventTime, SE_KEY, joy_keys[i], qfalse, 0, NULL );
			}
		}
	}

	/* Save for future generations. */
	stick_state.oldaxes = axes;
}

/*
===============
IN_ProcessEvents
===============
*/
static void IN_TransformWindowPoint( float wx, float wy, int *bx, int *by );
static void IN_TransformWindowDelta( int dwx, int dwy, int *dbx, int *dby );

#if defined( AURORA )
static qboolean IN_OrientationDetectPanel( void );
static void IN_OrientationApply( SDL_DisplayOrientation orientation );

// Touch-as-mouse state (stage 4): one finger drives the pointer at a time
#define IN_TOUCH_TAP_THRESHOLD 16.0f

typedef struct touchMouseState_s
{
	qboolean     active;
	SDL_FingerID fingerId;
	float        lastX, lastY;      // window px, last processed point
	float        totalDist;         // window px, accumulated path since down
	float        remX, remY;        // UI virtual units not yet sent (sub-unit carry)
} touchMouseState_t;

static touchMouseState_t touchMouse;

static void IN_TouchDeltaToUI( float dwx, float dwy, float *dux, float *duy );

// Display-blanking inhibit via MCE (gameport/docs/mce_display_blanking.md);
// plain-C module, inert when MCE/system bus is unavailable.
#include "mce_keepalive.h"

// Gameplay touch overlay (gameport/docs/touch_ui.md) - the client-side half
#include "sdl_touchui.h"

// The transform handed to the renderer's FBO quad is r_fboRotate itself
// (rtcw has no hidden flip, so both are the same value by construction);
// reading the cvar back keeps the input side in step with manual host
// debugging too.
int Aurora_TouchUI_GetTransform( void )
{
	return Cvar_VariableIntegerValue( "r_fboRotate" );
}

struct SDL_Window *Aurora_TouchUI_GetWindow( void )
{
	return SDL_window;
}

static qboolean aurora_mceMinimized = qfalse;
static qboolean aurora_mceUnfocused = qfalse;
static qboolean aurora_mceBackground = qfalse;

// Prevent blanking only while the app is really in the foreground.
static void Aurora_Mce_Update( void )
{
	mce_keepalive_set_prevent_blanking(
		!aurora_mceMinimized && !aurora_mceUnfocused && !aurora_mceBackground );
}
#endif // AURORA

/*
===============
IN_GetActualWindowSize

The ACTUAL drawable size, for everything that maps pixels (input
transform, mouse warp): SDL_GetWindowSize (cached), with the GL drawable
size as the HiDPI-authoritative answer when it differs. The engine's
logical size (cls.glconfig = FBO content size since stage 2) must NEVER
be used for window-pixel math.
===============
*/
void IN_GetActualWindowSize( int *width, int *height )
{
	int w = 0, h = 0, dw = 0, dh = 0;

	if ( SDL_window )
	{
		SDL_GetWindowSize( SDL_window, &w, &h );
		SDL_GL_GetDrawableSize( SDL_window, &dw, &dh );
	}
	if ( dw > 0 && dh > 0 )
	{
		w = dw;
		h = dh;
	}
	if ( w <= 0 ) w = 1;
	if ( h <= 0 ) h = 1;
	if ( width )  *width  = w;
	if ( height ) *height = h;
}

static void IN_ProcessEvents( void )
{
	SDL_Event e;
	keyNum_t key = 0;
	static keyNum_t lastKeyDown = 0;

	if( !SDL_WasInit( SDL_INIT_VIDEO ) )
			return;

	while( SDL_PollEvent( &e ) )
	{
		switch( e.type )
		{
			case SDL_KEYDOWN:
#ifdef AURORA
				// a real key means physical input - hide the overlay until
				// the screen is touched again (Maliit never reaches here as
				// SDL_KEYDOWN, only via its own IME path)
				Aurora_TouchUI_NotePhysicalInput();
#endif
				if ( e.key.repeat && Key_GetCatcher( ) == 0 )
					break;

				if( ( key = IN_TranslateSDLToQ3Key( &e.key.keysym, qtrue ) ) )
					Com_QueueEvent( in_eventTime, SE_KEY, key, qtrue, 0, NULL );

				if( key == K_BACKSPACE )
					Com_QueueEvent( in_eventTime, SE_CHAR, CTRL('h'), 0, 0, NULL );
				else if( keys[K_CTRL].down && key >= 'a' && key <= 'z' )
					Com_QueueEvent( in_eventTime, SE_CHAR, CTRL(key), 0, 0, NULL );

				lastKeyDown = key;
				break;

			case SDL_KEYUP:
				if( ( key = IN_TranslateSDLToQ3Key( &e.key.keysym, qfalse ) ) )
					Com_QueueEvent( in_eventTime, SE_KEY, key, qfalse, 0, NULL );

				lastKeyDown = 0;
				break;

			case SDL_TEXTINPUT:
				if( lastKeyDown != K_CONSOLE )
				{
					char *c = e.text.text;

					// Quick and dirty UTF-8 to UTF-32 conversion
					while( *c )
					{
						int utf32 = 0;

						if( ( *c & 0x80 ) == 0 )
							utf32 = *c++;
						else if( ( *c & 0xE0 ) == 0xC0 ) // 110x xxxx
						{
							utf32 |= ( *c++ & 0x1F ) << 6;
							utf32 |= ( *c++ & 0x3F );
						}
						else if( ( *c & 0xF0 ) == 0xE0 ) // 1110 xxxx
						{
							utf32 |= ( *c++ & 0x0F ) << 12;
							utf32 |= ( *c++ & 0x3F ) << 6;
							utf32 |= ( *c++ & 0x3F );
						}
						else if( ( *c & 0xF8 ) == 0xF0 ) // 1111 0xxx
						{
							utf32 |= ( *c++ & 0x07 ) << 18;
							utf32 |= ( *c++ & 0x3F ) << 12;
							utf32 |= ( *c++ & 0x3F ) << 6;
							utf32 |= ( *c++ & 0x3F );
						}
						else
						{
							Com_DPrintf( "Unrecognised UTF-8 lead byte: 0x%x\n", (unsigned int)*c );
							c++;
						}

						if( utf32 != 0 )
						{
							if( IN_IsConsoleKey( 0, utf32 ) )
							{
								Com_QueueEvent( in_eventTime, SE_KEY, K_CONSOLE, qtrue, 0, NULL );
								Com_QueueEvent( in_eventTime, SE_KEY, K_CONSOLE, qfalse, 0, NULL );
							}
							else
								Com_QueueEvent( in_eventTime, SE_CHAR, utf32, 0, 0, NULL );
						}
					}
				}
				break;

			case SDL_MOUSEMOTION:
#ifdef AURORA
				// SDL_HINT_TOUCH_MOUSE_EVENTS is off (IN_Init), so any
				// SDL_MOUSEMOTION here is a real mouse, never a finger
				Aurora_TouchUI_NotePhysicalInput();
#endif
				if( mouseActive )
				{
					int dx, dy;

					if( !e.motion.xrel && !e.motion.yrel )
						break;

					// stage 4: window-space delta -> buffer-space delta
					// (rotation + scale). Identity at r_fboRotate 0 /
					// scale 1.0.
					IN_TransformWindowDelta( e.motion.xrel, e.motion.yrel, &dx, &dy );
					if( !dx && !dy )
						break;
					Com_QueueEvent( in_eventTime, SE_MOUSE, dx, dy, 0, NULL );
				}
				break;

			case SDL_MOUSEBUTTONDOWN:
			case SDL_MOUSEBUTTONUP:
#ifdef AURORA
				Aurora_TouchUI_NotePhysicalInput();
#endif
				{
					int b;
					switch( e.button.button )
					{
						case SDL_BUTTON_LEFT:   b = K_MOUSE1;     break;
						case SDL_BUTTON_MIDDLE: b = K_MOUSE3;     break;
						case SDL_BUTTON_RIGHT:  b = K_MOUSE2;     break;
						case SDL_BUTTON_X1:     b = K_MOUSE4;     break;
						case SDL_BUTTON_X2:     b = K_MOUSE5;     break;
						default:                b = K_AUX1 + ( e.button.button - SDL_BUTTON_X2 + 1 ) % 16; break;
					}
					Com_QueueEvent( in_eventTime, SE_KEY, b,
						( e.type == SDL_MOUSEBUTTONDOWN ? qtrue : qfalse ), 0, NULL );
				}
				break;

			case SDL_MOUSEWHEEL:
				if( e.wheel.y > 0 )
				{
					Com_QueueEvent( in_eventTime, SE_KEY, K_MWHEELUP, qtrue, 0, NULL );
					Com_QueueEvent( in_eventTime, SE_KEY, K_MWHEELUP, qfalse, 0, NULL );
				}
				else if( e.wheel.y < 0 )
				{
					Com_QueueEvent( in_eventTime, SE_KEY, K_MWHEELDOWN, qtrue, 0, NULL );
					Com_QueueEvent( in_eventTime, SE_KEY, K_MWHEELDOWN, qfalse, 0, NULL );
				}
				break;

			case SDL_CONTROLLERDEVICEADDED:
			case SDL_CONTROLLERDEVICEREMOVED:
				if (in_joystick->integer)
					IN_InitJoystick();
#ifdef AURORA
				Aurora_TouchUI_NoteJoystickChange();
#endif
				break;

			case SDL_QUIT:
				Cbuf_ExecuteText(EXEC_NOW, "quit Closed window\n");
				break;

#ifdef AURORA
			case SDL_APP_WILLENTERBACKGROUND:
				aurora_mceBackground = qtrue;
				Aurora_Mce_Update();
				SNDDMA_Activate( qfalse );
				break;

			case SDL_APP_DIDENTERFOREGROUND:
				aurora_mceBackground = qfalse;
				Aurora_Mce_Update();
				SNDDMA_Activate( qtrue );
				break;
#endif

			case SDL_WINDOWEVENT:
				switch( e.window.event )
				{
					case SDL_WINDOWEVENT_RESIZED:
						{
							int width, height;

							width = e.window.data1;
							height = e.window.data2;

#if defined( AURORA )
							// the compositor owns the window size; the renderer's
							// FBO module self-syncs from the drawable readback in
							// GLimp_EndFrame. NEVER touch r_customwidth/r_mode here
							// (writing them into the archived config was how a
							// transient portrait size poisoned every later run).
							break;
#endif
							// ignore this event on fullscreen
							if( cls.glconfig.isFullscreen )
							{
								break;
							}

							// check if size actually changed - against the real
							// window, not cls.glconfig (which is the FBO content
							// size when the post pass is active)
							{
								int actualW = 0, actualH = 0;
								IN_GetActualWindowSize( &actualW, &actualH );
								if( actualW == width && actualH == height )
								{
									break;
								}
							}

							Cvar_SetValue( "r_customwidth", width );
							Cvar_SetValue( "r_customheight", height );
							Cvar_Set( "r_mode", "-1" );

							// Wait until user stops dragging for 1 second, so
							// we aren't constantly recreating the GL context while
							// he tries to drag...
							vidRestartTime = Sys_Milliseconds( ) + 1000;
						}
						break;

#if defined( AURORA ) && defined( SDL_WINDOWEVENT_DISPLAY_CHANGED )
					case SDL_WINDOWEVENT_DISPLAY_CHANGED:
						// window moved to another display: re-detect the
						// panel type and re-interpret the orientation
						orientationPanelIsPortrait = IN_OrientationDetectPanel();
						{
							int disp = SDL_GetWindowDisplayIndex( SDL_window );
							if ( disp >= 0 )
								IN_OrientationApply( SDL_GetDisplayOrientation( disp ) );
						}
						break;
#endif

					case SDL_WINDOWEVENT_MINIMIZED:
						Cvar_SetValue( "com_minimized", 1 );
						SNDDMA_Activate( qfalse );
#ifdef AURORA
						aurora_mceMinimized = qtrue; Aurora_Mce_Update();
#endif
						break;
					case SDL_WINDOWEVENT_RESTORED:
					case SDL_WINDOWEVENT_MAXIMIZED:
						Cvar_SetValue( "com_minimized", 0 );
						SNDDMA_Activate( qtrue );
#ifdef AURORA
						aurora_mceMinimized = qfalse; Aurora_Mce_Update();
#endif
						break;
					case SDL_WINDOWEVENT_FOCUS_LOST:
						Cvar_SetValue( "com_unfocused", 1 );
#ifdef AURORA
						aurora_mceUnfocused = qtrue; Aurora_Mce_Update();
#endif
						break;
					case SDL_WINDOWEVENT_FOCUS_GAINED:
						Cvar_SetValue( "com_unfocused", 0 );
#ifdef AURORA
						aurora_mceUnfocused = qfalse; Aurora_Mce_Update();
#endif
						break;
				}
				break;

#if defined( AURORA )
			case SDL_DISPLAYEVENT:
				if ( e.display.event == SDL_DISPLAYEVENT_ORIENTATION )
					IN_OrientationApply( (SDL_DisplayOrientation)e.display.data1 );
				break;
#endif

#if defined( AURORA )
			// Touch-as-mouse in the menu/console (stage 4).
			// SDL_HINT_TOUCH_MOUSE_EVENTS is forced to "0" in IN_Init()
			// precisely so SDL never ALSO synthesizes SDL_MOUSEMOTION/
			// BUTTON* out of these same finger events -- this handler is
			// the only consumer, no double clicks.
			case SDL_FINGERDOWN:
			case SDL_FINGERMOTION:
			case SDL_FINGERUP:
			{
				float px, py;
				int catcher = Key_GetCatcher();
				qboolean uiFocus, cinematicTap;

				// Touch-as-mouse stands in for a real mouse where the
				// interface itself has input focus (menu, console).
				// Gameplay touch is a separate, later task (touch_ui.md).
				// The intro cinematic is a third, easy-to-miss case: a tap
				// must produce the K_MOUSE1 press/release that interrupts
				// it, or the menu behind it is unreachable on touch-only
				// devices.
				uiFocus = ( catcher & ( KEYCATCH_UI | KEYCATCH_CONSOLE ) ) ? qtrue : qfalse;
				cinematicTap = ( !uiFocus && catcher == 0 && clc.state == CA_CINEMATIC ) ? qtrue : qfalse;

				if( !uiFocus && !cinematicTap )
				{
					// gameplay: the virtual gamepad overlay (touch_ui.md).
					// Cinematics (catcher == 0) go there too now - the
					// overlay owns the SKIP button; the trackpad's own
					// cinematicTap branch above stays for !AURORA builds.
#ifdef AURORA
					Aurora_TouchUI_FingerEvent( &e );
#endif
					break;
				}

				{
					int winW = 0, winH = 0;
					IN_GetActualWindowSize( &winW, &winH );
					px = e.tfinger.x * (float)winW;
					py = e.tfinger.y * (float)winH;
				}

				// The in-game menu's BACK button (touch UI) gets the first
				// claim: a hit queues K_ESCAPE (closing the menu) and the
				// finger's FINGERUP is swallowed with it, so the tap can
				// never ALSO click the trackpad below. Not this control's
				// event -> qfalse, the trackpad path is untouched.
				if( Aurora_TouchUI_MenuFingerEvent( &e ) )
					break;

				if( e.type == SDL_FINGERDOWN )
				{
					if( touchMouse.active )
						break; // one finger drives the pointer at a time

					touchMouse.active = qtrue;
					touchMouse.fingerId = e.tfinger.fingerId;
					touchMouse.lastX = px;
					touchMouse.lastY = py;
					touchMouse.totalDist = 0.0f;
					touchMouse.remX = touchMouse.remY = 0.0f;
				}
				else if( touchMouse.active && touchMouse.fingerId == e.tfinger.fingerId )
				{
					if( e.type == SDL_FINGERMOTION )
					{
						float ddx = px - touchMouse.lastX;
						float ddy = py - touchMouse.lastY;

						touchMouse.totalDist += sqrtf( ddx * ddx + ddy * ddy );
						touchMouse.lastX = px;
						touchMouse.lastY = py;

						// cinematic: tap-vs-drag bookkeeping only, no
						// cursor/motion forwarded
						if( !uiFocus )
							break;

						// trackpad: move by the finger's own delta (never
						// teleport), converted to the UI's 640x480 units in
						// float, carrying the sub-unit remainder across
						// events (jedi/quake3e) - slow drags are not lost
						// and the cursor no longer steps in whole units
						{
							int dux, duy;
							float fux, fuy;

							IN_TouchDeltaToUI( ddx, ddy, &fux, &fuy );
							touchMouse.remX += fux;
							touchMouse.remY += fuy;
							dux = (int)touchMouse.remX;
							duy = (int)touchMouse.remY;
							touchMouse.remX -= (float)dux;
							touchMouse.remY -= (float)duy;
							if( dux || duy )
								Com_QueueEvent( in_eventTime, SE_MOUSE, dux, duy, 0, NULL );
						}
					}
					else // SDL_FINGERUP
					{
						// tap (negligible total movement): click where the
						// cursor already is (uiFocus), or K_MOUSE1 to
						// interrupt the cinematic (cinematicTap). A real
						// drag does NOT click on release.
						if( touchMouse.totalDist < IN_TOUCH_TAP_THRESHOLD )
						{
							Com_QueueEvent( in_eventTime, SE_KEY, K_MOUSE1, qtrue, 0, NULL );
							Com_QueueEvent( in_eventTime, SE_KEY, K_MOUSE1, qfalse, 0, NULL );
						}
						touchMouse.active = qfalse;
					}
				}
				break;
			}
#endif // AURORA

			default:
				break;
		}
	}
}

/*
===============
IN_Frame
===============
*/
void IN_Frame( void )
{
	qboolean loading;

#ifdef AURORA
	mce_keepalive_pump();	// drives the MCE blanking-pause renewal timer
	Aurora_TouchUI_Frame();	// ships the current overlay to the renderer
#endif

	IN_JoyMove( );

	// If not DISCONNECTED (main menu) or ACTIVE (in game), we're loading
	loading = ( clc.state != CA_DISCONNECTED && clc.state != CA_ACTIVE );

	// update isFullscreen since it might of changed since the last vid_restart
	cls.glconfig.isFullscreen = Cvar_VariableIntegerValue( "r_fullscreen" ) != 0;

	if( !cls.glconfig.isFullscreen && ( Key_GetCatcher( ) & KEYCATCH_CONSOLE ) )
	{
		// Console is down in windowed mode
		IN_DeactivateMouse( cls.glconfig.isFullscreen );
	}
	else if( !cls.glconfig.isFullscreen && loading )
	{
		// Loading in windowed mode
		IN_DeactivateMouse( cls.glconfig.isFullscreen );
	}
	else if( !( SDL_GetWindowFlags( SDL_window ) & SDL_WINDOW_INPUT_FOCUS ) )
	{
		// Window not got focus
		IN_DeactivateMouse( cls.glconfig.isFullscreen );
	}
	else
		IN_ActivateMouse( cls.glconfig.isFullscreen );

	IN_ProcessEvents( );

	// Set event time for next frame to earliest possible time an event could happen
	in_eventTime = Sys_Milliseconds( );

	// In case we had to delay actual restart of video system
	if( ( vidRestartTime != 0 ) && ( vidRestartTime < Sys_Milliseconds( ) ) )
	{
		vidRestartTime = 0;
		Cbuf_AddText( "vid_restart\n" );
	}
}

/*
===============
IN_Init
===============
*/
#if defined( AURORA )

// 1 (default): follow real device orientation, keeping r_fboRotate synced
// to it on every SDL_DISPLAYEVENT_ORIENTATION. 0: leave r_fboRotate alone
// (manual debug mode)
static cvar_t *r_fboRotateAuto;

// Native panel shape (H > W = portrait phone panel; W > H = landscape
// tablet/monitor/TV). Determined once at startup and re-checked only when
// the window moves to a different display -- fbo_module.md "Типы дисплеев".
static qboolean orientationPanelIsPortrait = qtrue;

/*
===============
IN_OrientationDetectPanel

Native panel shape from the current display's native (desktop) mode --
NOT SDL_GetWindowSize()/SDL_GetDisplayUsableBounds(), both of which are
already transform-corrected by the compositor and would misidentify a
rotated portrait panel as landscape. Called once at startup and again on
SDL_WINDOWEVENT_DISPLAY_CHANGED. Never per-frame.
===============
*/
static qboolean IN_OrientationDetectPanel( void )
{
	SDL_DisplayMode mode;
	int display = SDL_window ? SDL_GetWindowDisplayIndex( SDL_window ) : 0;

	if ( display < 0 || SDL_GetCurrentDisplayMode( display, &mode ) != 0 )
	{
		Com_Printf( "%s failed: %s\n", __func__, SDL_GetError() );
		return orientationPanelIsPortrait; // keep previous guess
	}

	return ( mode.h > mode.w ) ? qtrue : qfalse;
}

/*
===============
IN_OrientationMap

SDL_DisplayOrientation -> wl_output_transform for a landscape game
(this port), reinterpreted for the panel's native shape. Table from
fbo_module.md "Маппинг ориентаций под ориентацию игры":

  SDL orientation      | portrait panel | landscape panel
  ---------------------|----------------|----------------
  LANDSCAPE            | 90             | 0
  LANDSCAPE_FLIPPED    | 270            | 180
  PORTRAIT             | 270            | 180
  PORTRAIT_FLIPPED     | 90             | 0

Returns -1 for SDL_ORIENTATION_UNKNOWN (caller must ignore, not guess).
===============
*/
static int IN_OrientationMap( SDL_DisplayOrientation orientation, qboolean portraitPanel )
{
	switch ( orientation )
	{
		case SDL_ORIENTATION_LANDSCAPE:
			return portraitPanel ? WL_OUTPUT_TRANSFORM_90  : WL_OUTPUT_TRANSFORM_NORMAL;
		case SDL_ORIENTATION_LANDSCAPE_FLIPPED:
			return portraitPanel ? WL_OUTPUT_TRANSFORM_270 : WL_OUTPUT_TRANSFORM_180;
		case SDL_ORIENTATION_PORTRAIT:
			return portraitPanel ? WL_OUTPUT_TRANSFORM_270 : WL_OUTPUT_TRANSFORM_180;
		case SDL_ORIENTATION_PORTRAIT_FLIPPED:
			return portraitPanel ? WL_OUTPUT_TRANSFORM_90  : WL_OUTPUT_TRANSFORM_NORMAL;
		default:
			return -1;
	}
}

/*
===============
IN_OrientationApply

Feeds one real-orientation sample into the FBO module and the
compositor. Called at startup (primed) and on every
SDL_DISPLAYEVENT_ORIENTATION -- never per-frame.

r_fboRotate is the cvar the renderer's FBO module reads; the same
wl_output_transform value goes to wl_surface_set_buffer_transform().
rtcw's FBO module has no legacy 180 flip, so no quad/cvar offset is
applied (unlike quake3e's QUAD_ROTATE_OFFSET).
===============
*/
static void IN_OrientationApply( SDL_DisplayOrientation orientation )
{
	int transform;
	SDL_SysWMinfo wmInfo;
	struct wl_surface *surface;

	transform = IN_OrientationMap( orientation, orientationPanelIsPortrait );
	if ( transform < WL_OUTPUT_TRANSFORM_NORMAL || transform > WL_OUTPUT_TRANSFORM_270 )
	{
		Com_Printf( "%s: SDL_ORIENTATION_UNKNOWN, ignored\n", __func__ );
		return;
	}

	Com_Printf( "%s: panel=%s sdlOrientation=%i -> wl_output_transform=%i, r_fboRotate=%i (r_fboRotateAuto=%i)\n",
		__func__, orientationPanelIsPortrait ? "portrait" : "landscape",
		(int)orientation, transform, transform, r_fboRotateAuto->integer );

	if ( r_fboRotateAuto->integer )
	{
		Cvar_SetValue( "r_fboRotate", transform );
	}

	if ( !SDL_window )
		return;

	SDL_VERSION( &wmInfo.version );
	if ( !SDL_GetWindowWMInfo( SDL_window, &wmInfo ) )
	{
		Com_Printf( "%s: SDL_GetWindowWMInfo failed: %s\n", __func__, SDL_GetError() );
		return;
	}
	if ( wmInfo.subsystem != SDL_SYSWM_WAYLAND )
	{
		Com_Printf( "%s: not running under Wayland (subsystem %i)\n", __func__, (int)wmInfo.subsystem );
		return;
	}

	surface = wmInfo.info.wl.surface;
	if ( !surface )
	{
		Com_Printf( "%s: SDL_GetWindowWMInfo() returned no wl_surface\n", __func__ );
		return;
	}

	// transform was range-checked above -- an out-of-enum value here would
	// be a protocol error (invalid_transform) and an instant disconnect.
	wl_surface_set_buffer_transform( surface, transform );
	wl_surface_commit( surface );
}

/*
===============
IN_OrientationInit

Primes panel type and orientation at startup -- called once from
IN_Init(), after the window exists.
===============
*/
static void IN_OrientationInit( void )
{
	int display;
	SDL_DisplayOrientation orientation;

	r_fboRotateAuto = Cvar_Get( "r_fboRotateAuto", "1", CVAR_ARCHIVE );

	orientationPanelIsPortrait = IN_OrientationDetectPanel();

	display = SDL_window ? SDL_GetWindowDisplayIndex( SDL_window ) : 0;
	orientation = ( display >= 0 ) ? SDL_GetDisplayOrientation( display ) : SDL_ORIENTATION_UNKNOWN;

	Com_Printf( "IN_OrientationInit: panel=%s startOrientation=%i\n",
		orientationPanelIsPortrait ? "portrait" : "landscape", (int)orientation );

	IN_OrientationApply( orientation );
}

#endif // AURORA

/*
===============================================================================
Input coordinate transform for rotated/scaled output (stage 4)

SDL delivers touch/mouse coordinates in WINDOW pixel space (top-left origin,
y down). The FBO module (renderergles3/gles3_post.c, stages 2/3) draws the
game into an offscreen buffer of its own size and blits it onto the window
rotated by r_fboRotate and scaled/letterboxed to fit. After that the window
and buffer axes generally no longer agree -- at 90/270 they are swapped --
so raw window coordinates no longer point at the buffer pixel the user is
looking at. This corrects that once, where window coordinates enter the
engine (SDL_MOUSEMOTION deltas, and SDL_FINGER* under AURORA).

The rotation inverted here is r_fboRotate itself -- the exact value the
FBO module indexes its rotation_mats[] with (rtcw's FBO module has no
hidden flip, unlike quake3e's QUAD_ROTATE_OFFSET case).

Buffer size: cls.glconfig.vidWidth/vidHeight -- this is the FBO content
size (the renderer overwrote glConfig with it), the same number the VMs
layout against. Window size: SDL_GetWindowSize() -- the window is never
rotated by the compositor, and a real resize goes through vid_restart
anyway.
===============================================================================
*/

static cvar_t *in_debugTransform;      // CVAR_TEMP: log the first transformed events
static int     in_debugTransformCount;

// Computes the current rotation and the window<->buffer scale/letterbox it
// implies, mirroring gles3_fbo_update_letterbox()'s math closely enough to
// invert it -- reading only cvars/sizes, never renderer-internal state.
// Called fresh for every transformed coordinate: cheap, and always in step
// with a live r_fboRotate/r_fboScale change mid-gesture.
static void IN_GetViewportTransform( int *outRotation, float *outScaleX, float *outScaleY,
	int *outBiasX, int *outBiasY, int *outMainW, int *outMainH )
{
	int windowW = 0, windowH = 0;
	int mainW, mainH, effW, effH;
	int rotation;
	qboolean rotated;
	int biasX = 0, biasY = 0;
	float scaleX, scaleY;

	if ( SDL_window )
		IN_GetActualWindowSize( &windowW, &windowH );
	if ( windowW <= 0 ) windowW = 1;
	if ( windowH <= 0 ) windowH = 1;

	rotation = Cvar_VariableIntegerValue( "r_fboRotate" );
	if ( rotation < 0 ) rotation = 0;
	if ( rotation > 3 ) rotation = 3;

	mainW = cls.glconfig.vidWidth;
	mainH = cls.glconfig.vidHeight;
	if ( mainW <= 0 ) mainW = windowW;
	if ( mainH <= 0 ) mainH = windowH;

	rotated = ( rotation == 1 || rotation == 3 ) ? qtrue : qfalse;
	effW = rotated ? mainH : mainW;
	effH = rotated ? mainW : mainH;
	if ( effW <= 0 ) effW = 1;
	if ( effH <= 0 ) effH = 1;

	if ( windowW == effW && windowH == effH )
	{
		// exact fit (the common rotation-only case): no letterbox, no
		// scale -- this is what makes rotation 0 / scale 1.0 an exact
		// identity transform below
		scaleX = scaleY = 1.0f;
	}
	else
	{
		// mirrors gles3_fbo_update_letterbox(): uniform aspect fit, bars
		// on the mismatched axis
		float windowAspect  = (float)windowW / (float)windowH;
		float contentAspect = (float)effW / (float)effH;
		float scale;

		if ( windowAspect >= contentAspect )
		{
			scale = (float)windowH / (float)effH;
			biasX = (int)( ( windowW - scale * (float)effW ) / 2.0f );
		}
		else
		{
			scale = (float)windowW / (float)effW;
			biasY = (int)( ( windowH - scale * (float)effH ) / 2.0f );
		}
		scaleX = scaleY = scale;
	}

	if ( scaleX <= 0.0f ) scaleX = 1.0f;
	if ( scaleY <= 0.0f ) scaleY = 1.0f;

	*outRotation = rotation;
	*outScaleX = scaleX;
	*outScaleY = scaleY;
	*outBiasX = biasX;
	*outBiasY = biasY;
	*outMainW = mainW;
	*outMainH = mainH;
}

// Window pixel (wx,wy) -> buffer pixel (bx,by), top-left origin, y down.
// Derivation: the FBO vertex shader maps buffer texcoord t to on-screen NDC
// n via n = rotation_mats[r] * (2t-1), UV untouched. With f the window pixel
// as a 0..1 fraction of the letterboxed viewport (f=0 top/left), n.x=2f.x-1,
// n.y=1-2f.y; inverting rotation_mats[r] (a pure rotation, inverse is
// rotation_mats[(4-r)%4]) collapses to the four closed-form cases below.
// Letterbox bars (point outside the rotated footprint) clamp to the nearest
// buffer edge rather than being dropped.
static void IN_TransformWindowPoint( float wx, float wy, int *bx, int *by )
{
	int rotation, mainW, mainH, biasX, biasY;
	float scaleX, scaleY, fx, fy, tx, ty;
	float vw, vh;

	IN_GetViewportTransform( &rotation, &scaleX, &scaleY, &biasX, &biasY, &mainW, &mainH );

	{
		int windowW = 0, windowH = 0;
		if ( SDL_window )
			IN_GetActualWindowSize( &windowW, &windowH );
		vw = (float)windowW - 2.0f * (float)biasX;
		vh = (float)windowH - 2.0f * (float)biasY;
	}
	if ( vw <= 0.0f ) vw = 1.0f;
	if ( vh <= 0.0f ) vh = 1.0f;

	fx = ( wx - (float)biasX ) / vw;
	fy = ( wy - (float)biasY ) / vh;
	if ( fx < 0.0f ) fx = 0.0f; else if ( fx > 1.0f ) fx = 1.0f;
	if ( fy < 0.0f ) fy = 0.0f; else if ( fy > 1.0f ) fy = 1.0f;

	switch ( rotation )
	{
		default:
		case 0: tx = fx;        ty = fy;        break;
		case 1: tx = 1.0f - fy; ty = fx;        break;
		case 2: tx = 1.0f - fx; ty = 1.0f - fy; break;
		case 3: tx = fy;        ty = 1.0f - fx; break;
	}

	if ( bx )
	{
		int v = (int)( tx * (float)mainW );
		if ( v < 0 ) v = 0; else if ( v >= mainW ) v = mainW - 1;
		*bx = v;
	}
	if ( by )
	{
		int v = (int)( ty * (float)mainH );
		if ( v < 0 ) v = 0; else if ( v >= mainH ) v = mainH - 1;
		*by = v;
	}

	if ( in_debugTransform && in_debugTransform->integer && in_debugTransformCount < 16 )
	{
		in_debugTransformCount++;
		Com_Printf( "in_transform point: in (%.1f,%.1f) -> out (%d,%d) rot=%d scale=%.3f bias=%d,%d\n",
			wx, wy, bx ? *bx : -1, by ? *by : -1, rotation, scaleX, biasX, biasY );
	}
}

// Window pixel DELTA (dwx,dwy) -> buffer pixel delta (dbx,dby). Deltas are
// vectors: letterbox bias is a translation and drops out, leaving rotation
// and the per-axis scale from IN_GetViewportTransform() -- the linear part
// of the point transform above.
static void IN_TransformWindowDelta( int dwx, int dwy, int *dbx, int *dby )
{
	int rotation, mainW, mainH, biasX, biasY;
	float scaleX, scaleY, fdx, fdy;

	IN_GetViewportTransform( &rotation, &scaleX, &scaleY, &biasX, &biasY, &mainW, &mainH );

	fdx = (float)dwx / scaleX;
	fdy = (float)dwy / scaleY;

	switch ( rotation )
	{
		default:
		case 0: if ( dbx ) *dbx = (int)fdx;         if ( dby ) *dby = (int)fdy;         break;
		case 1: if ( dbx ) *dbx = (int)( -fdy );    if ( dby ) *dby = (int)fdx;         break;
		case 2: if ( dbx ) *dbx = (int)( -fdx );    if ( dby ) *dby = (int)( -fdy );    break;
		case 3: if ( dbx ) *dbx = (int)fdy;         if ( dby ) *dby = (int)( -fdx );    break;
	}

	if ( in_debugTransform && in_debugTransform->integer && in_debugTransformCount < 16 )
	{
		in_debugTransformCount++;
		Com_Printf( "in_transform delta: in (%d,%d) -> out (%d,%d) rot=%d scale=%.3f\n",
			dwx, dwy, dbx ? *dbx : 0, dby ? *dby : 0, rotation, scaleX );
	}
}

#if defined( AURORA )
static cvar_t *in_touchSensitivity;    // menu trackpad speed, 1.0 = cursor follows the finger 1:1

// Window pixel DELTA -> UI cursor delta in 640x480 virtual units, in float.
// The UI adds SE_MOUSE deltas straight to its virtual cursor
// (ui_main.c _UI_MouseEvent), so buffer pixels must be divided by the UI's
// own per-axis scale (ui_main.c _UI_Init: ui_fixedAspect -> uniform by the
// constrained axis, else per-axis stretch) - otherwise the 2400x1080 buffer
// makes the cursor run 2-4x faster than the finger, anisotropically.
static void IN_TouchDeltaToUI( float dwx, float dwy, float *dux, float *duy )
{
	int rotation, mainW, mainH, biasX, biasY;
	float scaleX, scaleY, fdx, fdy, bdx, bdy, sx, sy;
	float w = (float)cls.glconfig.vidWidth;
	float h = (float)cls.glconfig.vidHeight;
	float sens = in_touchSensitivity ? in_touchSensitivity->value : 1.0f;

	IN_GetViewportTransform( &rotation, &scaleX, &scaleY, &biasX, &biasY, &mainW, &mainH );

	fdx = dwx / scaleX;
	fdy = dwy / scaleY;

	switch ( rotation )
	{
		default:
		case 0: bdx =  fdx; bdy =  fdy; break;
		case 1: bdx = -fdy; bdy =  fdx; break;
		case 2: bdx = -fdx; bdy = -fdy; break;
		case 3: bdx =  fdy; bdy = -fdx; break;
	}

	if ( w < 1.0f ) w = 1.0f;
	if ( h < 1.0f ) h = 1.0f;

	if ( Cvar_VariableIntegerValue( "ui_fixedAspect" ) )
	{
		sx = sy = ( w * 480.0f > h * 640.0f ) ? h / 480.0f : w / 640.0f;
	}
	else
	{
		sx = w / 640.0f;
		sy = h / 480.0f;
	}

	if ( sens <= 0.0f ) sens = 1.0f;

	*dux = bdx / sx * sens;
	*duy = bdy / sy * sens;
}
#endif

// console self-test: "in_testpoint <wx> <wy>" / "in_testdelta <dx> <dy>"
static void IN_TestPoint_f( void )
{
	float wx, wy;
	int bx, by;

	if ( Cmd_Argc() < 3 )
	{
		Com_Printf( "usage: in_testpoint <wx> <wy>\n" );
		return;
	}
	wx = atof( Cmd_Argv( 1 ) );
	wy = atof( Cmd_Argv( 2 ) );
	IN_TransformWindowPoint( wx, wy, &bx, &by );
	Com_Printf( "in_testpoint: window (%.1f,%.1f) -> buffer (%d,%d)\n", wx, wy, bx, by );
}

#if defined( AURORA )
// touchui_down/motion/up <x> <y> - synthetic finger, normalized 0..1 window
static void Aurora_TouchUI_TestFingerCmd( int type )
{
	float fx = ( Cmd_Argc() > 1 ) ? atof( Cmd_Argv( 1 ) ) : 0.5f;
	float fy = ( Cmd_Argc() > 2 ) ? atof( Cmd_Argv( 2 ) ) : 0.5f;

	Aurora_TouchUI_TestFinger( type, fx, fy );
	Com_Printf( "touchui_test: type=%d at (%.3f,%.3f)\n", type, fx, fy );
}
static void Aurora_TouchUI_TestDown_f( void )   { Aurora_TouchUI_TestFingerCmd( SDL_FINGERDOWN ); }
static void Aurora_TouchUI_TestMotion_f( void ) { Aurora_TouchUI_TestFingerCmd( SDL_FINGERMOTION ); }
static void Aurora_TouchUI_TestUp_f( void )     { Aurora_TouchUI_TestFingerCmd( SDL_FINGERUP ); }
#endif

static void IN_TestDelta_f( void )
{
	int dx, dy, dbx, dby;

	if ( Cmd_Argc() < 3 )
	{
		Com_Printf( "usage: in_testdelta <dx> <dy>\n" );
		return;
	}
	dx = atoi( Cmd_Argv( 1 ) );
	dy = atoi( Cmd_Argv( 2 ) );
	IN_TransformWindowDelta( dx, dy, &dbx, &dby );
	Com_Printf( "in_testdelta: window (%d,%d) -> buffer (%d,%d)\n", dx, dy, dbx, dby );
}


void IN_Init( void *windowData )
{
	int appState;

	if( !SDL_WasInit( SDL_INIT_VIDEO ) )
	{
		Com_Error( ERR_FATAL, "IN_Init called before SDL_Init( SDL_INIT_VIDEO )" );
		return;
	}

	SDL_window = (SDL_Window *)windowData;

	Com_DPrintf( "\n------- Input Initialization -------\n" );

	in_keyboardDebug = Cvar_Get( "in_keyboardDebug", "0", CVAR_ARCHIVE );

	in_debugTransform = Cvar_Get( "in_debugTransform", "0", CVAR_TEMP );
	{
		// IN_Init runs per renderer (GLimp_Init), register once
		static qboolean testCmdsRegistered = qfalse;
		if ( !testCmdsRegistered )
		{
			testCmdsRegistered = qtrue;
			Cmd_AddCommand( "in_testpoint", IN_TestPoint_f );
			Cmd_AddCommand( "in_testdelta", IN_TestDelta_f );
		}
	}

#if defined( AURORA )
	// SDL_FINGER* are handled directly in IN_ProcessEvents(); SDL's own
	// touch->mouse synthesis must stay off or every tap fires twice
	SDL_SetHint( SDL_HINT_TOUCH_MOUSE_EVENTS, "0" );
	Com_Memset( &touchMouse, 0, sizeof( touchMouse ) );
	in_touchSensitivity = Cvar_Get( "in_touchSensitivity", "1.3", CVAR_ARCHIVE );
#endif

	// mouse variables
	in_mouse = Cvar_Get( "in_mouse", "1", CVAR_ARCHIVE );
	in_nograb = Cvar_Get( "in_nograb", "0", CVAR_ARCHIVE );

	in_joystick = Cvar_Get( "in_joystick", "0", CVAR_ARCHIVE|CVAR_LATCH );
	in_joystickThreshold = Cvar_Get( "joy_threshold", "0.15", CVAR_ARCHIVE );

	SDL_StartTextInput( );

	mouseAvailable = ( in_mouse->value != 0 );
	IN_DeactivateMouse( Cvar_VariableIntegerValue( "r_fullscreen" ) != 0 );

	appState = SDL_GetWindowFlags( SDL_window );
	Cvar_SetValue( "com_unfocused",	!( appState & SDL_WINDOW_INPUT_FOCUS ) );
	Cvar_SetValue( "com_minimized", appState & SDL_WINDOW_MINIMIZED );

#ifdef AURORA
	// Display must not blank while the game is in the foreground.
	// mce_keepalive_init() logs one line and stays inert when MCE is
	// absent from the system bus (e.g. on a desktop host).
	mce_keepalive_init();
	aurora_mceMinimized  = ( appState & SDL_WINDOW_MINIMIZED ) ? qtrue : qfalse;
	aurora_mceUnfocused  = ( appState & SDL_WINDOW_INPUT_FOCUS ) ? qfalse : qtrue;
	aurora_mceBackground = qfalse;
	Aurora_Mce_Update();
#endif

	IN_InitJoystick( );

#if defined( AURORA )
	IN_OrientationInit( );
	Aurora_TouchUI_Init();

	{
		static qboolean touchTestCmdsRegistered = qfalse;
		if ( !touchTestCmdsRegistered )
		{
			touchTestCmdsRegistered = qtrue;
			Cmd_AddCommand( "touchui_down", Aurora_TouchUI_TestDown_f );
			Cmd_AddCommand( "touchui_motion", Aurora_TouchUI_TestMotion_f );
			Cmd_AddCommand( "touchui_up", Aurora_TouchUI_TestUp_f );
		}
	}
#endif

	Com_DPrintf( "------------------------------------\n" );
}

/*
===============
IN_Shutdown
===============
*/
void IN_Shutdown( void )
{
#ifdef AURORA
	Aurora_TouchUI_Shutdown();

	// Cancels the blanking pause and disconnects (IN_Init reconnects).
	mce_keepalive_shutdown();
#endif

	SDL_StopTextInput( );

	IN_DeactivateMouse( Cvar_VariableIntegerValue( "r_fullscreen" ) != 0 );
	mouseAvailable = qfalse;

	IN_ShutdownJoystick( );

	SDL_window = NULL;
}

/*
===============
IN_Restart
===============
*/
void IN_Restart( void )
{
	IN_ShutdownJoystick( );
	IN_Init( SDL_window );
}
