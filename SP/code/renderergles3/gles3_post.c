/*
 * RTCW GLES3 renderer: offscreen FBO presentation module.
 *
 * Started as the minimal gamma post pass (ET:Legacy renderer_gles3 port,
 * see git history for the original header), extended for AuroraOS stage 2/3
 * per gameport/docs/fbo_module.md:
 *  - the frame renders into an offscreen FBO (RGBA8 + DEPTH24_STENCIL8)
 *    and a quad draws it to the default framebuffer (no glBlitFramebuffer)
 *  - the FBO size is decoupled from the window size (r_fboScale,
 *    r_fboMaxWidth/r_fboMaxHeight, built-in-panel budget); the engine sees
 *    the FBO size as the screen size (glConfig.vidWidth/vidHeight)
 *  - the content buffer is always landscape (RTCW has no portrait path)
 *  - r_fboRotate (0..3, wl_output_transform values) selects a precomputed
 *    rotation matrix applied to the quad POSITIONS in the vertex shader;
 *    UVs are passed through untouched
 */

#include "tr_local.h"

static struct cvar_s *r_gles3PostGamma;      ///< -1 force off, 0 auto, 1 force on (gamma legacy switch)
static struct cvar_s *r_fboRotate;           ///< 0..3: quad rotation, wl_output_transform values
static struct cvar_s *r_fboScale;            ///< content scale factor, default 1.0
static struct cvar_s *r_fboMaxWidth;         ///< optional hard ceiling, 0 = off
static struct cvar_s *r_fboMaxHeight;
static struct cvar_s *r_gles3CornerTest;    // TEMP: 4 colored content-corner markers + screen corner probes

static qboolean      gles3_postActive;
static GLuint        gles3_postFbo;
static GLuint        gles3_postColorTex;
static GLuint        gles3_postDepthStencilRb;
static GLuint        gles3_postProg;
static GLint         gles3_locGamma;
static GLint         gles3_locOverBright;
static GLint         gles3_locTex;
static GLint         gles3_locRotation;

static int           gles3_postWidth;        ///< FBO (content) size
static int           gles3_postHeight;
static int           gles3_windowWidth;      ///< real window size (never rotated)
static int           gles3_windowHeight;
static int           gles3_panelLong;        ///< built-in panel budget, captured once
static int           gles3_panelShort;
static int           gles3_rotation;         ///< current wl_output_transform (0..3)
static float         gles3_scaleFactor;
static int           gles3_blitX0;           ///< letterbox bars, window space
static int           gles3_blitY0;
static float         gles3_rotationMats[4][4];  ///< mat2, column-major, prepared once

// quad corners in NDC and their UVs, indexed by gl_VertexID; the UVs are
// passed to the fragment shader exactly as written (no transform)
static const char *gles3_gammaVert =
	"#version 300 es\n"
	"precision highp float;\n"
	"uniform mat2 u_Rotation;\n"
	"out vec2 v_tc;\n"
	"const vec2 P[4] = vec2[4](vec2(-1.0,-1.0), vec2(1.0,-1.0), vec2(-1.0,1.0), vec2(1.0,1.0));\n"
	"const vec2 T[4] = vec2[4](vec2(0.0,0.0), vec2(1.0,0.0), vec2(0.0,1.0), vec2(1.0,1.0));\n"
	"void main(void)\n"
	"{\n"
	"	gl_Position = vec4(u_Rotation * P[gl_VertexID], 0.0, 1.0);\n"
	"	v_tc = T[gl_VertexID];\n"
	"}\n";

static const char *gles3_gammaFrag =
	"#version 300 es\n"
	"precision highp float;\n"
	"uniform sampler2D u_Tex0;\n"
	"uniform float u_Gamma;\n"        // 1.0 / r_gamma
	"uniform float u_OverBright;\n"   // 1 << tr.overbrightBits
	"in vec2 v_tc;\n"
	"out vec4 o_color;\n"
	"void main(void)\n"
	"{\n"
	"	vec3 base = texture(u_Tex0, v_tc).rgb;\n"
	"	o_color = vec4(pow(base, vec3(u_Gamma)) * u_OverBright, 1.0);\n"
	"}\n";

