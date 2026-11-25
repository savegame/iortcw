/*
 * Wolfenstein: Enemy Territory GPL Source Code
 * Copyright (C) 1999-2010 id Software LLC, a ZeniMax Media company.
 *
 * ET: Legacy
 * Copyright (C) 2012-2024 ET:Legacy team <mail@etlegacy.com>
 *
 * This file is part of ET: Legacy - http://www.etlegacy.com
 *
 * ET: Legacy is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * ET: Legacy is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with ET: Legacy. If not, see <http://www.gnu.org/licenses/>.
 *
 * In addition, Wolfenstein: Enemy Territory GPL Source Code is also
 * subject to certain additional terms. You should have received a copy
 * of these additional terms immediately following the terms and conditions
 * of the GNU General Public License which accompanied the source code.
 * If not, please request a copy in writing from id Software at the address below.
 *
 * id Software LLC, c/o ZeniMax Media Inc, Suite 120, Rockville, Maryland 20850 USA.
 */
/**
 * @file renderer_gles3/gles3_api.h
 *
 * GLES3 shader-backend public API (M2).
 *
 * Replaces the fixed-function pipeline removed in OpenGL ES 3.x:
 *  - CPU matrix stack (modelview/projection) feeding the u_MVP uniform
 *  - program cache for the small set of ESSL 300 es shaders
 *  - streaming VBO/IBO draw path for tessellated surfaces
 *  - per-frame counters and a glGetError guard for verification
 *
 * The fixed-function gl* entry points are mapped onto these
 * implementations by gl_gles3_compat.h.
 */

#ifndef GL_GLES3_API_H
#define GL_GLES3_API_H

#include "../qcommon/q_shared.h"

// rtcw has no renderercommon Ren_* helpers (ET:L-ism); map them onto ri.
// ri is declared by tr_local.h, which every backend TU includes first.
#ifndef Ren_Print
#define Ren_Print(...)   ri.Printf(PRINT_ALL, __VA_ARGS__)
#define Ren_Warning(...) ri.Printf(PRINT_WARNING, __VA_ARGS__)
#define Ren_Fatal(...)   ri.Error(ERR_FATAL, __VA_ARGS__)
#endif

/**
 * @brief Per-stage draw description, set up by the stage iterators in
 * tr_shade.c right before calling R_DrawElements().
 */
typedef struct gles3_stage_s
{
	const byte  *colors;    ///< per-vertex RGBA colors (svars.colors, tess.vertexColors, ...), NULL = current color
	const float *tc0;       ///< first texture coordinate array, NULL = (0,0)
	const float *tc1;       ///< second texture coordinate array (multitexture), NULL = (0,0)
	int         tc0Stride;  ///< tc0 stride in floats: 0/2 = packed, 4 = tess.texCoords interleave; consumed and reset to 2 by gles3_DrawTess
	int         tc1Stride;  ///< tc1 stride in floats: 0/2 = packed, 4 = tess.texCoords interleave; consumed and reset to 2 by gles3_DrawTess
	int         units;      ///< number of bound texture units (1 or 2)
	int         texMode;    ///< GLES3_TEXENV_* combine mode for unit 1 / single unit
} gles3_stage_t;

extern gles3_stage_t gles3_stage;

// texenv modes (match the GL_MODULATE / GL_ADD / GL_REPLACE semantics)
#define GLES3_TEXENV_MODULATE 0
#define GLES3_TEXENV_ADD      1
#define GLES3_TEXENV_REPLACE  2

//---------------------------------------------------------------------
// Initialization / shutdown
//---------------------------------------------------------------------

qboolean gles3_PipelineInit(void);
void     gles3_PipelineShutdown(void);

// program cache (gles3_shader.c)
GLuint gles3_GetProgram(int units, int texMode, int atest, int fog, int clip);
int    gles3_ProgramCount(void);
void   gles3_ShaderCacheShutdown(void);

/**
 * @brief Uniform locations for a compiled program: indexes 0..4 are
 * locMVP, locMV, locFogColor, locFogParams, locClipPlane (-1 when the
 * variant does not use the uniform). NULL when the program is unknown.
 */
const int *gles3_ProgramLocs(GLuint prog);

//---------------------------------------------------------------------
// Matrix stack (feeds u_MVP at draw time)
//---------------------------------------------------------------------

void gles3_MatrixMode(GLenum mode);
void gles3_LoadIdentity(void);
void gles3_LoadMatrixf(const GLfloat *m);
void gles3_MultMatrixf(const GLfloat *m);
void gles3_PushMatrix(void);
void gles3_PopMatrix(void);
void gles3_Translatef(GLfloat x, GLfloat y, GLfloat z);
void gles3_Scalef(GLfloat x, GLfloat y, GLfloat z);
void gles3_Rotatef(GLfloat angle, GLfloat x, GLfloat y, GLfloat z);
void gles3_Orthof(GLfloat left, GLfloat right, GLfloat bottom, GLfloat top, GLfloat nearVal, GLfloat farVal);

