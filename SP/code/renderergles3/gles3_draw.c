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
 * @file renderer_gles3/gles3_draw.c
 *
 * GLES3 shader-backend core (M2): CPU matrix stack, streaming VBO/IBO
 * geometry path, per-draw program selection and frame statistics.
 *
 * Vertex layout (interleaved, 32 bytes):
 *   offset  0: position   3 x float
 *   offset 12: color      4 x unsigned byte (normalized)
 *   offset 16: texcoord0  2 x float
 *   offset 24: texcoord1  2 x float
 *
 * All four attributes use fixed locations (0..3) in every program, so a
 * single VAO serves the whole renderer; per draw we only re-point the
 * attribute pointers and fix the enable mask for the attributes the
 * current program actually reads (an enabled-but-unused array with a
 * dangling pointer is undefined behaviour in ES 3.x).
 */

#include "../qcommon/q_shared.h"
#include "tr_local.h"
#include <math.h>

//---------------------------------------------------------------------
// Module state
//---------------------------------------------------------------------

gles3_stage_t gles3_stage;

// streaming buffers
#define GLES3_VBO_SIZE (4 * 1024 * 1024)
#define GLES3_IBO_SIZE (1 * 1024 * 1024)

static GLuint  gles3_vbo;
static GLuint  gles3_ibo;
static GLuint  gles3_vao;
static int     gles3_vboOffset;   // byte offset of the next free chunk
static int     gles3_iboOffset;

// interleaved staging buffer (filled on the CPU, uploaded by gles3_UploadStream)
#define GLES3_VERT_STRIDE 32
static byte gles3_vertStaging[ SHADER_MAX_VERTEXES * GLES3_VERT_STRIDE ];

// current GPU-side state
static GLuint gles3_boundProgram;
static const int *gles3_boundLocs; // uniform locations of gles3_boundProgram
static int    gles3_attribMask = -1;  // enabled attribute bitmask, -1 = force setup
static int    gles3_atest;            // GLS_ATEST_* replication
static float  gles3_color[4] = { 1.0f, 1.0f, 1.0f, 1.0f };

// distance fog state (GL_FOG replacement)
static qboolean gles3_fogOn;
static int      gles3_fogMode;
static float    gles3_fogDensity;
static float    gles3_fogStart;
static float    gles3_fogEnd;
static float    gles3_fogColor[4];

// eye-space clip plane (GL_CLIP_PLANE0 replacement)
static qboolean gles3_clipOn;
static float    gles3_clipPlane[4];     // eye-space plane feeding u_ClipPlane
static float    gles3_clipEquation[4];  // stored glClipPlane equation (modelview space)

// frame statistics
static int gles3_frameCount;
static int gles3_drawCalls;
static int gles3_fogDraws;
static long gles3_tris;
static int gles3_errorCount;

static struct cvar_s *gles3_debugForceFog;
static struct cvar_s *gles3_debugFps;
static int           gles3_fpsLastMsec;
static int           gles3_fpsLastFrame;

// T1 diagnostics (r_gles3Probe): numeric frame probe for the invisible-2D issue
cvar_t               *r_gles3Probe;
static qboolean      gles3_probeLogged2D;   // first 2D/3D draw of the frame logged
static qboolean      gles3_probeLogged3D;

//---------------------------------------------------------------------
// CPU matrix stack (column-major, OpenGL conventions)
//---------------------------------------------------------------------

#define GLES3_MAX_STACK 8

typedef struct
{
	float m[16];
} gles3_matrix_t;

static gles3_matrix_t gles3_stackModelview[ GLES3_MAX_STACK ];
static gles3_matrix_t gles3_stackProjection[ GLES3_MAX_STACK ];
static int            gles3_stackDepthModelview;
static int            gles3_stackDepthProjection;
static gles3_matrix_t *gles3_current;
static qboolean       gles3_currentIsProjection;
static qboolean       gles3_mvpDirty = qtrue;
static gles3_matrix_t gles3_mvpMat;   ///< last uploaded u_MVP, read by the probe log

static void gles3_matIdentity(gles3_matrix_t *out)
{
	Com_Memset(out->m, 0, sizeof(out->m));
	out->m[0]  = 1.0f;
	out->m[5]  = 1.0f;
	out->m[10] = 1.0f;
	out->m[15] = 1.0f;
}

void gles3_InvalidatePipelineState(void)
{
	gles3_boundProgram = 0;
	gles3_boundLocs    = NULL;
	gles3_attribMask   = -1;
	gles3_mvpDirty     = qtrue;
}

// out = a * b, column-major
static void gles3_matMul(const gles3_matrix_t *a, const gles3_matrix_t *b, gles3_matrix_t *out)
{
	gles3_matrix_t tmp;
	int            i, j;

	// always compute into a fresh temporary: callers pass a == out
	// (gles3_Orthof/Translatef/Rotatef/MultMatrixf), so writing to out
	// mid-loop would corrupt the operand being read
	for (j = 0; j < 4; j++)
	{
		for (i = 0; i < 4; i++)
		{
			tmp.m[j * 4 + i] = a->m[i] * b->m[j * 4] +
			                   a->m[4 + i] * b->m[j * 4 + 1] +
			                   a->m[8 + i] * b->m[j * 4 + 2] +
			                   a->m[12 + i] * b->m[j * 4 + 3];
		}
	}

	*out = tmp;
}

