/*
 * RTCW GLES3 renderer: fixed-function compatibility layer.
 *
 * Adapted from the ET:Legacy renderer_gles3 gl_gles3_compat.h (wolf/ port)
 * to the RTCW SP frontend, which calls GL through the qgl* indirection:
 *  - qgl* entry points that exist in OpenGL ES 3.x are macro-mapped to
 *    their gl* counterparts (the module links libGLESv2 directly, no
 *    SDL_GL_GetProcAddress table)
 *  - superseded fixed-function entry points (matrix stack, current color,
 *    alpha test, texture environment) are mapped onto the shader backend
 *    (gles3_api.h / gles3_draw.c / gles3_shader.c)
 *  - entry points whose features are scheduled for later milestones
 *    (immediate mode, client arrays, fog, lock arrays, PN triangles)
 *    are no-op stubs here
 *  - removed enum tokens are defined, mapped to the closest ES 3.x
 *    equivalent where possible
 */

#ifndef GL_GLES3_COMPAT_H
#define GL_GLES3_COMPAT_H

#include <GLES3/gl3.h>
#include <GLES2/gl2ext.h>
#include <EGL/egl.h>
#include <EGL/eglext.h>

// backend declarations needed by the inline mappers below
// (glIndex_t must be typedef'd by the includer before this header)
#include "gles3_api.h"

#ifndef GLdouble
typedef double GLdouble;
#endif
#ifndef GLclampd
typedef double GLclampd;
#endif

#ifndef APIENTRY
#define APIENTRY KHRONOS_APIENTRY
#endif
#ifndef APIENTRYP
#define APIENTRYP APIENTRY *
#endif
#ifndef GLAPIENTRY
#define GLAPIENTRY KHRONOS_APIENTRY
#endif

//---------------------------------------------------------------------
// Enum tokens removed from ES 3.x headers (values per GLES1/gl.h and
// the corresponding GL_OES extension specs).
//---------------------------------------------------------------------

#ifndef GL_CLAMP
#define GL_CLAMP GL_CLAMP_TO_EDGE
#endif

#ifndef GL_ALPHA_TEST
#define GL_ALPHA_TEST 0x0BC0
#endif
#ifndef GL_ALPHA_TEST_FUNC
#define GL_ALPHA_TEST_FUNC 0x0BC1
#endif
#ifndef GL_ALPHA_TEST_REF
#define GL_ALPHA_TEST_REF 0x0BC2
#endif

#ifndef GL_TEXTURE_ENV
#define GL_TEXTURE_ENV 0x2300
#endif
#ifndef GL_TEXTURE_ENV_MODE
#define GL_TEXTURE_ENV_MODE 0x2200
#endif
#ifndef GL_MODULATE
#define GL_MODULATE 0x2100
#endif
#ifndef GL_DECAL
#define GL_DECAL 0x2101
#endif
#ifndef GL_ADD
#define GL_ADD 0x0104
#endif
#ifndef GL_COMBINE
#define GL_COMBINE 0x8570
#endif
#ifndef GL_COMBINE_RGB
#define GL_COMBINE_RGB 0x8571
#endif
#ifndef GL_COMBINE_ALPHA
#define GL_COMBINE_ALPHA 0x8572
#endif
#ifndef GL_RGB_SCALE
#define GL_RGB_SCALE 0x8586
#endif
#ifndef GL_ADD_SIGNED
#define GL_ADD_SIGNED 0x8574
#endif
#ifndef GL_INTERPOLATE
#define GL_INTERPOLATE 0x8575
#endif
#ifndef GL_SUBTRACT
#define GL_SUBTRACT 0x84E7
#endif
#ifndef GL_CONSTANT
#define GL_CONSTANT 0x8576
#endif
#ifndef GL_PRIMARY_COLOR
#define GL_PRIMARY_COLOR 0x8577
#endif
#ifndef GL_PREVIOUS
#define GL_PREVIOUS 0x8578
#endif
#ifndef GL_REPLACE
#define GL_REPLACE 0x1E01
#endif

#ifndef GL_MODELVIEW
#define GL_MODELVIEW 0x1700
#endif
#ifndef GL_PROJECTION
#define GL_PROJECTION 0x1701
#endif
#ifndef GL_TEXTURE
#define GL_TEXTURE 0x1702
#endif

