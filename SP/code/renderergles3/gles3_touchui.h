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

// Aurora touch-UI, engine-facing half (gles3_touchui.c). Safe to include
// from tr_local.h-including translation units (tr_init.c, tr_backend.c) -
// unlike gles3_touchui_draw.h, this header pulls in nothing GL-related.

#pragma once

#include "tr_touchui.h"

// refexport_t entry point (tr_public.h) - stores a copy of *overlay (or
// clears it when NULL) for Aurora_TouchUI_Draw to pick up on the next
// frame. Called from the client (code/sdl/sdl_touchui.c) once a frame.
void Aurora_TouchUI_SetOverlay( const auroraTouchOverlay_t *overlay );

// Called from RB_SwapBuffers (tr_backend.c), right after
// gles3_PostEndFrame() and before GLimp_EndFrame().
void Aurora_TouchUI_Draw( void );

// Called from RE_Shutdown() while the GL context is still alive.
void Aurora_TouchUI_Shutdown( void );