static GLuint gles3_CompileProgram(const char *vs, const char *fs)
{
	GLuint prog, v, f;
	GLint  ok;
	char   log[1024];

	v = glCreateShader(GL_VERTEX_SHADER);
	glShaderSource(v, 1, &vs, NULL);
	glCompileShader(v);
	glGetShaderiv(v, GL_COMPILE_STATUS, &ok);
	if (!ok)
	{
		glGetShaderInfoLog(v, sizeof(log), NULL, log);
		Ren_Print("gles3: gamma vertex shader error: %s\n", log);
		glDeleteShader(v);
		return 0;
	}

	f = glCreateShader(GL_FRAGMENT_SHADER);
	glShaderSource(f, 1, &fs, NULL);
	glCompileShader(f);
	glGetShaderiv(f, GL_COMPILE_STATUS, &ok);
	if (!ok)
	{
		glGetShaderInfoLog(f, sizeof(log), NULL, log);
		Ren_Print("gles3: gamma fragment shader error: %s\n", log);
		glDeleteShader(v);
		glDeleteShader(f);
		return 0;
	}

	prog = glCreateProgram();
	glAttachShader(prog, v);
	glAttachShader(prog, f);
	glLinkProgram(prog);
	glGetProgramiv(prog, GL_LINK_STATUS, &ok);
	if (!ok)
	{
		glGetProgramInfoLog(prog, sizeof(log), NULL, log);
		Ren_Print("gles3: gamma program link error: %s\n", log);
		glDeleteProgram(prog);
		prog = 0;
	}

	glDeleteShader(v);
	glDeleteShader(f);
	return prog;
}

static void gles3_DeleteTargets(void)
{
	if (gles3_postColorTex)
	{
		glDeleteTextures(1, &gles3_postColorTex);
		gles3_postColorTex = 0;
	}
	if (gles3_postDepthStencilRb)
	{
		glDeleteRenderbuffers(1, &gles3_postDepthStencilRb);
		gles3_postDepthStencilRb = 0;
	}
	if (gles3_postFbo)
	{
		glDeleteFramebuffers(1, &gles3_postFbo);
		gles3_postFbo = 0;
	}
}

static qboolean gles3_CreateTargets(int width, int height)
{
	GLenum status;

	glGenFramebuffers(1, &gles3_postFbo);
	glBindFramebuffer(GL_FRAMEBUFFER, gles3_postFbo);

	glGenTextures(1, &gles3_postColorTex);
	glBindTexture(GL_TEXTURE_2D, gles3_postColorTex);
	// keep the GL_Bind cache coherent with this direct bind
	glState.currenttextures[glState.currenttmu] = gles3_postColorTex;
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
	glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, gles3_postColorTex, 0);

	glGenRenderbuffers(1, &gles3_postDepthStencilRb);
	glBindRenderbuffer(GL_RENDERBUFFER, gles3_postDepthStencilRb);
	glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH24_STENCIL8, width, height);
	glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, gles3_postDepthStencilRb);
	glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_STENCIL_ATTACHMENT, GL_RENDERBUFFER, gles3_postDepthStencilRb);

	status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
	if (status != GL_FRAMEBUFFER_COMPLETE)
	{
		Ren_Print("gles3: post FBO incomplete (0x%x), post pass disabled\n", status);
		glBindFramebuffer(GL_FRAMEBUFFER, 0);
		gles3_DeleteTargets();
		return qfalse;
	}

	glBindFramebuffer(GL_FRAMEBUFFER, 0);
	return qtrue;
}

//---------------------------------------------------------------------
// FBO module: size / scale / rotation / letterbox (fbo_module.md)
//---------------------------------------------------------------------

// mat2 is column-major in GLSL: arguments are (col0, col1)
static void gles3_fbo_init_rotation_mats(void)
{
	// 0 deg
	gles3_rotationMats[0][0] =  1.0f; gles3_rotationMats[0][1] =  0.0f;
	gles3_rotationMats[0][2] =  0.0f; gles3_rotationMats[0][3] =  1.0f;
	// 90 deg (WL_OUTPUT_TRANSFORM_90): wayland's transform is
	// counter-clockwise, and CCW in the user's y-down view is CW in GL's
	// y-up NDC: x' = -y, y' = x. Verified numerically by the corner test
	// (r_gles3CornerTest): content TL must land at the screen's BL.
	// (Column-major mat2 constructor: (col0.x, col0.y, col1.x, col1.y).)
	gles3_rotationMats[1][0] =  0.0f; gles3_rotationMats[1][1] =  1.0f;
	gles3_rotationMats[1][2] = -1.0f; gles3_rotationMats[1][3] =  0.0f;
	// 180 deg
	gles3_rotationMats[2][0] = -1.0f; gles3_rotationMats[2][1] =  0.0f;
	gles3_rotationMats[2][2] =  0.0f; gles3_rotationMats[2][3] = -1.0f;
	// 270 deg (WL_OUTPUT_TRANSFORM_270)
	gles3_rotationMats[3][0] =  0.0f; gles3_rotationMats[3][1] = -1.0f;
	gles3_rotationMats[3][2] =  1.0f; gles3_rotationMats[3][3] =  0.0f;
}