#ifndef GL_SMOOTH
#define GL_SMOOTH 0x1D01
#endif
#ifndef GL_FLAT
#define GL_FLAT 0x1D00
#endif
#ifndef GL_SHADE_MODEL
#define GL_SHADE_MODEL 0x0B54
#endif

#ifndef GL_FOG
#define GL_FOG 0x0B60
#endif
#ifndef GL_FOG_DENSITY
#define GL_FOG_DENSITY 0x0B62
#endif
#ifndef GL_FOG_START
#define GL_FOG_START 0x0B63
#endif
#ifndef GL_FOG_END
#define GL_FOG_END 0x0B64
#endif
#ifndef GL_FOG_MODE
#define GL_FOG_MODE 0x0B65
#endif
#ifndef GL_FOG_COLOR
#define GL_FOG_COLOR 0x0B66
#endif
#ifndef GL_FOG_HINT
#define GL_FOG_HINT 0x0C54
#endif
#ifndef GL_EXP
#define GL_EXP 0x0800
#endif
#ifndef GL_EXP2
#define GL_EXP2 0x0801
#endif
#ifndef GL_LINEAR
#define GL_LINEAR 0x2601
#endif

#ifndef GL_CLIP_PLANE0
#define GL_CLIP_PLANE0 0x3000
#endif
#ifndef GL_CLIP_PLANE1
#define GL_CLIP_PLANE1 0x3001
#endif

#ifndef GL_LIGHTING
#define GL_LIGHTING 0x0B50
#endif
#ifndef GL_NORMALIZE
#define GL_NORMALIZE 0x0BA1
#endif
#ifndef GL_LIGHT0
#define GL_LIGHT0 0x4000
#endif
#ifndef GL_LIGHT1
#define GL_LIGHT1 0x4001
#endif
#ifndef GL_AMBIENT
#define GL_AMBIENT 0x1200
#endif
#ifndef GL_DIFFUSE
#define GL_DIFFUSE 0x1201
#endif
#ifndef GL_SPECULAR
#define GL_SPECULAR 0x1202
#endif
#ifndef GL_POSITION
#define GL_POSITION 0x1203
#endif
#ifndef GL_LIGHT_MODEL_TWO_SIDE
#define GL_LIGHT_MODEL_TWO_SIDE 0x0B52
#endif
#ifndef GL_LIGHT_MODEL_AMBIENT
#define GL_LIGHT_MODEL_AMBIENT 0x0B53
#endif

#ifndef GL_CLIENT_ACTIVE_TEXTURE
#define GL_CLIENT_ACTIVE_TEXTURE 0x84E1
#endif
#ifndef GL_MAX_TEXTURE_UNITS
#define GL_MAX_TEXTURE_UNITS 0x84E2
#endif
#ifndef GL_VERTEX_ARRAY
#define GL_VERTEX_ARRAY 0x8074
#endif
#ifndef GL_NORMAL_ARRAY
#define GL_NORMAL_ARRAY 0x8075
#endif
#ifndef GL_COLOR_ARRAY
#define GL_COLOR_ARRAY 0x8076
#endif
#ifndef GL_TEXTURE_COORD_ARRAY
#define GL_TEXTURE_COORD_ARRAY 0x8078
#endif

#ifndef GL_PERSPECTIVE_CORRECTION_HINT
#define GL_PERSPECTIVE_CORRECTION_HINT 0x0C50
#endif
#ifndef GL_POINT_SMOOTH_HINT
#define GL_POINT_SMOOTH_HINT 0x0C51
#endif
#ifndef GL_LINE_SMOOTH_HINT
#define GL_LINE_SMOOTH_HINT 0x0C52
#endif
#ifndef GL_POLYGON_SMOOTH_HINT
#define GL_POLYGON_SMOOTH_HINT 0x0C53
#endif

#ifndef GL_STACK_OVERFLOW
#define GL_STACK_OVERFLOW 0x0503
#endif
#ifndef GL_STACK_UNDERFLOW
#define GL_STACK_UNDERFLOW 0x0504
#endif

#ifndef GL_GENERATE_MIPMAP
#define GL_GENERATE_MIPMAP 0x8191
#endif

#ifndef GL_RGB5
#define GL_RGB5 GL_RGB565
#endif

