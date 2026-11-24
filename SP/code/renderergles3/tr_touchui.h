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

#include "tr_touchui_icons.h"

// Aurora touch-UI (port stage "Тач-UI (виртуальный геймпад)",
// gameport/docs/touch_ui.md): the cross-module contract between the client
// (code/sdl/sdl_touchui.c - owns the layout, the per-finger hit-test and the
// action calls) and the renderer (renderergles3/gles3_touchui.c - only draws
// what it is handed). refexport_t (tr_public.h) carries a function pointer
// the client calls once a frame with a pointer to one of these; opengl1
// never populates that pointer, so the client guards every call.
//
// Deliberately dependency-free (no q_shared.h, no engine types) so it can be
// included from the client, from tr_public.h and from the renderer's
// ImGui-facing translation unit alike.
//
// Coordinates are WINDOW pixels (what SDL_GetWindowSize()/glViewport() use
// for the final blit), NOT the game's logical/FBO "content" space
// (glConfig.vidWidth/vidHeight). The client carries the rotation transform
// (r_fboRotate) and converts every point before filling this struct, so the
// renderer just draws circles where it's told to.
//
// Every icon element is a circle on purpose: a circle's on-screen radius is
// rotation-invariant, so only its CENTER POINT needs the window<->content
// transform.

#define AURORA_TOUCH_MAX_BUTTONS 18

typedef struct {
	float				x, y;			// window px, centre
	float				radius;			// window px - circle radius, used whenever the button
									// is a circle: label == NULL (icon glyph) OR label != NULL
									// with radius > 0 (round letter button, "G"/"K")
	float				halfWidth;		// window px - capsule half-extents (VISUAL-local, i.e.
	float				halfHeight;		// pre-rotation), used when label != NULL && radius <= 0
	auroraTouchIcon_t	icon;			// used only by a circle without a label (label == NULL,
									// radius > 0); ignored by the renderer when label != NULL
	const char			*label;			// NULL: circle with the `icon` procedural glyph.
									// Non-NULL + radius > 0: circle with this text centred
									// (grenade's "G", kick's "K"). Non-NULL + radius <= 0:
									// rounded-rect capsule with this text centred - a static
									// string literal (e.g. "G"/"K"/"SAVE"/"LOAD"/"SKIP"), so
									// the pointer stays valid forever
	int					pressed;		// 1 while a finger holds it (or it is latched)
	int					disabled;		// 1: draw muted (action currently not allowed)
} auroraTouchButton_t;

typedef struct auroraTouchOverlay_s {
	int		windowWidth, windowHeight;	// window size this frame was laid out for
	float	pixelsPerMm;				// for the renderer's stroke-thickness scaling
	float	alpha;						// 0..1 overlay opacity (cl_touchUIAlpha)
	int		transform;					// WL_OUTPUT_TRANSFORM_* (0/1/2/3) == r_fboRotate: rotates
									// icon shapes and label glyphs, positions are already
									// window-space

	int					numButtons;
	auroraTouchButton_t	buttons[AURORA_TOUCH_MAX_BUTTONS];

	int		stick;						// 1 while the floating stick is shown
	float	stickBaseX, stickBaseY;		// window px, where the finger landed
	float	stickKnobX, stickKnobY;		// window px, clamped to stickRadius
	float	stickRadius;				// window px
} auroraTouchOverlay_t;