void gles3_MatrixMode(GLenum mode)
{
	if (mode == GL_PROJECTION)
	{
		gles3_current              = &gles3_stackProjection[ gles3_stackDepthProjection ];
		gles3_currentIsProjection  = qtrue;
	}
	else // GL_MODELVIEW and GL_TEXTURE both land on the modelview stack
	{
		gles3_current              = &gles3_stackModelview[ gles3_stackDepthModelview ];
		gles3_currentIsProjection  = qfalse;
	}
}

void gles3_LoadIdentity(void)
{
	gles3_matIdentity(gles3_current);
	gles3_mvpDirty = qtrue;
}

void gles3_LoadMatrixf(const GLfloat *m)
{
	Com_Memcpy(gles3_current->m, m, sizeof(gles3_current->m));
	gles3_mvpDirty = qtrue;
}

void gles3_MultMatrixf(const GLfloat *m)
{
	gles3_matrix_t mm;

	Com_Memcpy(mm.m, m, sizeof(mm.m));
	gles3_matMul(gles3_current, &mm, gles3_current);
	gles3_mvpDirty = qtrue;
}

void gles3_PushMatrix(void)
{
	if (gles3_currentIsProjection)
	{
		if (gles3_stackDepthProjection >= GLES3_MAX_STACK - 1)
		{
			Ren_Warning("gles3_PushMatrix: projection stack overflow\n");
			return;
		}
		gles3_stackProjection[gles3_stackDepthProjection + 1] = gles3_stackProjection[gles3_stackDepthProjection];
		gles3_stackDepthProjection++;
		gles3_current = &gles3_stackProjection[gles3_stackDepthProjection];
	}
	else
	{
		if (gles3_stackDepthModelview >= GLES3_MAX_STACK - 1)
		{
			Ren_Warning("gles3_PushMatrix: modelview stack overflow\n");
			return;
		}
		gles3_stackModelview[gles3_stackDepthModelview + 1] = gles3_stackModelview[gles3_stackDepthModelview];
		gles3_stackDepthModelview++;
		gles3_current = &gles3_stackModelview[gles3_stackDepthModelview];
	}
}

void gles3_PopMatrix(void)
{
	if (gles3_currentIsProjection)
	{
		if (gles3_stackDepthProjection <= 0)
		{
			Ren_Warning("gles3_PopMatrix: projection stack underflow\n");
			return;
		}
		gles3_stackDepthProjection--;
		gles3_current = &gles3_stackProjection[gles3_stackDepthProjection];
	}
	else
	{
		if (gles3_stackDepthModelview <= 0)
		{
			Ren_Warning("gles3_PopMatrix: modelview stack underflow\n");
			return;
		}
		gles3_stackDepthModelview--;
		gles3_current = &gles3_stackModelview[gles3_stackDepthModelview];
	}
	gles3_mvpDirty = qtrue;
}

void gles3_Translatef(GLfloat x, GLfloat y, GLfloat z)
{
	gles3_matrix_t t;

	gles3_matIdentity(&t);
	t.m[12] = x;
	t.m[13] = y;
	t.m[14] = z;
	gles3_matMul(gles3_current, &t, gles3_current);
	gles3_mvpDirty = qtrue;
}

void gles3_Scalef(GLfloat x, GLfloat y, GLfloat z)
{
	gles3_matrix_t t;

	gles3_matIdentity(&t);
	t.m[0]  = x;
	t.m[5]  = y;
	t.m[10] = z;
	gles3_matMul(gles3_current, &t, gles3_current);
	gles3_mvpDirty = qtrue;
}

void gles3_Rotatef(GLfloat angle, GLfloat x, GLfloat y, GLfloat z)
{
	gles3_matrix_t t;
	float          rad, c, s, invLen;
	float          xx, yy, zz, xy, yz, zx, xs, ys, zs;

	invLen = 1.0f / sqrtf(x * x + y * y + z * z);
	x *= invLen;
	y *= invLen;
	z *= invLen;

	rad = angle * (float) M_PI / 180.0f;
	c   = cosf(rad);
	s   = sinf(rad);

	xx = x * x; yy = y * y; zz = z * z;
	xy = x * y; yz = y * z; zx = z * x;
	xs = x * s; ys = y * s; zs = z * s;

	Com_Memset(&t, 0, sizeof(t));
	t.m[0]  = (1.0f - c) * xx + c;
	t.m[1]  = (1.0f - c) * xy + zs;
	t.m[2]  = (1.0f - c) * zx - ys;
	t.m[4]  = (1.0f - c) * xy - zs;
	t.m[5]  = (1.0f - c) * yy + c;
	t.m[6]  = (1.0f - c) * yz + xs;
	t.m[8]  = (1.0f - c) * zx + ys;
	t.m[9]  = (1.0f - c) * yz - xs;
	t.m[10] = (1.0f - c) * zz + c;
	t.m[15] = 1.0f;

	gles3_matMul(gles3_current, &t, gles3_current);
	gles3_mvpDirty = qtrue;
}