/*
 * Computes the FBO (content) buffer size, decoupled from the window size.
 * The buffer is ALWAYS landscape (RTCW's 2D layer and 3D projection have no
 * portrait path), scaled by r_fboScale and capped against the built-in
 * panel's dimensions (captured once at startup), with
 * r_fboMaxWidth/r_fboMaxHeight as an optional hard ceiling on top.
 */
static void gles3_fbo_compute_size(int *outW, int *outH)
{
	int   w = gles3_windowWidth;
	int   h = gles3_windowHeight;
	float scale = r_fboScale->value;

	if (w < 1) w = 1;
	if (h < 1) h = 1;

	// always landscape
	if (h > w)
	{
		int tmp = w; w = h; h = tmp;
	}

	if (scale > 0.0f)
	{
		w = (int)(w * scale);
		h = (int)(h * scale);
	}

	if (gles3_panelLong == 0)
	{
		gles3_panelLong  = (gles3_windowWidth >= gles3_windowHeight) ? gles3_windowWidth  : gles3_windowHeight;
		gles3_panelShort = (gles3_windowWidth >= gles3_windowHeight) ? gles3_windowHeight : gles3_windowWidth;
		Ren_Print("[GLES3] FBO budget from the built-in panel: %dx%d\n",
		          gles3_panelLong, gles3_panelShort);
	}

	{
		float capScale = (scale > 0.0f) ? scale : 1.0f;
		float limW = gles3_panelLong  * capScale;
		float limH = gles3_panelShort * capScale;
		float f;

		// optional absolute ceiling on top of the panel budget
		if (r_fboMaxWidth->integer > 0 && r_fboMaxHeight->integer > 0)
		{
			float hardLong  = r_fboMaxWidth->integer  * capScale;
			float hardShort = r_fboMaxHeight->integer * capScale;
			if (hardShort > hardLong)
			{
				float tmp = hardLong; hardLong = hardShort; hardShort = tmp;
			}
			if (hardLong  < limW) limW = hardLong;
			if (hardShort < limH) limH = hardShort;
		}

		f = 1.0f;
		if (w > limW)
		{
			f = limW / (float)w;
		}
		if (h * f > limH)
		{
			f = limH / (float)h;
		}

		if (f < 1.0f)
		{
			int newW = (int)(w * f);
			int newH = (int)(h * f);
			Ren_Print("[GLES3] FBO capped %dx%d -> %dx%d (budget %.0fx%.0f)\n",
			          w, h, newW, newH, limW, limH);
			w = newW;
			h = newH;
		}
	}

	if (w < 1) w = 1;
	if (h < 1) h = 1;

	*outW = w;
	*outH = h;
}

/*
 * Letterbox bars (window space) for the final quad. The on-screen footprint
 * of the buffer is transposed by a 90/270 rotation, so the aspect math runs
 * on the footprint (effW x effH), not on the buffer storage size. For a pure
 * transposition the footprint equals the window exactly and there are no
 * bars.
 */
static void gles3_fbo_update_letterbox(void)
{
	qboolean rotated = (gles3_rotation == 1 || gles3_rotation == 3);
	int      effW    = rotated ? gles3_postHeight : gles3_postWidth;
	int      effH    = rotated ? gles3_postWidth  : gles3_postHeight;
	float    windowAspect, contentAspect, scale;

	gles3_blitX0 = 0;
	gles3_blitY0 = 0;

	if (gles3_windowWidth == effW && gles3_windowHeight == effH)
	{
		return;
	}

	windowAspect  = (float)gles3_windowWidth / (float)gles3_windowHeight;
	contentAspect = (float)effW / (float)effH;

	if (windowAspect >= contentAspect)
	{
		scale = (float)gles3_windowHeight / (float)effH;
		gles3_blitX0 = (int)((gles3_windowWidth - scale * (float)effW) / 2.0f);
	}
	else
	{
		scale = (float)gles3_windowWidth / (float)effW;
		gles3_blitY0 = (int)((gles3_windowHeight - scale * (float)effH) / 2.0f);
	}
}