// Texture data formats removed from ES 3.x. Mapped onto the closest
// sized one-channel/two-channel ES 3.x format so that uploads still work.
#ifndef GL_LUMINANCE
#define GL_LUMINANCE GL_RED
#endif
#ifndef GL_ALPHA
#define GL_ALPHA GL_RED
#endif
#ifndef GL_LUMINANCE_ALPHA
#define GL_LUMINANCE_ALPHA GL_RG
#endif
#ifndef GL_INTENSITY
#define GL_INTENSITY GL_RED
#endif

#ifndef GL_BGRA
#define GL_BGRA GL_RGBA
#endif
#ifndef GL_BGR
#define GL_BGR GL_RGB
#endif

// Primitive types removed from ES 3.x (fixed-function tesselator leftovers).
#ifndef GL_QUADS
#define GL_QUADS 0x0007
#endif
#ifndef GL_QUAD_STRIP
#define GL_QUAD_STRIP 0x0008
#endif
#ifndef GL_POLYGON
#define GL_POLYGON 0x0009
#endif

// Multitexture tokens the RTCW frontend still references by their ARB names.
#ifndef GL_TEXTURE0_ARB
#define GL_TEXTURE0_ARB GL_TEXTURE0
#endif
#ifndef GL_TEXTURE1_ARB
#define GL_TEXTURE1_ARB GL_TEXTURE1
#endif
#ifndef GL_TEXTURE2_ARB
#define GL_TEXTURE2_ARB GL_TEXTURE2
#endif
#ifndef GL_TEXTURE3_ARB
#define GL_TEXTURE3_ARB GL_TEXTURE3
#endif
#ifndef GL_MAX_TEXTURE_UNITS_ARB
#define GL_MAX_TEXTURE_UNITS_ARB 0x84E2
#endif

#ifndef GL_TEXTURE_CUBE_MAP
#define GL_TEXTURE_CUBE_MAP 0x8513
#endif
#ifndef GL_TEXTURE_1D
#define GL_TEXTURE_1D 0x0DE0
#endif

// GLS_ATEST bits from tr_local.h, needed here before tr_local.h defines
// them (identical redefinition is legal).
#ifndef GLS_ATEST_GT_0
#define GLS_ATEST_GT_0  0x10000000
#define GLS_ATEST_LT_80 0x20000000
#define GLS_ATEST_GE_80 0x40000000
#endif

// texenv modes from gles3_api.h (identical redefinition is legal)
#ifndef GLES3_TEXENV_MODULATE
#define GLES3_TEXENV_MODULATE 0
#define GLES3_TEXENV_ADD      1
#define GLES3_TEXENV_REPLACE  2
#endif

// misc desktop-only tokens still referenced by the frontend
#ifndef GL_STENCIL_INDEX
#define GL_STENCIL_INDEX 0x1901
#endif
#ifndef GL_LINE
#define GL_LINE 0x1B01
#endif
#ifndef GL_FILL
#define GL_FILL 0x1B02
#endif
#ifndef GL_BACK_LEFT
#define GL_BACK_LEFT 0x0402
#endif
#ifndef GL_BACK_RIGHT
#define GL_BACK_RIGHT 0x0403
#endif
#ifndef GL_EYE_PLANE
#define GL_EYE_PLANE 0x2502
#endif
// GL_NV_fog_distance
#ifndef GL_FOG_DISTANCE_MODE_NV
#define GL_FOG_DISTANCE_MODE_NV 0x855A
#define GL_EYE_RADIAL_NV        0x855B
#define GL_EYE_PLANE_ABSOLUTE_NV 0x855C
#endif

