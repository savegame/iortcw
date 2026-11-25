/*
===========================================================================
Return to Castle Wolfenstein single player GPL Source Code
Copyright (C) 1999-2010 id Software LLC, a ZeniMax Media company.

This file is part of the Return to Castle Wolfenstein single player GPL Source Code (RTCW SP Source Code).

RTCW SP Source Code is free software: you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation, either version 3 of the License, or
(at your option) any later version.
===========================================================================
*/

#pragma once

// Aurora touch-UI (port stage "Тач-UI (виртуальный геймпад)",
// gameport/docs/touch_ui.md) - the gameplay-only virtual gamepad overlay:
// a floating left-half stick, a right-half camera pad (emulates the mouse)
// and action buttons that call the engine's real +action commands (never
// key emulation - see research/touch_ui_research.md п.2). Menu/console
// touch is the separate stage-4 trackpad in sdl_input.c.
//
// Implemented in sdl_touchui.c: it owns its layout (millimetres of physical
// DPI -> window px), its per-fingerId state machines and its own cvars.
// sdl_input.c only routes SDL events into it and calls it once a frame.

#include "../renderergles3/tr_touchui.h"

// SDL_Event is only referenced by pointer below; the includers already have
// SDL.h (cl_input.c via sys_local.h's SDL includes, sdl_input.c directly)
union SDL_Event;

// IN_Init/IN_Shutdown (sdl_input.c)
void Aurora_TouchUI_Init( void );
void Aurora_TouchUI_Shutdown( void );

// Once a frame, from IN_Frame() - refreshes the layout, applies the
// physical-input-displaces-touch-ui rule and ships the current overlay to
// the renderer (re.Aurora_SetTouchOverlay, tr_public.h).
void Aurora_TouchUI_Frame( void );

// SDL_FINGERDOWN/MOTION/UP, gameplay/cinematic only - the caller
// (IN_ProcessEvents) already excludes the KEYCATCH_UI/CONSOLE (menu) case,
// which stays on the stage-4 trackpad path.
void Aurora_TouchUI_FingerEvent( const union SDL_Event *ev );

// SDL_FINGERDOWN/UP, in-game menu only (CA_ACTIVE + KEYCATCH_UI - the
// menu/console branch of IN_ProcessEvents calls this BEFORE its touchMouse
// trackpad). qtrue: consumed - a FINGERDOWN inside the BACK capsule (a
// SAVE/LOAD-shaped capsule centred on the TB_MENU gameplay spot, top-left)
// queued K_ESCAPE down/up, closing the menu; the owning finger's FINGERUP
// is swallowed too, so the tap can never also surface as a trackpad
// K_MOUSE1 click. qfalse: not this control's event, the trackpad handling
// continues untouched.
qboolean Aurora_TouchUI_MenuFingerEvent( const union SDL_Event *ev );

// A genuine physical mouse/keyboard event was just processed - hide the
// overlay until the screen is touched again.
void Aurora_TouchUI_NotePhysicalInput( void );

// SDL_JOYDEVICEADDED / SDL_JOYDEVICEREMOVED - re-evaluates whether a
// gamepad is currently connected.
void Aurora_TouchUI_NoteJoystickChange( void );

// The virtual stick's continuous move - called once per usercmd from
// CL_AuroraTouchMove() (code/client/cl_input.c).
//
// Returns qfalse (leaving the outputs untouched) when no finger holds the
// stick or it is inside its dead zone. On qtrue: *forwardmove/*rightmove are
// -127..127, dead-zone-rescaled and curve-shaped; *walking follows
// AURORA_STICK_RUN_FRACTION (sdl_stickmath.h).
qboolean Aurora_TouchUI_GetMove( int *forwardmove, int *rightmove, qboolean *walking );

// Live cache of the current buffer transform == r_fboRotate (the renderer's
// quad rotation). Implemented in sdl_input.c (which resolves orientation
// events) - the touch module needs the same value to convert absolute touch
// points and to synthesise camera-pad mouse deltas through the identical
// rotation table.
int Aurora_TouchUI_GetTransform( void );

// The SDL window handle IN_Init was given.
struct SDL_Window *Aurora_TouchUI_GetWindow( void );

// Host-side self-test (AURORA builds only): inject a synthetic finger event
// (normalized 0..1 window coords) - console commands touchui_down/motion/up.
void Aurora_TouchUI_TestFinger( int type, float fx, float fy );