void gles3_Orthof(GLfloat left, GLfloat right, GLfloat bottom, GLfloat top, GLfloat nearVal, GLfloat farVal)
{
	gles3_matrix_t t;
	float          rl, tb, fn;

	rl = 1.0f / (right - left);
	tb = 1.0f / (top - bottom);
	fn = 1.0f / (farVal - nearVal);

	Com_Memset(&t, 0, sizeof(t));
	t.m[0]  = 2.0f * rl;
	t.m[5]  = 2.0f * tb;
	t.m[10] = -2.0f * fn;
	t.m[12] = -(right + left) * rl;
	t.m[13] = -(top + bottom) * tb;
	t.m[14] = -(farVal + nearVal) * fn;
	t.m[15] = 1.0f;

	gles3_matMul(gles3_current, &t, gles3_current);
	gles3_mvpDirty = qtrue;
}

//---------------------------------------------------------------------
// Fixed state consumed by the shader backend
//---------------------------------------------------------------------

void gles3_Color4f(GLfloat r, GLfloat g, GLfloat b, GLfloat a)
{
	gles3_color[0] = r;
	gles3_color[1] = g;
	gles3_color[2] = b;
	gles3_color[3] = a;
}

void gles3_TexEnv(int env)
{
	switch (env)
	{
	case GL_MODULATE:
		gles3_stage.texMode = GLES3_TEXENV_MODULATE;
		break;
	case GL_ADD:
		gles3_stage.texMode = GLES3_TEXENV_ADD;
		break;
	case GL_REPLACE:
		gles3_stage.texMode = GLES3_TEXENV_REPLACE;
		break;
	default:
		gles3_stage.texMode = GLES3_TEXENV_MODULATE;
		break;
	}
}

void gles3_SetAlphaTest(int atest)
{
	gles3_atest = atest;
}

void gles3_SetFog(int mode, float density, float start, float end, const float *color)
{
	gles3_fogMode   = mode;
	gles3_fogDensity = density;
	gles3_fogStart  = start;
	gles3_fogEnd    = end;

	if (color)
	{
		Vector4Copy(color, gles3_fogColor);
	}

	// fog parameters feed u_FogColor/u_FogParams, force a re-upload
	gles3_mvpDirty = qtrue;
}

void gles3_FogEnable(qboolean enable)
{
	gles3_fogOn    = enable;
	gles3_mvpDirty = qtrue;
}

// inverse of an affine 4x4 (column-major) matrix
static qboolean gles3_matInvertAffine(const float *m, float *out)
{
	float a[9];
	float det;

	// 3x3 cofactors (rotation/scale part)
	a[0] = m[5] * m[10] - m[9] * m[6];
	a[1] = m[8] * m[6]  - m[4] * m[10];
	a[2] = m[4] * m[9]  - m[8] * m[5];
	a[3] = m[9] * m[2]  - m[1] * m[10];
	a[4] = m[0] * m[10] - m[8] * m[2];
	a[5] = m[8] * m[1]  - m[0] * m[9];
	a[6] = m[1] * m[6]  - m[5] * m[2];
	a[7] = m[4] * m[2]  - m[0] * m[6];
	a[8] = m[0] * m[5]  - m[4] * m[1];

	det = m[0] * a[0] + m[4] * a[3] + m[8] * a[6];
	if (fabsf(det) < 1e-12f)
	{
		return qfalse;
	}
	det = 1.0f / det;

	out[0]  = a[0] * det;
	out[1]  = a[3] * det;
	out[2]  = a[6] * det;
	out[3]  = 0.0f;
	out[4]  = a[1] * det;
	out[5]  = a[4] * det;
	out[6]  = a[7] * det;
	out[7]  = 0.0f;
	out[8]  = a[2] * det;
	out[9]  = a[5] * det;
	out[10] = a[8] * det;
	out[11] = 0.0f;

	// inverse translation: -R^-1 * t
	out[12] = -(out[0] * m[12] + out[4] * m[13] + out[8] * m[14]);
	out[13] = -(out[1] * m[12] + out[5] * m[13] + out[9] * m[14]);
	out[14] = -(out[2] * m[12] + out[6] * m[13] + out[10] * m[14]);
	out[15] = 1.0f;

	return qtrue;
}

void gles3_ClipPlaneEquation(const float *plane)
{
	gles3_clipEquation[0] = plane[0];
	gles3_clipEquation[1] = plane[1];
	gles3_clipEquation[2] = plane[2];
	gles3_clipEquation[3] = plane[3];
}