// sized/legacy texture internal formats still referenced by tr_image.c
#ifndef GL_LUMINANCE8
#define GL_LUMINANCE8 0x8040
#endif
#ifndef GL_LUMINANCE8_ALPHA8
#define GL_LUMINANCE8_ALPHA8 0x8045
#endif
#ifndef GL_RGB4_S3TC
#define GL_RGB4_S3TC 0x83A1
#endif
#ifndef GL_SRGB8_EXT
#define GL_SRGB8_EXT 0x8C41
#endif
#ifndef GL_SLUMINANCE_ALPHA_EXT
#define GL_SLUMINANCE_ALPHA_EXT 0x8C44
#endif
#ifndef GL_SLUMINANCE8_ALPHA8_EXT
#define GL_SLUMINANCE8_ALPHA8_EXT 0x8C45
#endif
#ifndef GL_SLUMINANCE_EXT
#define GL_SLUMINANCE_EXT 0x8C46
#endif
#ifndef GL_SLUMINANCE8_EXT
#define GL_SLUMINANCE8_EXT 0x8C47
#endif
#ifndef GL_COMPRESSED_LUMINANCE_ALPHA_LATC2_EXT
#define GL_COMPRESSED_LUMINANCE_ALPHA_LATC2_EXT 0x8C77
#endif
#ifndef GL_COMPRESSED_RGBA_BPTC_UNORM_ARB
#define GL_COMPRESSED_RGBA_BPTC_UNORM_ARB 0x8E8C
#endif
#ifndef GL_COMPRESSED_SRGB_ALPHA_BPTC_UNORM_ARB
#define GL_COMPRESSED_SRGB_ALPHA_BPTC_UNORM_ARB 0x8E8D
#endif

// GL_ATI_pn_triangles tokens (dead code paths, kept parseable)
#ifndef GL_PN_TRIANGLES_ATI
#define GL_PN_TRIANGLES_ATI                         0x6090
#define GL_MAX_PN_TRIANGLES_TESSELATION_LEVEL_ATI   0x6091
#define GL_PN_TRIANGLES_POINT_MODE_ATI              0x6092
#define GL_PN_TRIANGLES_NORMAL_MODE_ATI             0x6093
#define GL_PN_TRIANGLES_TESSELATION_LEVEL_ATI       0x6094
#define GL_PN_TRIANGLES_POINT_MODE_LINEAR_ATI       0x6095
#define GL_PN_TRIANGLES_POINT_MODE_CUBIC_ATI        0x6096
#define GL_PN_TRIANGLES_NORMAL_MODE_LINEAR_ATI      0x6097
#define GL_PN_TRIANGLES_NORMAL_MODE_QUADRATIC_ATI   0x6098
#endif

//---------------------------------------------------------------------
// glEnable/glDisable wrappers: most fixed-function enable tokens were
// removed in ES 2.x and produce GL_INVALID_ENUM at runtime, so only
// whitelisted caps reach the driver. GL_CLIP_PLANE0 is intercepted
// separately and drives the shader-backend clip plane instead.
//---------------------------------------------------------------------

extern GL_APICALL void GL_APIENTRY rtcw_gles3_real_glEnable(GLenum cap) __asm__("glEnable");
extern GL_APICALL void GL_APIENTRY rtcw_gles3_real_glDisable(GLenum cap) __asm__("glDisable");

static inline GLboolean rtcw_gles3_is_valid_enable(GLenum cap)
{
	switch (cap)
	{
	case GL_BLEND:
	case GL_CULL_FACE:
	case GL_DEPTH_TEST:
	case GL_SCISSOR_TEST:
	case GL_POLYGON_OFFSET_FILL:
	case GL_STENCIL_TEST:
		return (GLboolean) 1;
	default:
		return (GLboolean) 0;
	}
}

static inline void rtcw_gles3_glEnable(GLenum cap)
{
	if (cap == GL_CLIP_PLANE0)
	{
		gles3_SetClipPlane(NULL, qtrue);
		return;
	}
	if (rtcw_gles3_is_valid_enable(cap))
	{
		rtcw_gles3_real_glEnable(cap);
	}
}

static inline void rtcw_gles3_glDisable(GLenum cap)
{
	if (cap == GL_CLIP_PLANE0)
	{
		gles3_SetClipPlane(NULL, qfalse);
		return;
	}
	if (rtcw_gles3_is_valid_enable(cap))
	{
		rtcw_gles3_real_glDisable(cap);
	}
}

#define glEnable  rtcw_gles3_glEnable
#define glDisable rtcw_gles3_glDisable

//---------------------------------------------------------------------
// Matrix stack and current-color entry points are backed by real CPU
// implementations in gles3_draw.c (declared in gles3_api.h); they feed
// the u_MVP uniform and the raw-draw color of the shader backend.
//---------------------------------------------------------------------

#define glMatrixMode   gles3_MatrixMode
#define glLoadIdentity gles3_LoadIdentity
#define glLoadMatrixf  gles3_LoadMatrixf
#define glMultMatrixf  gles3_MultMatrixf
#define glPushMatrix   gles3_PushMatrix
#define glPopMatrix    gles3_PopMatrix
#define glTranslatef   gles3_Translatef
#define glScalef       gles3_Scalef
#define glRotatef      gles3_Rotatef
#define glOrthof       gles3_Orthof
#define glColor4f      gles3_Color4f