/*
 * set_rotation from fbo_module.md: switches the active precomputed matrix,
 * no per-frame work. Rotation never changes the buffer size -- only the
 * quad transform and the letterbox footprint.
 */
static void gles3_fbo_set_rotation(int rotation)
{
	if (rotation < 0)
		rotation = 0;
	if (rotation > 3)
		rotation = 3;

	if (rotation == gles3_rotation)
	{
		return;
	}

	gles3_rotation = rotation;
	gles3_fbo_update_letterbox();

	Ren_Print("[GLES3] FBO set_rotation %d (mat2 [%g %g %g %g]), letterbox +%d+%d\n",
	          gles3_rotation,
	          gles3_rotationMats[gles3_rotation][0], gles3_rotationMats[gles3_rotation][1],
	          gles3_rotationMats[gles3_rotation][2], gles3_rotationMats[gles3_rotation][3],
	          gles3_blitX0, gles3_blitY0);
}

qboolean gles3_PostInit(void)
{
	r_gles3PostGamma = ri.Cvar_Get("r_gles3PostGamma", "0", CVAR_ARCHIVE);
	r_fboRotate      = ri.Cvar_Get("r_fboRotate", "0", CVAR_ARCHIVE);
	r_fboScale       = ri.Cvar_Get("r_fboScale", "1.0", CVAR_ARCHIVE);
	r_fboMaxWidth    = ri.Cvar_Get("r_fboMaxWidth", "0", CVAR_ARCHIVE);
	r_fboMaxHeight   = ri.Cvar_Get("r_fboMaxHeight", "0", CVAR_ARCHIVE);
	r_gles3CornerTest = ri.Cvar_Get("r_gles3CornerTest", "0", CVAR_TEMP);

	// The real window size comes from the SDL layer's readback
	// (gles3_FBO_SetWindowSize at the end of GLimp_SetMode, which runs
	// before R_Init reaches us), NOT from glConfig's requested mode -
	// on a compositor-driven fullscreen window the requested mode and the
	// actual drawable routinely disagree (the portrait-panel bug).
	if (gles3_windowWidth <= 0 || gles3_windowHeight <= 0)
	{
		// no readback happened (unreachable on the normal init path) -
		// fall back to glConfig and say it loudly
		Ren_Print("[GLES3] WARNING: no window readback before PostInit, falling back to glConfig %dx%d\n",
		          glConfig.vidWidth, glConfig.vidHeight);
		gles3_windowWidth  = glConfig.vidWidth;
		gles3_windowHeight = glConfig.vidHeight;
	}

	gles3_fbo_init_rotation_mats();
	gles3_rotation    = 0;
	gles3_scaleFactor = r_fboScale->value;

	gles3_fbo_compute_size(&gles3_postWidth, &gles3_postHeight);

	{
		qboolean forceActive = qfalse;
#ifdef AURORA
		// the FBO module is the presentation path on AuroraOS (rotation
		// needs the quad regardless of the hardware gamma situation)
		forceActive = qtrue;
#endif
		if (r_gles3PostGamma->integer > 0)
		{
			gles3_postActive = qtrue;
		}
		else if (r_gles3PostGamma->integer < 0)
		{
			gles3_postActive = qfalse;
		}
		else
		{
			// auto: post pass replaces the hardware gamma ramp where none
			// exists (r_ignorehwgamma also lands here, by design)
			gles3_postActive = !glConfig.deviceSupportsGamma;
		}

		// rotation/scaling require the quad path even with hardware gamma
		if (r_fbo->integer && (r_fboRotate->integer != 0 || r_fboScale->value != 1.0f))
		{
			gles3_postActive = qtrue;
		}

		if (forceActive)
		{
			// the FBO module is the presentation path on AuroraOS
			// (r_fbo-эквивалент принудительно 1)
			gles3_postActive = qtrue;
		}
	}

	if (!gles3_postActive)
	{
		Ren_Print("[GLES3] gamma: hardware ramp (SDL_SetWindowGammaRamp)\n");
		return qfalse;
	}

	gles3_postProg = gles3_CompileProgram(gles3_gammaVert, gles3_gammaFrag);
	if (!gles3_postProg)
	{
		Ren_Print("[GLES3] gamma: post pass DISABLED (gamma program failed)\n");
		gles3_postActive = qfalse;
		return qfalse;
	}

	gles3_locGamma      = glGetUniformLocation(gles3_postProg, "u_Gamma");
	gles3_locOverBright = glGetUniformLocation(gles3_postProg, "u_OverBright");
	gles3_locTex        = glGetUniformLocation(gles3_postProg, "u_Tex0");
	gles3_locRotation   = glGetUniformLocation(gles3_postProg, "u_Rotation");

	if (!gles3_CreateTargets(gles3_postWidth, gles3_postHeight))
	{
		gles3_postActive = qfalse;
		return qfalse;
	}

	// engine sees the FBO size as the screen size
	Ren_Print("[GLES3] FBO init: window %dx%d -> content %dx%d (glConfig was %dx%d)\n",
	          gles3_windowWidth, gles3_windowHeight, gles3_postWidth, gles3_postHeight,
	          glConfig.vidWidth, glConfig.vidHeight);
	glConfig.vidWidth  = gles3_postWidth;
	glConfig.vidHeight = gles3_postHeight;
	glConfig.windowAspect = (float)gles3_postWidth / (float)gles3_postHeight;

	gles3_rotation = 0;
	gles3_fbo_set_rotation(r_fboRotate->integer);

	Ren_Print("[GLES3] FBO post pass: %dx%d content in %dx%d window (rotation %d, scale %.2f)\n",
	          gles3_postWidth, gles3_postHeight, gles3_windowWidth, gles3_windowHeight,
	          gles3_rotation, gles3_scaleFactor);

	gles3_PostBeginFrame();
	return qtrue;
}