void gles3_SetClipPlane(const float *plane, qboolean enable)
{
	if (plane)
	{
		gles3_ClipPlaneEquation(plane);
	}

	if (!enable)
	{
		gles3_clipOn = qfalse;
		return;
	}

	// transform the stored equation into eye space with the inverse-transpose of the
	// current modelview matrix, exactly like glClipPlane does:
	//   p_eye = (MV^-1)^T * p_object
	{
		const gles3_matrix_t *mv = &gles3_stackModelview[ gles3_stackDepthModelview ];
		float inv[16];

		if (!gles3_matInvertAffine(mv->m, inv))
		{
			gles3_clipOn = qfalse;
			return;
		}

		// p_eye[i] = sum_j inv[i*4+j] * p[j]  (inv is column-major,
		// this is inv^T * p, which equals (MV^-1)^T * p_object)
		gles3_clipPlane[0] = inv[0] * gles3_clipEquation[0] + inv[1] * gles3_clipEquation[1] + inv[2] * gles3_clipEquation[2] + inv[3] * gles3_clipEquation[3];
		gles3_clipPlane[1] = inv[4] * gles3_clipEquation[0] + inv[5] * gles3_clipEquation[1] + inv[6] * gles3_clipEquation[2] + inv[7] * gles3_clipEquation[3];
		gles3_clipPlane[2] = inv[8] * gles3_clipEquation[0] + inv[9] * gles3_clipEquation[1] + inv[10] * gles3_clipEquation[2] + inv[11] * gles3_clipEquation[3];
		gles3_clipPlane[3] = inv[12] * gles3_clipEquation[0] + inv[13] * gles3_clipEquation[1] + inv[14] * gles3_clipEquation[2] + inv[15] * gles3_clipEquation[3];
	}

	gles3_clipOn  = qtrue;
	// the plane feeds u_ClipPlane, force a re-upload
	gles3_mvpDirty = qtrue;
}

//---------------------------------------------------------------------
// Draw
//---------------------------------------------------------------------

static void gles3_UploadMVP(void)
{
	static gles3_matrix_t mvStack;

	if (gles3_mvpDirty)
	{
		gles3_matMul(&gles3_stackProjection[gles3_stackDepthProjection],
		             &gles3_stackModelview[gles3_stackDepthModelview],
		             &gles3_mvpMat);
		mvStack = gles3_stackModelview[gles3_stackDepthModelview];
		gles3_mvpDirty = qfalse;
	}

	if (!gles3_boundLocs)
	{
		return;
	}

	if (gles3_boundLocs[0] >= 0)
	{
		glUniformMatrix4fv(gles3_boundLocs[0], 1, GL_FALSE, gles3_mvpMat.m);
	}
	if (gles3_boundLocs[1] >= 0)
	{
		glUniformMatrix4fv(gles3_boundLocs[1], 1, GL_FALSE, mvStack.m);
	}
	if (gles3_boundLocs[2] >= 0)
	{
		glUniform4fv(gles3_boundLocs[2], 1, gles3_fogColor);
	}
	if (gles3_boundLocs[3] >= 0)
	{
		float params[4];

		params[0] = (float) gles3_fogMode;
		params[1] = gles3_fogDensity;
		params[2] = gles3_fogStart;
		params[3] = gles3_fogEnd;
		glUniform4fv(gles3_boundLocs[3], 1, params);
	}
	if (gles3_boundLocs[4] >= 0)
	{
		glUniform4fv(gles3_boundLocs[4], 1, gles3_clipPlane);
	}
}

/**
 * @brief T1 diagnostics: one-time log of the first 2D/3D draw of a frame:
 * the final u_MVP (column-major, printed as rows), viewport, bound texture
 * and triangle count. Expected for 2D ortho: MVP[0]=2/width,
 * MVP[5]=-2/height, MVP[12]=-1, MVP[13]=1.
 */
static void gles3_ProbeLogDraw(const char *kind, int numIndexes)
{
	GLint       vp[4];
	const float *m = gles3_mvpMat.m;

	glGetIntegerv(GL_VIEWPORT, vp);

	Ren_Print("[GLES3-PROBE] frame %d first %s draw: tris=%d verts=%d tex=%d tmu=%d vp=%d,%d %dx%d\n",
	          gles3_frameCount, kind, numIndexes / 3, tess.numVertexes,
	          glState.currenttextures[glState.currenttmu], glState.currenttmu,
	          vp[0], vp[1], vp[2], vp[3]);
	Ren_Print("[GLES3-PROBE] %s u_MVP rows: %.4f %.4f %.4f %.4f | %.4f %.4f %.4f %.4f | %.4f %.4f %.4f %.4f | %.4f %.4f %.4f %.4f\n",
	          kind,
	          m[0], m[4], m[8], m[12],
	          m[1], m[5], m[9], m[13],
	          m[2], m[6], m[10], m[14],
	          m[3], m[7], m[11], m[15]);
}