//---------------------------------------------------------------------
// Fixed color / texenv state (consumed by the shader backend)
//---------------------------------------------------------------------

void gles3_Color4f(GLfloat r, GLfloat g, GLfloat b, GLfloat a);
void gles3_TexEnv(int env);          ///< GL_MODULATE / GL_ADD / GL_REPLACE
void gles3_SetAlphaTest(int atest);  ///< 0, GLS_ATEST_GT_0, GLS_ATEST_LT_80, GLS_ATEST_GE_80

/**
 * @brief Distance fog parameters (GL_FOG replacement). The plane is
 * applied by the fragment shader while the fog flag is enabled.
 */
void gles3_SetFog(int mode, float density, float start, float end, const float *color);
void gles3_FogEnable(qboolean enable);

/**
 * @brief Eye-space clip plane (GL_CLIP_PLANE0 replacement) implemented as
 * a shader discard, mirroring the fixed-function pair:
 *  - a non-NULL plane stores the equation in the space of the current
 *    modelview matrix (glClipPlane) without touching the enable state;
 *  - enable toggles the discard with the stored equation, which is
 *    transformed into eye space by the current modelview matrix.
 * A NULL plane keeps the stored equation, so the glEnable/glDisable
 * equivalents are gles3_SetClipPlane(NULL, qtrue/qfalse).
 */
void gles3_SetClipPlane(const float *plane, qboolean enable);
void gles3_ClipPlaneEquation(const float *plane); ///< store the glClipPlane equation only

//---------------------------------------------------------------------
// Draw
//---------------------------------------------------------------------

/**
 * @brief Draw the current tess batch through the shader pipeline.
 * Uses gles3_stage for per-stage attributes.
 */
void gles3_DrawTess(int numIndexes, const glIndex_t *indexes);

/**
 * @brief Draw non-indexed local arrays (sky strips, cinematics, debug).
 * @param pos    xyz triplets
 * @param tc0    st pairs or NULL
 * @param colors 4ub colors or NULL (uses current color)
 */
void gles3_DrawArraysRaw(const float *pos, const float *tc0, const byte *colors, int numVerts, GLenum mode);

/**
 * @brief Indexed draw from local arrays (shadow volumes).
 */
void gles3_DrawIndexedRaw(const float *pos, int posStrideFloats, int numVerts, const glIndex_t *indexes, int numIndexes);

//---------------------------------------------------------------------
// Post-processing pass (gles3_post.c)
//
// When active, the whole frame renders into an offscreen FBO and a
// fullscreen gamma quad blits it to the default framebuffer. This
// replaces hardware gamma ramps (unavailable on Wayland and in ES
// contexts) and is the foundation for the stage-2 FBO module.
//---------------------------------------------------------------------

/**
 * @brief Decide whether the post pass is needed, compile the gamma
 * program and create the FBO. Called on every InitOpenGL (vid restart).
 */
qboolean gles3_PostInit(void);
void     gles3_PostShutdown(void);
qboolean gles3_PostActive(void);

// The real (never rotated/scaled) window size the final quad is drawn into -
// glConfig.vidWidth/vidHeight hold the FBO content size since stage 2
void gles3_FBO_GetWindowSize(int *width, int *height);

// The SDL layer (same module) reports the ACTUAL drawable size here:
// at the end of GLimp_SetMode and on window resize. The engine never
// reads the window size from glConfig.
void gles3_FBO_SetWindowSize(int width, int height);

// Screenshots read the content from the capture FBO, not the window
void gles3_FBO_BindForRead(void);
void gles3_FBO_UnbindRead(void);

/**
 * @brief Bind the capture FBO for the upcoming frame. No-op when the
 * post pass is inactive. Called once after swap and after PostInit.
 */
void gles3_PostBeginFrame(void);

/**
 * @brief Invalidate the FBO depth/stencil and draw the gamma quad to
 * the default framebuffer. Called right before SwapFrame.
 */
void gles3_PostEndFrame(void);

/**
 * @brief Backend programs/attributes changed behind the backend's back
 * (post pass used its own program); force a full rebind on the next draw.
 */
void gles3_InvalidatePipelineState(void);

//---------------------------------------------------------------------
// Frame stats / debug
//---------------------------------------------------------------------

void gles3_FrameEnd(void);   ///< glGetError guard + periodic stats dump, call before swap

/**
 * @brief Numeric pixel probe (r_gles3Probe): logs average RGB of 32x32
 * regions (center, top-left, bottom-left) of the currently bound read
 * framebuffer. For headless verification of the invisible-2D issue.
 */
void gles3_ProbeFrame(const char *tag);

extern cvar_t *r_gles3Probe;   ///< T1 diagnostics switch (CVAR_TEMP)

#endif // GL_GLES3_API_H