// declared in gles3_api.h; needed here for the inline helpers below
extern void gles3_Color4f(GLfloat r, GLfloat g, GLfloat b, GLfloat a);

static inline void glColor3f(GLfloat r, GLfloat g, GLfloat b)
{
	gles3_Color4f(r, g, b, 1.0f);
}

static inline void glColor3fv(const GLfloat *v)
{
	gles3_Color4f(v[0], v[1], v[2], 1.0f);
}

// qglOrtho in the RTCW frontend takes GLdouble (glOrtho); the backend
// matrix stack is float-only.
static inline void rtcw_gles3_Ortho(GLdouble left, GLdouble right, GLdouble bottom, GLdouble top, GLdouble nearVal, GLdouble farVal)
{
	gles3_Orthof((GLfloat)left, (GLfloat)right, (GLfloat)bottom, (GLfloat)top, (GLfloat)nearVal, (GLfloat)farVal);
}

static inline void rtcw_gles3_Color4ubv(const GLubyte *v)
{
	gles3_Color4f(v[0] / 255.0f, v[1] / 255.0f, v[2] / 255.0f, v[3] / 255.0f);
}

static inline void rtcw_gles3_Color4ub(GLubyte r, GLubyte g, GLubyte b, GLubyte a)
{
	gles3_Color4f(r / 255.0f, g / 255.0f, b / 255.0f, a / 255.0f);
}

//---------------------------------------------------------------------
// Texture environment: GL_MODULATE / GL_ADD / GL_REPLACE feed the
// texenv mode of the shader backend.
//---------------------------------------------------------------------

static inline void rtcw_gles3_TexEnvf(GLenum target, GLenum pname, GLfloat param)
{
	if (target == GL_TEXTURE_ENV && pname == GL_TEXTURE_ENV_MODE)
	{
		switch ((GLenum)param)
		{
		case GL_ADD:
			gles3_TexEnv(GLES3_TEXENV_ADD);
			break;
		case GL_REPLACE:
			gles3_TexEnv(GLES3_TEXENV_REPLACE);
			break;
		case GL_MODULATE:
		case GL_DECAL:
		default:
			gles3_TexEnv(GLES3_TEXENV_MODULATE);
			break;
		}
	}
}

//---------------------------------------------------------------------
// Alpha test: closest GLS_ATEST_* replication for the shader discard.
//---------------------------------------------------------------------

static inline void rtcw_gles3_AlphaFunc(GLenum func, GLclampf ref)
{
	if (ref <= 0.0f)
	{
		gles3_SetAlphaTest(0);
	}
	else if (func == GL_LESS)
	{
		gles3_SetAlphaTest(GLS_ATEST_LT_80);
	}
	else if (ref >= 0.5f)
	{
		gles3_SetAlphaTest(GLS_ATEST_GE_80);
	}
	else
	{
		gles3_SetAlphaTest(GLS_ATEST_GT_0);
	}
}

//---------------------------------------------------------------------
// Eye-space clip plane, implemented as a shader discard by the backend.
// Mirrors fixed-function semantics: qglClipPlane only stores the
// equation, qglEnable/qglDisable(GL_CLIP_PLANE0) turns the discard
// on/off with the stored plane.
//---------------------------------------------------------------------

static inline void rtcw_gles3_ClipPlane(GLenum plane, const GLdouble *equation)
{
	float eq[4];

	eq[0] = (float)equation[0];
	eq[1] = (float)equation[1];
	eq[2] = (float)equation[2];
	eq[3] = (float)equation[3];
	gles3_ClipPlaneEquation(eq);
}

//---------------------------------------------------------------------
// glHint: ES 3.x only accepts GL_GENERATE_MIPMAP_HINT (and the fragment
// derivative hint); the fixed-function hints produce GL_INVALID_ENUM.
//---------------------------------------------------------------------

extern GL_APICALL void GL_APIENTRY rtcw_gles3_real_glHint(GLenum target, GLenum mode) __asm__("glHint");

static inline void rtcw_gles3_glHint(GLenum target, GLenum mode)
{
	if (target == GL_GENERATE_MIPMAP_HINT)
	{
		rtcw_gles3_real_glHint(target, mode);
	}
}