/**
 * @brief T1 diagnostics: average RGB of three 32x32 regions (center,
 * top-left, bottom-left) of the currently bound read framebuffer.
 * Self-throttled to every 30th frame.
 */
void gles3_ProbeFrame(const char *tag)
{
	static const char *names[3] = { "center", "topleft", "botleft" };
	byte     buf[32 * 32 * 4];
	GLint    vp[4];
	int      rx[3], ry[3];
	int      r, i;
	unsigned rs, gs, bs;

	if (!r_gles3Probe || !r_gles3Probe->integer || (gles3_frameCount % 30) != 0)
	{
		return;
	}

	glGetIntegerv(GL_VIEWPORT, vp);
	glPixelStorei(GL_PACK_ALIGNMENT, 1);

	// GL origin is bottom-left
	rx[0] = vp[0] + (vp[2] - 32) / 2;
	ry[0] = vp[1] + (vp[3] - 32) / 2;
	rx[1] = vp[0];
	ry[1] = vp[1] + vp[3] - 32;
	rx[2] = vp[0];
	ry[2] = vp[1];

	for (r = 0; r < 3; r++)
	{
		if (rx[r] < 0 || ry[r] < 0)
		{
			continue;
		}

		rs = gs = bs = 0;
		Com_Memset(buf, 0, sizeof(buf));
		glReadPixels(rx[r], ry[r], 32, 32, GL_RGBA, GL_UNSIGNED_BYTE, buf);

		for (i = 0; i < 32 * 32; i++)
		{
			rs += buf[i * 4 + 0];
			gs += buf[i * 4 + 1];
			bs += buf[i * 4 + 2];
		}

		Ren_Print("[GLES3-PROBE] frame %d %s %s: avg rgb=(%u,%u,%u)\n",
		          gles3_frameCount, tag, names[r], rs / (32 * 32), gs / (32 * 32), bs / (32 * 32));
	}
}

static int gles3_AllocVBO(int bytes)
{
	int offset;

	if (gles3_vboOffset + bytes > GLES3_VBO_SIZE)
	{
		// orphan the buffer storage and start over
		glBindBuffer(GL_ARRAY_BUFFER, gles3_vbo);
		glBufferData(GL_ARRAY_BUFFER, GLES3_VBO_SIZE, NULL, GL_STREAM_DRAW);
		gles3_vboOffset = 0;
	}

	offset         = gles3_vboOffset;
	gles3_vboOffset += (bytes + 15) & ~15;   // keep chunks 16-byte aligned

	return offset;
}

static int gles3_AllocIBO(int bytes)
{
	int offset;

	if (gles3_iboOffset + bytes > GLES3_IBO_SIZE)
	{
		glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, gles3_ibo);
		glBufferData(GL_ELEMENT_ARRAY_BUFFER, GLES3_IBO_SIZE, NULL, GL_STREAM_DRAW);
		gles3_iboOffset = 0;
	}

	offset         = gles3_iboOffset;
	gles3_iboOffset += (bytes + 3) & ~3;

	return offset;
}

/**
 * @brief Upload one draw's data into a fresh range of the bound stream buffer.
 *
 * glBufferSubData() on a buffer that earlier draws of the same frame still
 * reference makes tiled drivers (Mali: the whole frame is deferred until
 * swap) ghost-copy or sync the WHOLE buffer, once per draw. The range written
 * here is always past everything uploaded since the last orphan, so an
 * unsynchronized map is hazard-free by construction (quake3e renderergles3,
 * gles3_flush_geometry). The buffer is unmapped before the draw reads it.
 */
static void gles3_UploadStream(GLenum target, int offset, int size, const void *data)
{
	void *dst = glMapBufferRange(target, offset, size,
	                             GL_MAP_WRITE_BIT | GL_MAP_UNSYNCHRONIZED_BIT | GL_MAP_INVALIDATE_RANGE_BIT);

	if (dst)
	{
		Com_Memcpy(dst, data, size);
		glUnmapBuffer(target);
	}
	else
	{
		// driver refused the map - the always-correct slow path
		glBufferSubData(target, offset, size, data);
	}
}

/**
 * @brief Orphan both stream buffers: called once per frame, so the next
 * frame's uploads never touch storage the previous frame's draws read.
 */
static void gles3_OrphanStreams(void)
{
	glBindBuffer(GL_ARRAY_BUFFER, gles3_vbo);
	glBufferData(GL_ARRAY_BUFFER, GLES3_VBO_SIZE, NULL, GL_STREAM_DRAW);
	gles3_vboOffset = 0;

	glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, gles3_ibo);
	glBufferData(GL_ELEMENT_ARRAY_BUFFER, GLES3_IBO_SIZE, NULL, GL_STREAM_DRAW);
	gles3_iboOffset = 0;
}

/**
 * @brief Fill the interleaved staging buffer from the caller's arrays.
 */