void gles3_PostShutdown(void)
{
	gles3_DeleteTargets();

	if (gles3_postProg)
	{
		glDeleteProgram(gles3_postProg);
		gles3_postProg = 0;
	}

	gles3_postActive = qfalse;
}

qboolean gles3_PostActive(void)
{
	return gles3_postActive;
}

// Screenshots/levelshots read the CONTENT from the capture FBO
// (glConfig-sized), never the letterboxed window framebuffer
void gles3_FBO_BindForRead(void)
{
	if (gles3_postActive)
	{
		glBindFramebuffer(GL_READ_FRAMEBUFFER, gles3_postFbo);
	}
}

void gles3_FBO_UnbindRead(void)
{
	glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
}

void gles3_FBO_GetWindowSize(int *width, int *height)
{
	if (width)  *width  = gles3_windowWidth;
	if (height) *height = gles3_windowHeight;
}

/*
 * Single writer for the real (never rotated/scaled) window size. Called
 * from the SDL layer (sdl_glimp.c, same module): at the end of
 * GLimp_SetMode with the ACTUAL drawable size read back after window
 * creation / fullscreen switch, and from GLimp_EndFrame when a resize
 * arrives. Only the window dims and the letterbox are updated here -
 * the FBO (content) size is window-independent (quake3e cefa111) and is
 * NOT recomputed at runtime; a resize never needs a vid_restart.
 */
void gles3_FBO_SetWindowSize(int width, int height)
{
	if (width <= 0 || height <= 0)
	{
		return;
	}
	if (width == gles3_windowWidth && height == gles3_windowHeight)
	{
		return;
	}

	Ren_Print("[GLES3] FBO window size update %dx%d -> %dx%d\n",
	          gles3_windowWidth, gles3_windowHeight, width, height);

	gles3_windowWidth  = width;
	gles3_windowHeight = height;

	if (gles3_postActive)
	{
		gles3_fbo_update_letterbox();
	}
}

