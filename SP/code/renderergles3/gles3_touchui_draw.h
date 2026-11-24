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

// Aurora touch-UI, ImGui-facing half (gles3_touchui_draw.cpp).
//
// This header (and its .cpp) must NEVER include tr_local.h: tr_local.h
// pulls in gl_gles3_compat.h, which redefines gl*/GL_* names, while imgui's
// OpenGL3 backend includes the real <GLES3/gl3.h> - the two must never meet
// in one translation unit. gles3_touchui.c is the only bridge between the
// worlds, passing plain-old-data across.
//
// Coordinates here are WINDOW pixels already (see tr_touchui.h's comment).
// Icon SHAPES are drawn as offsets from their own centre in visual/landscape
// local axes; `transform` (WL_OUTPUT_TRANSFORM_* == r_fboRotate) rotates
// those offsets before drawing. Label text is laid out upright on the
// button's centre and its emitted vertices rotated about the same centre,
// so glyphs turn together with the button at any `transform`.

#include "tr_touchui_icons.h"

#define AURORA_TOUCH_DRAW_MAX_BUTTONS 18	// keep >= AURORA_TOUCH_MAX_BUTTONS (tr_touchui.h), checked in gles3_touchui.c

typedef struct {
	float				x, y, radius;	// window px - circle radius, used whenever the button
										// is a circle: label == NULL (icon glyph) OR
										// label != NULL with radius > 0 (round letter button)
	float				halfWidth;		// window px - capsule half-extents (VISUAL-local,
	float				halfHeight;		// pre-rotation), used when label != NULL && radius <= 0
	auroraTouchIcon_t	icon;			// used only by a circle without a label
										// (label == NULL, radius > 0); ignored otherwise
	const char			*label;			// NULL: circle with the procedural icon glyph.
										// Non-NULL + radius > 0: circle with the text centred.
										// Non-NULL + radius == 0: rounded-rect capsule with
										// the text centred
	int					pressed;
	int					disabled;
} AuroraTouchButtonDraw;

typedef struct {
	int		windowWidth, windowHeight;
	float	alpha;
	float	pixelsPerMm;
	int		transform;	// WL_OUTPUT_TRANSFORM_* (0/1/2/3) - rotates icon shapes and
						// label glyphs; positions are already window-space

	int						numButtons;
	AuroraTouchButtonDraw	buttons[AURORA_TOUCH_DRAW_MAX_BUTTONS];

	int		stick;
	float	stickBaseX, stickBaseY;
	float	stickKnobX, stickKnobY;
	float	stickRadius;
} AuroraTouchDrawFrame;

// Draws *frame with a private ImGui context (created lazily on first use)
// straight into whichever framebuffer is currently bound - the caller
// (gles3_touchui.c) is responsible for that being the real window
// framebuffer, viewport already covering it.
#ifdef __cplusplus
extern "C" {
#endif

void Aurora_TouchUI_RenderFrame( const AuroraTouchDrawFrame *frame );

// Destroys the private ImGui context and its GL objects, if created.
void Aurora_TouchUI_ShutdownDraw( void );

#ifdef __cplusplus
}
#endif