static void gles3_StageVerts(const float *pos, const float *tc0, const byte *colors, int numVerts, int posStrideFloats, int tc0StrideFloats)
{
	byte  *dst = gles3_vertStaging;
	float *f;
	int   i;
	byte  curColor[4];

	curColor[0] = (byte)(gles3_color[0] * 255.0f);
	curColor[1] = (byte)(gles3_color[1] * 255.0f);
	curColor[2] = (byte)(gles3_color[2] * 255.0f);
	curColor[3] = (byte)(gles3_color[3] * 255.0f);

	for (i = 0; i < numVerts; i++)
	{
		f = (float *) dst;

		f[0] = pos[i * posStrideFloats + 0];
		f[1] = pos[i * posStrideFloats + 1];
		f[2] = pos[i * posStrideFloats + 2];

		if (colors)
		{
			Com_Memcpy(dst + 12, colors + i * 4, 4);
		}
		else
		{
			Com_Memcpy(dst + 12, curColor, 4);
		}

		f = (float *) (dst + 16);
		if (tc0)
		{
			f[0] = tc0[i * tc0StrideFloats + 0];
			f[1] = tc0[i * tc0StrideFloats + 1];
		}
		else
		{
			f[0] = 0.0f;
			f[1] = 0.0f;
		}

		dst += GLES3_VERT_STRIDE;
	}
}

/**
 * @brief Point the VAO attributes at the given buffer offset and fix the
 * enable mask to exactly the attributes the program reads.
 */
static void gles3_SetupAttribs(int vboOffset, int units)
{
	int mask = 0x7; // pos + color + st0

	if (units >= 2)
	{
		mask |= 0x8;
	}

	if (mask != gles3_attribMask)
	{
		int i;

		for (i = 0; i < 4; i++)
		{
			if (mask & (1 << i))
			{
				glEnableVertexAttribArray(i);
			}
			else
			{
				glDisableVertexAttribArray(i);
			}
		}
		gles3_attribMask = mask;
	}

	glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, GLES3_VERT_STRIDE, (const GLvoid *) (intptr_t) (vboOffset + 0));
	glVertexAttribPointer(1, 4, GL_UNSIGNED_BYTE, GL_TRUE, GLES3_VERT_STRIDE, (const GLvoid *) (intptr_t) (vboOffset + 12));
	glVertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, GLES3_VERT_STRIDE, (const GLvoid *) (intptr_t) (vboOffset + 16));

	if (units >= 2)
	{
		glVertexAttribPointer(3, 2, GL_FLOAT, GL_FALSE, GLES3_VERT_STRIDE, (const GLvoid *) (intptr_t) (vboOffset + 24));
	}
}

/**
 * @brief Select the program for the current stage state.
 */
static void gles3_BindStageProgram(int units, int texMode)
{
	int    fog = gles3_fogOn ? 1 : 0;
	GLuint prog;

	// debug helper: force distance fog on every draw so the fog shader
	// variants can be exercised on maps without global fog
	if (gles3_debugForceFog && gles3_debugForceFog->value != 0.f)
	{
		fog = 1;
		if (!gles3_fogOn)
		{
			gles3_SetFog(GL_EXP2, gles3_debugForceFog->value, 0.0f, 0.0f, NULL);
		}
	}

	prog = gles3_GetProgram(units, texMode, gles3_atest, fog, gles3_clipOn ? 1 : 0);

	if (prog != gles3_boundProgram)
	{
		glUseProgram(prog);
		gles3_boundProgram  = prog;
		gles3_boundLocs     = gles3_ProgramLocs(prog);
		gles3_attribMask    = -1;  // force attribute setup for the new program
		gles3_mvpDirty      = qtrue;
	}

	if (fog)
	{
		gles3_fogDraws++;
	}
}