void gles3_PostBeginFrame(void)
{
	if (!gles3_postActive)
	{
		return;
	}

	// cvar-driven changes: rotation needs no realloc, scale does
	if (r_fboRotate->modified)
	{
		r_fboRotate->modified = qfalse;
		gles3_fbo_set_rotation(r_fboRotate->integer);
	}

	if (r_fboScale->modified || r_fboMaxWidth->modified || r_fboMaxHeight->modified)
	{
		int newW, newH;

		r_fboScale->modified      = qfalse;
		r_fboMaxWidth->modified   = qfalse;
		r_fboMaxHeight->modified  = qfalse;

		gles3_scaleFactor = r_fboScale->value;
		gles3_fbo_compute_size(&newW, &newH);

		if (newW != gles3_postWidth || newH != gles3_postHeight)
		{
			gles3_DeleteTargets();
			gles3_postWidth  = newW;
			gles3_postHeight = newH;
			if (!gles3_CreateTargets(newW, newH))
			{
				gles3_postActive = qfalse;
				return;
			}

			glConfig.vidWidth  = newW;
			glConfig.vidHeight = newH;
			Ren_Print("[GLES3] FBO resized to %dx%d\n", newW, newH);
		}

		gles3_fbo_update_letterbox();
	}

	glBindFramebuffer(GL_DRAW_FRAMEBUFFER, gles3_postFbo);
	glViewport(0, 0, gles3_postWidth, gles3_postHeight);
	// a clear issued before the first RB_SetGL2D / SetViewportAndScissor
	// must not inherit a stale box (corner markers, previous FBO size)
	glScissor(0, 0, gles3_postWidth, gles3_postHeight);
}

static void gles3_CornerMarkers(void)
{
	// 4 distinct 64px markers at the CONTENT corners (GL scissor is y-up):
	// BL=white, BR=blue, TL=red, TR=green - drawn into the FBO, so the
	// screen-side probes show exactly where each content corner landed
	// (rotation / flip / displacement all visible as a color->corner map)
	static const float colors[4][4] = {
		{ 1.0f, 1.0f, 1.0f, 1.0f },  // BL white
		{ 0.0f, 0.0f, 1.0f, 1.0f },  // BR blue
		{ 1.0f, 0.0f, 0.0f, 1.0f },  // TL red
		{ 0.0f, 1.0f, 0.0f, 1.0f },  // TR green
	};
	static const int px[4] = { 0, 1, 0, 1 };   // x: left/left' ...
	static const int py[4] = { 0, 0, 1, 1 };   // y: bottom/top
	int i;

	glEnable(GL_SCISSOR_TEST);
	for (i = 0; i < 4; i++)
	{
		int x = px[i] ? gles3_postWidth - 64 : 0;
		int y = py[i] ? gles3_postHeight - 64 : 0;

		glScissor(x, y, 64, 64);
		glClearColor(colors[i][0], colors[i][1], colors[i][2], 1.0f);
		glClear(GL_COLOR_BUFFER_BIT);
	}
	// restore the engine's always-on scissor test (box: next RB_SetGL2D)
	glEnable(GL_SCISSOR_TEST);
	glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
}