#define glHint rtcw_gles3_glHint

//---------------------------------------------------------------------
// No-op stubs for fixed-function entry points removed from ES 3.x.
// The features behind them are scheduled for later milestones:
// immediate mode + client arrays (R2: scene drawing), fog (R3),
// compiled vertex arrays and PN triangles (dead code).
//---------------------------------------------------------------------

#define RTCW_GLES3_STUB0(name) \
	static inline void name(void) {}
#define RTCW_GLES3_STUB1(name, t1) \
	static inline void name(t1 a) { (void)a; }
#define RTCW_GLES3_STUB2(name, t1, t2) \
	static inline void name(t1 a, t2 b) { (void)a; (void)b; }
#define RTCW_GLES3_STUB3(name, t1, t2, t3) \
	static inline void name(t1 a, t2 b, t3 c) { (void)a; (void)b; (void)c; }
#define RTCW_GLES3_STUB4(name, t1, t2, t3, t4) \
	static inline void name(t1 a, t2 b, t3 c, t4 d) { (void)a; (void)b; (void)c; (void)d; }

RTCW_GLES3_STUB1(rtcw_gles3_Begin, GLenum)
RTCW_GLES3_STUB0(rtcw_gles3_End)
RTCW_GLES3_STUB2(rtcw_gles3_Vertex2f, GLfloat, GLfloat)
RTCW_GLES3_STUB3(rtcw_gles3_Vertex3f, GLfloat, GLfloat, GLfloat)
RTCW_GLES3_STUB1(rtcw_gles3_Vertex3fv, const GLfloat *)
RTCW_GLES3_STUB2(rtcw_gles3_TexCoord2f, GLfloat, GLfloat)
RTCW_GLES3_STUB1(rtcw_gles3_TexCoord2fv, const GLfloat *)
RTCW_GLES3_STUB1(rtcw_gles3_ArrayElement, GLint)
RTCW_GLES3_STUB4(rtcw_gles3_VertexPointer, GLint, GLenum, GLsizei, const GLvoid *)
RTCW_GLES3_STUB4(rtcw_gles3_TexCoordPointer, GLint, GLenum, GLsizei, const GLvoid *)
RTCW_GLES3_STUB4(rtcw_gles3_ColorPointer, GLint, GLenum, GLsizei, const GLvoid *)
RTCW_GLES3_STUB3(rtcw_gles3_NormalPointer, GLenum, GLsizei, const GLvoid *)
RTCW_GLES3_STUB1(rtcw_gles3_EnableClientState, GLenum)
RTCW_GLES3_STUB1(rtcw_gles3_DisableClientState, GLenum)
RTCW_GLES3_STUB2(rtcw_gles3_LockArrays, GLint, GLsizei)
RTCW_GLES3_STUB0(rtcw_gles3_UnlockArrays)
RTCW_GLES3_STUB1(rtcw_gles3_ShadeModel, GLenum)
RTCW_GLES3_STUB2(rtcw_gles3_PolygonMode, GLenum, GLenum)
RTCW_GLES3_STUB1(rtcw_gles3_DrawBuffer, GLenum)
RTCW_GLES3_STUB2(rtcw_gles3_Fogf, GLenum, GLfloat)
RTCW_GLES3_STUB2(rtcw_gles3_Fogfv, GLenum, const GLfloat *)
RTCW_GLES3_STUB2(rtcw_gles3_Fogi, GLenum, GLint)
RTCW_GLES3_STUB2(rtcw_gles3_PNTrianglesi, GLenum, GLint)
RTCW_GLES3_STUB2(rtcw_gles3_PNTrianglesf, GLenum, GLfloat)
RTCW_GLES3_STUB1(rtcw_gles3_ClientActiveTexture, GLenum)
RTCW_GLES3_STUB3(rtcw_gles3_MultiTexCoord2f, GLenum, GLfloat, GLfloat)

//---------------------------------------------------------------------
// qgl* mapping: everything the RTCW frontend calls through the qgl
// indirection. Core ES 3.x entry points go straight to libGLESv2.
//---------------------------------------------------------------------