void gles3_DrawTess(int numIndexes, const glIndex_t *indexes)
{
	int numVerts = tess.numVertexes;
	int vboOffset, iboOffset;
	// tess.texCoords feeds these with an interleaved 4-float stride; every
	// other (packed) source leaves them at the default of 2
	int tc0Stride = gles3_stage.tc0Stride > 0 ? gles3_stage.tc0Stride : 2;
	int tc1Stride = gles3_stage.tc1Stride > 0 ? gles3_stage.tc1Stride : 2;

	// back to the packed default so the next stage cannot inherit a stale stride
	gles3_stage.tc0Stride = 2;
	gles3_stage.tc1Stride = 2;

	if (numVerts <= 0 || numIndexes <= 0)
	{
		return;
	}

	gles3_BindStageProgram(gles3_stage.units, gles3_stage.texMode);

	gles3_StageVerts((const float *) tess.xyz, gles3_stage.tc0, gles3_stage.colors,
	                 numVerts, 4, tc0Stride);

	if (gles3_stage.units >= 2)
	{
		// second UV set rides in the unused half of the staging stride
		byte *dst = gles3_vertStaging + 24;
		int  i;

		for (i = 0; i < numVerts; i++)
		{
			float *f = (float *) dst;

			if (gles3_stage.tc1)
			{
				f[0] = gles3_stage.tc1[i * tc1Stride + 0];
				f[1] = gles3_stage.tc1[i * tc1Stride + 1];
			}
			else
			{
				f[0] = 0.0f;
				f[1] = 0.0f;
			}
			dst += GLES3_VERT_STRIDE;
		}
	}

	vboOffset = gles3_AllocVBO(numVerts * GLES3_VERT_STRIDE);
	glBindBuffer(GL_ARRAY_BUFFER, gles3_vbo);
	gles3_UploadStream(GL_ARRAY_BUFFER, vboOffset, numVerts * GLES3_VERT_STRIDE, gles3_vertStaging);

	iboOffset = gles3_AllocIBO(numIndexes * sizeof(glIndex_t));
	glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, gles3_ibo);
	gles3_UploadStream(GL_ELEMENT_ARRAY_BUFFER, iboOffset, numIndexes * sizeof(glIndex_t), indexes);

	gles3_UploadMVP();

	// T1 diagnostics: one-time log of the first 2D and first 3D draw of the frame
	if (r_gles3Probe && r_gles3Probe->integer && (gles3_frameCount % 30) == 0)
	{
		if (backEnd.projection2D && !gles3_probeLogged2D)
		{
			gles3_probeLogged2D = qtrue;
			gles3_ProbeLogDraw("2D", numIndexes);
		}
		else if (!backEnd.projection2D && !gles3_probeLogged3D)
		{
			gles3_probeLogged3D = qtrue;
			gles3_ProbeLogDraw("3D", numIndexes);
		}
	}

	gles3_SetupAttribs(vboOffset, gles3_stage.units);

	glDrawElements(GL_TRIANGLES, numIndexes, GL_INDEX_TYPE, (const GLvoid *) (intptr_t) iboOffset);

	gles3_drawCalls++;
	gles3_tris += numIndexes / 3;
}

void gles3_DrawArraysRaw(const float *pos, const float *tc0, const byte *colors, int numVerts, GLenum mode)
{
	int vboOffset;

	if (numVerts <= 0)
	{
		return;
	}

	gles3_BindStageProgram(gles3_stage.units, gles3_stage.texMode);

	gles3_StageVerts(pos, tc0, colors, numVerts, 3, 2);

	vboOffset = gles3_AllocVBO(numVerts * GLES3_VERT_STRIDE);
	glBindBuffer(GL_ARRAY_BUFFER, gles3_vbo);
	gles3_UploadStream(GL_ARRAY_BUFFER, vboOffset, numVerts * GLES3_VERT_STRIDE, gles3_vertStaging);

	gles3_UploadMVP();
	gles3_SetupAttribs(vboOffset, gles3_stage.units);

	glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
	glDrawArrays(mode, 0, numVerts);

	gles3_drawCalls++;
	if (mode == GL_TRIANGLES)
	{
		gles3_tris += numVerts / 3;
	}
}

void gles3_DrawIndexedRaw(const float *pos, int posStrideFloats, int numVerts, const glIndex_t *indexes, int numIndexes)
{
	int vboOffset, iboOffset;

	if (numVerts <= 0 || numIndexes <= 0)
	{
		return;
	}

	gles3_BindStageProgram(gles3_stage.units, gles3_stage.texMode);

	gles3_StageVerts(pos, gles3_stage.tc0, gles3_stage.colors, numVerts, posStrideFloats, 2);

	vboOffset = gles3_AllocVBO(numVerts * GLES3_VERT_STRIDE);
	glBindBuffer(GL_ARRAY_BUFFER, gles3_vbo);
	gles3_UploadStream(GL_ARRAY_BUFFER, vboOffset, numVerts * GLES3_VERT_STRIDE, gles3_vertStaging);

	iboOffset = gles3_AllocIBO(numIndexes * sizeof(glIndex_t));
	glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, gles3_ibo);
	gles3_UploadStream(GL_ELEMENT_ARRAY_BUFFER, iboOffset, numIndexes * sizeof(glIndex_t), indexes);

	gles3_UploadMVP();
	gles3_SetupAttribs(vboOffset, gles3_stage.units);

	glDrawElements(GL_TRIANGLES, numIndexes, GL_INDEX_TYPE, (const GLvoid *) (intptr_t) iboOffset);

	gles3_drawCalls++;
	gles3_tris += numIndexes / 3;
}

//---------------------------------------------------------------------
// Frame statistics / error guard
//---------------------------------------------------------------------