void gles3_PostEndFrame(void)
{
	float gamma, overBright;

	if (!gles3_postActive)
	{
		return;
	}

	if (r_gles3CornerTest && r_gles3CornerTest->integer)
	{
		gles3_CornerMarkers();
	}

	// T1 diagnostics: numeric probe of the captured scene. The FBO is only
	// bound as DRAW framebuffer during the frame, so point READ at it here
	// and restore the previous binding afterwards.
	if (r_gles3Probe && r_gles3Probe->integer)
	{
		GLint prevRead = 0;

		glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &prevRead);
		glBindFramebuffer(GL_READ_FRAMEBUFFER, gles3_postFbo);
		gles3_ProbeFrame("scene");
		glBindFramebuffer(GL_READ_FRAMEBUFFER, prevRead);
	}

	// tiled-GPU hint: depth/stencil of the capture FBO are dead after
	// the last draw of the frame, don't flush them to memory
	{
		GLenum attachments[2];

		attachments[0] = GL_DEPTH_ATTACHMENT;
		attachments[1] = GL_STENCIL_ATTACHMENT;
		glInvalidateFramebuffer(GL_FRAMEBUFFER, 2, attachments);
	}

	glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);

	// the engine keeps GL_SCISSOR_TEST enabled for the whole frame
	// (GL_SetDefaultState) and leaves its last box in FBO space (RB_SetGL2D:
	// 0,0,2400x1080). On the 1080x2400 window that box clipped the quad and
	// the bar clear to the bottom 1080 rows (the corner test used to hide
	// it: gles3_CornerMarkers() left the scissor test disabled).
	glDisable(GL_SCISSOR_TEST);

	// letterbox bars: the default framebuffer is not covered by the quad
	// there, clear it once per frame
	if (gles3_blitX0 || gles3_blitY0)
	{
		glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
		glClear(GL_COLOR_BUFFER_BIT);
	}

	// quad viewport is the window minus the letterbox bars (window space,
	// never the FBO size)
	glViewport(gles3_blitX0, gles3_blitY0,
	           gles3_windowWidth - 2 * gles3_blitX0, gles3_windowHeight - 2 * gles3_blitY0);

	// keep the GL_State / GL_Cull tracking coherent with the real state
	GL_State(GLS_DEPTHTEST_DISABLE | GLS_SRCBLEND_ONE | GLS_DSTBLEND_ZERO);
	GL_Cull(CT_TWO_SIDED);

	glUseProgram(gles3_postProg);

	// the gamma quad reads no vertex attributes
	glDisableVertexAttribArray(0);
	glDisableVertexAttribArray(1);
	glDisableVertexAttribArray(2);
	glDisableVertexAttribArray(3);

	gamma      = 1.0f / r_gamma->value;
	overBright = (float)(1 << tr.overbrightBits);
	if (gles3_locGamma >= 0)
	{
		glUniform1f(gles3_locGamma, gamma);
	}
	if (gles3_locOverBright >= 0)
	{
		glUniform1f(gles3_locOverBright, overBright);
	}
	if (gles3_locTex >= 0)
	{
		glUniform1i(gles3_locTex, 0);
	}
	if (gles3_locRotation >= 0)
	{
		glUniformMatrix2fv(gles3_locRotation, 1, GL_FALSE, gles3_rotationMats[gles3_rotation]);
	}

	GL_SelectTexture(0);
	glBindTexture(GL_TEXTURE_2D, gles3_postColorTex);
	// GL_Bind caches bindings in glState.currenttextures; sync the cache
	// with this direct bind or the first bind of the next frame may be
	// wrongly skipped (jedi f1d5c2f)
	glState.currenttextures[0] = gles3_postColorTex;

	glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);

	// T1 diagnostics: numeric probe of the default framebuffer after the blit
	gles3_ProbeFrame("screen");

	if (r_gles3CornerTest && r_gles3CornerTest->integer)
	{
		// 9x glReadPixels on the default framebuffer is a full pipeline
		// sync per read - on tiled mobile GPUs that floors the framerate,
		// so probe only every 30th frame (markers above draw every frame)
		static int cornerProbeCountdown = 0;

		if (--cornerProbeCountdown <= 0)
		{
		static const char *names[9] = { "BL", "BR", "TL", "TR", "B", "R", "T", "L", "C" };
		static const float fx[9] = { 0.02f, 0.98f, 0.02f, 0.98f, 0.5f, 0.98f, 0.5f, 0.02f, 0.5f };
		static const float fy[9] = { 0.02f, 0.02f, 0.98f, 0.98f, 0.02f, 0.5f, 0.98f, 0.5f, 0.5f };
		GLint prevRead = 0;
		int i;

		glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &prevRead);
		glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);

		for (i = 0; i < 9; i++)
		{
			byte buf[8 * 8 * 4];
			int px = (int)(fx[i] * gles3_windowWidth) - 4;
			int py = (int)(fy[i] * gles3_windowHeight) - 4;   // fy in GL y-up: 0.02 ~ bottom
			unsigned int r = 0, g = 0, b = 0, n;
			int j;

			if (px < 0) px = 0;
			if (py < 0) py = 0;
			glReadPixels(px, py, 8, 8, GL_RGBA, GL_UNSIGNED_BYTE, buf);
			for (j = 0; j < 64; j++)
			{
				r += buf[j * 4 + 0];
				g += buf[j * 4 + 1];
				b += buf[j * 4 + 2];
			}
			n = 64;
			Ren_Print("[GLES3-CORNER] screen %s=(%u,%u,%u)\n", names[i], r / n, g / n, b / n);
		}

		glBindFramebuffer(GL_READ_FRAMEBUFFER, prevRead);

		cornerProbeCountdown = 30;
		}
	}

	// back to the engine's invariant (it never re-enables the test itself);
	// the box is reset by the next RB_SetGL2D / SetViewportAndScissor
	glEnable(GL_SCISSOR_TEST);

	// the next backend draw must rebind its program and attributes
	gles3_InvalidatePipelineState();
}
