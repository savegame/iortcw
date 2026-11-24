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

// Aurora touch-UI - engine-facing half (port stage "Тач-UI (виртуальный
// геймпад)", gameport/docs/touch_ui.md; research in
// research/touch_ui_research.md). C port of jedi's gles3_touchui.cpp.
//
// This file is the ONLY bridge between the engine world (tr_local.h) and
// the ImGui-drawing world (gles3_touchui_draw.h/.cpp, which must never see
// tr_local.h - GL_* name collisions with gl_gles3_compat.h). It does no
// drawing itself: it stores the client's latest overlay (received via
// refexport_t::Aurora_SetTouchOverlay) and, once a frame, repackages it
// into the plain struct gles3_touchui_draw.cpp understands, with zero GL
// calls of its own.
//
// Coordinates are already WINDOW pixels by the time they reach here - the
// client (code/sdl/sdl_touchui.c) does the rotation transform itself.

#include "tr_local.h"
#include "gles3_touchui.h"
#include "gles3_touchui_draw.h"

static auroraTouchOverlay_t aurora_touchOverlay;
static qboolean aurora_touchOverlayValid = qfalse;

void Aurora_TouchUI_SetOverlay( const auroraTouchOverlay_t *overlay )
{
	if ( !overlay || ( overlay->numButtons <= 0 && !overlay->stick ) )
	{
		aurora_touchOverlayValid = qfalse;
		return;
	}

	aurora_touchOverlay = *overlay;
	aurora_touchOverlayValid = qtrue;
}

void Aurora_TouchUI_Draw( void )
{
	AuroraTouchDrawFrame frame;
	int windowW, windowH;
	int i;

	if ( !aurora_touchOverlayValid )
	{
		return;
	}

	// the real window size lives in the FBO module (gles3_post.c) -
	// glConfig.vidWidth/vidHeight are the FBO content size since stage 2
	gles3_FBO_GetWindowSize( &windowW, &windowH );

	// Laid out for a window size we no longer have (rotation/resize raced
	// the client's next Aurora_TouchUI_Frame() call) - skip this one frame;
	// the client re-lays-out and re-sends every frame regardless.
	if ( aurora_touchOverlay.windowWidth != windowW ||
		aurora_touchOverlay.windowHeight != windowH )
	{
		return;
	}

	Com_Memset( &frame, 0, sizeof( frame ) );
	frame.windowWidth  = aurora_touchOverlay.windowWidth;
	frame.windowHeight = aurora_touchOverlay.windowHeight;
	frame.alpha        = aurora_touchOverlay.alpha;
	frame.pixelsPerMm  = aurora_touchOverlay.pixelsPerMm;
	frame.transform    = aurora_touchOverlay.transform;

	// The draw-side array must hold every button the client can send, or the
	// last ones are silently dropped here while still being hit-tested on the
	// client side.
#if AURORA_TOUCH_DRAW_MAX_BUTTONS < AURORA_TOUCH_MAX_BUTTONS
#error "AURORA_TOUCH_DRAW_MAX_BUTTONS must be >= AURORA_TOUCH_MAX_BUTTONS"
#endif

	frame.numButtons = aurora_touchOverlay.numButtons;
	if ( frame.numButtons > AURORA_TOUCH_DRAW_MAX_BUTTONS )
	{
		frame.numButtons = AURORA_TOUCH_DRAW_MAX_BUTTONS;
	}
	for ( i = 0; i < frame.numButtons; i++ )
	{
		frame.buttons[i].x          = aurora_touchOverlay.buttons[i].x;
		frame.buttons[i].y          = aurora_touchOverlay.buttons[i].y;
		frame.buttons[i].radius     = aurora_touchOverlay.buttons[i].radius;
		frame.buttons[i].halfWidth  = aurora_touchOverlay.buttons[i].halfWidth;
		frame.buttons[i].halfHeight = aurora_touchOverlay.buttons[i].halfHeight;
		frame.buttons[i].icon       = aurora_touchOverlay.buttons[i].icon;
		frame.buttons[i].label      = aurora_touchOverlay.buttons[i].label;
		frame.buttons[i].pressed    = aurora_touchOverlay.buttons[i].pressed;
		frame.buttons[i].disabled   = aurora_touchOverlay.buttons[i].disabled;
	}

	frame.stick       = aurora_touchOverlay.stick;
	frame.stickBaseX  = aurora_touchOverlay.stickBaseX;
	frame.stickBaseY  = aurora_touchOverlay.stickBaseY;
	frame.stickKnobX  = aurora_touchOverlay.stickKnobX;
	frame.stickKnobY  = aurora_touchOverlay.stickKnobY;
	frame.stickRadius = aurora_touchOverlay.stickRadius;

	Aurora_TouchUI_RenderFrame( &frame );
}

void Aurora_TouchUI_Shutdown( void )
{
	Aurora_TouchUI_ShutdownDraw();
	aurora_touchOverlayValid = qfalse;
}