void gles3_FrameEnd(void)
{
	GLenum err;

	while ((err = glGetError()) != GL_NO_ERROR)
	{
		// report the first few errors only, then keep counting silently
		if (gles3_errorCount < 16)
		{
			Ren_Warning("gles3: GL error 0x%x at frame %d\n", err, gles3_frameCount);
		}
		gles3_errorCount++;
	}

	// periodic stats dump (roughly every 5 seconds at 60 fps)
	if ((gles3_frameCount % 300) == 0)
	{
		int flareIssued = 0, flarePassed = 0;

		R_FlareQueryStats(&flareIssued, &flarePassed);
		Ren_Print("[GLES3] frame %d: draws=%d tris=%ld programs=%d errors=%d fogd=%d queries=%d/%d\n",
		          gles3_frameCount, gles3_drawCalls, gles3_tris,
		          gles3_ProgramCount(), gles3_errorCount, gles3_fogDraws,
		          flareIssued, flarePassed);
	}

	// average FPS over a 10 second window (r_gles3Fps)
	if (gles3_debugFps && gles3_debugFps->integer &&
	    (gles3_frameCount % 600) == 0 && gles3_frameCount > 0)
	{
		int now = ri.Milliseconds();

		if (gles3_fpsLastMsec)
		{
			Ren_Print("[GLES3] fps: %.1f (%d frames in %d ms)\n",
			          (gles3_frameCount - gles3_fpsLastFrame) * 1000.0 / (now - gles3_fpsLastMsec),
			          gles3_frameCount - gles3_fpsLastFrame, now - gles3_fpsLastMsec);
		}
		gles3_fpsLastMsec  = now;
		gles3_fpsLastFrame = gles3_frameCount;
	}

	// T1 diagnostics: re-arm the first-draw logs for the next frame
	gles3_probeLogged2D = qfalse;
	gles3_probeLogged3D = qfalse;

	// fresh stream storage for the next frame (see gles3_UploadStream)
	gles3_OrphanStreams();

	gles3_frameCount++;
	gles3_drawCalls = 0;
	gles3_fogDraws  = 0;
	gles3_tris      = 0;
}

//---------------------------------------------------------------------
// Init / shutdown
//---------------------------------------------------------------------

qboolean gles3_PipelineInit(void)
{
	glGenVertexArrays(1, &gles3_vao);
	glBindVertexArray(gles3_vao);

	glGenBuffers(1, &gles3_vbo);
	glBindBuffer(GL_ARRAY_BUFFER, gles3_vbo);
	glBufferData(GL_ARRAY_BUFFER, GLES3_VBO_SIZE, NULL, GL_STREAM_DRAW);

	glGenBuffers(1, &gles3_ibo);
	glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, gles3_ibo);
	glBufferData(GL_ELEMENT_ARRAY_BUFFER, GLES3_IBO_SIZE, NULL, GL_STREAM_DRAW);

	gles3_vboOffset = 0;
	gles3_iboOffset = 0;

	gles3_boundProgram = 0;
	gles3_boundLocs    = NULL;
	gles3_attribMask   = -1;
	gles3_atest        = 0;
	gles3_mvpDirty     = qtrue;

	gles3_fogOn      = qfalse;
	gles3_fogMode    = GL_EXP;
	gles3_fogDensity = 1.0f;
	gles3_fogStart   = 0.0f;
	gles3_fogEnd     = 1.0f;
	gles3_fogColor[0] = gles3_fogColor[1] = gles3_fogColor[2] = 0.0f;
	gles3_fogColor[3] = 1.0f;

	gles3_clipOn = qfalse;
	Com_Memset(gles3_clipPlane, 0, sizeof(gles3_clipPlane));
	Com_Memset(gles3_clipEquation, 0, sizeof(gles3_clipEquation));

	gles3_MatrixMode(GL_MODELVIEW);
	gles3_LoadIdentity();
	gles3_MatrixMode(GL_PROJECTION);
	gles3_LoadIdentity();
	gles3_MatrixMode(GL_MODELVIEW);

	Com_Memset(&gles3_stage, 0, sizeof(gles3_stage));
	gles3_stage.units   = 1;
	gles3_stage.texMode = GLES3_TEXENV_MODULATE;

	gles3_frameCount  = 0;
	gles3_drawCalls   = 0;
	gles3_fogDraws    = 0;
	gles3_tris        = 0;
	gles3_errorCount  = 0;

	gles3_debugForceFog = ri.Cvar_Get("r_gles3ForceFog", "0", CVAR_TEMP);
	gles3_debugFps      = ri.Cvar_Get("r_gles3Fps", "0", CVAR_TEMP);
	r_gles3Probe        = ri.Cvar_Get("r_gles3Probe", "0", CVAR_TEMP);

	Ren_Print("gles3: pipeline initialized (vbo %dK, ibo %dK)\n",
	          GLES3_VBO_SIZE / 1024, GLES3_IBO_SIZE / 1024);

	return qtrue;
}

void gles3_PipelineShutdown(void)
{
	gles3_ShaderCacheShutdown();

	if (gles3_vao)
	{
		glDeleteVertexArrays(1, &gles3_vao);
		gles3_vao = 0;
	}
	if (gles3_vbo)
	{
		glDeleteBuffers(1, &gles3_vbo);
		gles3_vbo = 0;
	}
	if (gles3_ibo)
	{
		glDeleteBuffers(1, &gles3_ibo);
		gles3_ibo = 0;
	}

	gles3_boundProgram = 0;
}