#define qglBindTexture           glBindTexture
#define qglBlendFunc             glBlendFunc
#define qglClear                 glClear
#define qglClearColor            glClearColor
#define qglClearDepth            glClearDepthf
#define qglClearStencil          glClearStencil
#define qglColorMask             glColorMask
#define qglCullFace              glCullFace
#define qglDeleteTextures        glDeleteTextures
#define qglDepthFunc             glDepthFunc
#define qglDepthMask             glDepthMask
#define qglDepthRange            glDepthRangef
#define qglDisable               rtcw_gles3_glDisable
#define qglDrawArrays            glDrawArrays
#define qglDrawElements          glDrawElements
#define qglEnable                rtcw_gles3_glEnable
#define qglFinish                glFinish
#define qglGenTextures           glGenTextures
#define qglGetBooleanv           glGetBooleanv
#define qglGetError              glGetError
#define qglGetFloatv             glGetFloatv
#define qglGetIntegerv           glGetIntegerv
#define qglGetString             glGetString
#define qglGetStringi            glGetStringi
#define qglHint                  rtcw_gles3_glHint
#define qglIsEnabled             glIsEnabled
#define qglLineWidth             glLineWidth
#define qglPixelStorei           glPixelStorei
#define qglPolygonOffset         glPolygonOffset
#define qglReadPixels            glReadPixels
#define qglScissor               glScissor
#define qglStencilFunc           glStencilFunc
#define qglStencilMask           glStencilMask
#define qglStencilOp             glStencilOp
#define qglTexImage2D            glTexImage2D
#define qglTexParameterf         glTexParameterf
#define qglTexParameteri         glTexParameteri
#define qglTexSubImage2D         glTexSubImage2D
#define qglViewport              glViewport
#define qglActiveTextureARB      glActiveTexture

// fixed-function state feeding the shader backend
#define qglMatrixMode            gles3_MatrixMode
#define qglLoadIdentity          gles3_LoadIdentity
#define qglLoadMatrixf           gles3_LoadMatrixf
#define qglPushMatrix            gles3_PushMatrix
#define qglPopMatrix             gles3_PopMatrix
#define qglTranslatef            gles3_Translatef
#define qglOrtho                 rtcw_gles3_Ortho
#define qglColor3f               glColor3f
#define qglColor3fv              glColor3fv
#define qglColor4f               gles3_Color4f
#define qglColor4ubv             rtcw_gles3_Color4ubv
#define qglAlphaFunc             rtcw_gles3_AlphaFunc
#define qglTexEnvf               rtcw_gles3_TexEnvf
#define qglClipPlane             rtcw_gles3_ClipPlane

// no-op stubs (later milestones / dead code)
#define qglBegin                 rtcw_gles3_Begin
#define qglEnd                   rtcw_gles3_End
#define qglVertex2f              rtcw_gles3_Vertex2f
#define qglVertex3f              rtcw_gles3_Vertex3f
#define qglVertex3fv             rtcw_gles3_Vertex3fv
#define qglTexCoord2f            rtcw_gles3_TexCoord2f
#define qglTexCoord2fv           rtcw_gles3_TexCoord2fv
#define qglArrayElement          rtcw_gles3_ArrayElement
#define qglVertexPointer         rtcw_gles3_VertexPointer
#define qglTexCoordPointer       rtcw_gles3_TexCoordPointer
#define qglColorPointer          rtcw_gles3_ColorPointer
#define qglNormalPointer         rtcw_gles3_NormalPointer
#define qglEnableClientState     rtcw_gles3_EnableClientState
#define qglDisableClientState    rtcw_gles3_DisableClientState
#define qglLockArraysEXT         rtcw_gles3_LockArrays
#define qglUnlockArraysEXT       rtcw_gles3_UnlockArrays
#define qglShadeModel            rtcw_gles3_ShadeModel
#define qglPolygonMode           rtcw_gles3_PolygonMode
#define qglDrawBuffer            rtcw_gles3_DrawBuffer
#define qglFogf                  rtcw_gles3_Fogf
#define qglFogfv                 rtcw_gles3_Fogfv
#define qglFogi                  rtcw_gles3_Fogi
#define qglPNTrianglesiATI       rtcw_gles3_PNTrianglesi
#define qglPNTrianglesfATI       rtcw_gles3_PNTrianglesf
#define qglClientActiveTextureARB rtcw_gles3_ClientActiveTexture
#define qglMultiTexCoord2fARB    rtcw_gles3_MultiTexCoord2f

#endif // GL_GLES3_COMPAT_H
