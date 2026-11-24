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
 * @file renderer_gles3/gles3_shader.c
 *
 * ESSL 300 es shader sources and the on-demand program cache.
 *
 * Following the quake3e renderergles3 approach, the small fixed set of
 * renderer1 combine modes is expressed as shader variants selected by
 * preprocessor defines instead of texture environments:
 *
 *   units   - 1 or 2 bound texture units (lightmap lives in unit 1)
 *   texMode - modulate / add / replace combine for the second unit
 *   atest   - alpha test discard (GLS_ATEST_* replication)
 *
 * All colors and texture coordinates (including lightmap ST, environment
 * mapping, fog coordinates) are computed on the CPU by the existing
 * ComputeColors()/ComputeTexCoords() code, so the vertex shader only
 * transforms and passes everything through.
 */

#include "../qcommon/q_shared.h"
#include "tr_local.h"

//---------------------------------------------------------------------
// Shader sources
//---------------------------------------------------------------------

static const char *gles3_gen_vp =
	"#version 300 es\n"
	"precision highp float;\n"
	"uniform mat4 u_MVP;\n"
	"#if defined(USE_FOG) || defined(USE_CLIP)\n"
	"uniform mat4 u_MV;\n"
	"#endif\n"
	"#ifdef USE_CLIP\n"
	"uniform vec4 u_ClipPlane;\n"
	"out vec3 v_viewPos;\n"
	"#endif\n"
	"#ifdef USE_FOG\n"
	"out float v_fogDist;\n"
	"#endif\n"
	"in vec3 in_pos;\n"
	"in vec4 in_color;\n"
	"in vec2 in_st0;\n"
	"#ifdef USE_ST1\n"
	"in vec2 in_st1;\n"
	"out vec2 v_st1;\n"
	"#endif\n"
	"out vec4 v_color;\n"
	"out vec2 v_st0;\n"
	"void main()\n"
	"{\n"
	"	gl_Position = u_MVP * vec4(in_pos, 1.0);\n"
	"	v_color = in_color;\n"
	"	v_st0 = in_st0;\n"
	"#ifdef USE_ST1\n"
	"	v_st1 = in_st1;\n"
	"#endif\n"
	"#if defined(USE_FOG) || defined(USE_CLIP)\n"
	"	vec4 viewPos = u_MV * vec4(in_pos, 1.0);\n"
	"#endif\n"
	"#ifdef USE_CLIP\n"
	"	v_viewPos = viewPos.xyz;\n"
	"#endif\n"
	"#ifdef USE_FOG\n"
	"	v_fogDist = -viewPos.z;\n"
	"#endif\n"
	"}\n";

static const char *gles3_gen_fp =
	"#version 300 es\n"
	"precision highp float;\n"
	"uniform sampler2D u_tex0;\n"
	"#if defined(USE_TEX1) || defined(USE_TEXMODE_REPLACE)\n"
	"uniform sampler2D u_tex1;\n"
	"#endif\n"
	"#ifdef USE_ST1\n"
	"in vec2 v_st1;\n"
	"#endif\n"
	"#ifdef USE_FOG\n"
	"uniform vec4 u_FogColor;\n"
	"uniform vec4 u_FogParams; // mode, density, start, end\n"
	"in float v_fogDist;\n"
	"#endif\n"
	"#ifdef USE_CLIP\n"
	"uniform vec4 u_ClipPlane;\n"
	"in vec3 v_viewPos;\n"
	"#endif\n"
	"in vec4 v_color;\n"
	"in vec2 v_st0;\n"
	"out vec4 out_color;\n"
	"void main()\n"
	"{\n"
	"#ifdef USE_CLIP\n"
	"	if (dot(v_viewPos, u_ClipPlane.xyz) + u_ClipPlane.w < 0.0) { discard; }\n"
	"#endif\n"
	"	vec4 c0 = texture(u_tex0, v_st0);\n"
	"#ifdef USE_TEXMODE_REPLACE\n"
	"	vec4 base = texture(u_tex1, v_st0);\n"
	"#else\n"
	"	vec4 base = c0 * v_color;\n"
	"#ifdef USE_TEX1\n"
	"	vec4 c1 = texture(u_tex1, v_st1);\n"
	"	#if defined(USE_TEXMODE_ADD)\n"
	"	base = vec4(base.rgb + c1.rgb, base.a * c1.a);\n"
	"	#else\n"
	"	base = base * c1;\n"
	"	#endif\n"
	"#endif\n"
	"#endif\n"
	"#ifdef USE_ATEST_GT0\n"
	"	if (base.a <= 0.0) { discard; }\n"
	"#endif\n"
	"#ifdef USE_ATEST_LT80\n"
	"	if (base.a >= 0.5) { discard; }\n"
	"#endif\n"
	"#ifdef USE_ATEST_GE80\n"
	"	if (base.a < 0.5) { discard; }\n"
	"#endif\n"
	"#ifdef USE_FOG\n"
	"	float fogF;\n"
	"	if (u_FogParams.x > 4096.0) {\n"                          // GL_LINEAR 0x2601
	"		fogF = clamp((u_FogParams.w - v_fogDist) / max(u_FogParams.w - u_FogParams.z, 0.001), 0.0, 1.0);\n"
	"	} else if (u_FogParams.x > 2048.0) {\n"                   // GL_EXP2 0x0801
	"		fogF = exp(-u_FogParams.y * u_FogParams.y * v_fogDist * v_fogDist);\n"
	"	} else {\n"                                               // GL_EXP 0x0800
	"		fogF = exp(-u_FogParams.y * v_fogDist);\n"
	"	}\n"
	"	base.rgb = mix(u_FogColor.rgb, base.rgb, clamp(fogF, 0.0, 1.0));\n"
	"#endif\n"
	"	out_color = base;\n"
	"}\n";

//---------------------------------------------------------------------
// Program cache
//---------------------------------------------------------------------

#define GLES3_MAX_PROGRAMS (2 * 3 * 4 * 2 * 2)  // units * texMode * atest * fog * clip

typedef struct
{
	GLuint prog;
	int    units;
	int    texMode;
	int    atest;
	int    fog;
	int    clip;
	qboolean inUse;

	// resolved uniform locations (-1 when the variant does not use them)
	int    locMVP;
	int    locMV;
	int    locFogColor;
	int    locFogParams;
	int    locClipPlane;
} gles3_program_t;

static gles3_program_t gles3_programs[ GLES3_MAX_PROGRAMS ];
static int             gles3_programs_count;

static int gles3_progIndex(int units, int texMode, int atest, int fog, int clip)
{
	return (((((units - 1) * 3 + texMode) * 4) + atest) * 2 + fog) * 2 + clip;
}

static void gles3_appendDefines(char *dst, size_t size, int units, int texMode, int atest, int fog, int clip)
{
	dst[0] = '\0';

	if (units >= 2)
	{
		Q_strcat(dst, size, "#define USE_TEX1\n#define USE_ST1\n");
	}

	if (texMode == GLES3_TEXENV_ADD && units >= 2)
	{
		Q_strcat(dst, size, "#define USE_TEXMODE_ADD\n");
	}
	else if (texMode == GLES3_TEXENV_REPLACE)
	{
		Q_strcat(dst, size, "#define USE_TEXMODE_REPLACE\n");
	}

	switch (atest)
	{
	case 1: // GLS_ATEST_GT_0
		Q_strcat(dst, size, "#define USE_ATEST_GT0\n");
		break;
	case 2: // GLS_ATEST_LT_80
		Q_strcat(dst, size, "#define USE_ATEST_LT80\n");
		break;
	case 3: // GLS_ATEST_GE_80
		Q_strcat(dst, size, "#define USE_ATEST_GE80\n");
		break;
	default:
		break;
	}

	if (fog)
	{
		Q_strcat(dst, size, "#define USE_FOG\n");
	}

	if (clip)
	{
		Q_strcat(dst, size, "#define USE_CLIP\n");
	}
}

static GLuint gles3_compileStage(GLenum type, const char *defines, const char *src, char *logBuf, size_t logSize)
{
	GLuint shader;
	GLint  compiled;
	char   *srcBuf;
	const char *body;
	size_t len;

	// #version must be the very first line of an ESSL program, so the
	// defines are inserted right after it
	body = strchr(src, '\n');
	if (!body)
	{
		body = src;
	}
	else
	{
		body++;
	}

	len    = strlen(defines) + strlen(body) + 16;
	srcBuf = (char *) ri.Z_Malloc((int) len);
	Com_sprintf(srcBuf, len, "#version 300 es\n%s%s", defines, body);

	shader = glCreateShader(type);
	glShaderSource(shader, 1, (const GLchar **) &srcBuf, NULL);
	glCompileShader(shader);
	glGetShaderiv(shader, GL_COMPILE_STATUS, &compiled);

	if (!compiled)
	{
		GLsizei outLen = 0;
		glGetShaderInfoLog(shader, logSize, &outLen, logBuf);
		Ren_Fatal("gles3: shader compile failed:\n%s\n--- source ---\n%s\n", logBuf, srcBuf);
	}

	ri.Free(srcBuf);
	return shader;
}

/**
 * @brief Fetch (compiling on demand) the program for the given combine mode.
 */
GLuint gles3_GetProgram(int units, int texMode, int atest, int fog, int clip)
{
	gles3_program_t *p;
	char            defines[256];
	char            logBuf[4096];
	GLint           linked;

	if (units < 1)
	{
		units = 1;
	}
	if (units > 2)
	{
		units = 2;
	}

	if (texMode == GLES3_TEXENV_ADD && units < 2)
	{
		texMode = GLES3_TEXENV_MODULATE;
	}

	// GLS_ATEST_* are bit flags; normalize to a dense 0..3 cache index
	switch (atest)
	{
	case GLS_ATEST_GT_0:
		atest = 1;
		break;
	case GLS_ATEST_LT_80:
		atest = 2;
		break;
	case GLS_ATEST_GE_80:
		atest = 3;
		break;
	default:
		atest = 0;
		break;
	}

	p = &gles3_programs[ gles3_progIndex(units, texMode, atest, fog, clip) ];

	if (p->inUse)
	{
		return p->prog;
	}

	gles3_appendDefines(defines, sizeof(defines), units, texMode, atest, fog, clip);

	p->prog     = glCreateProgram();
	p->units    = units;
	p->texMode  = texMode;
	p->atest    = atest;
	p->fog      = fog;
	p->clip     = clip;
	p->inUse    = qtrue;

	// attribute locations must be bound before linking and are shared by
	// every variant so a single VAO layout works for all programs
	glBindAttribLocation(p->prog, 0, "in_pos");
	glBindAttribLocation(p->prog, 1, "in_color");
	glBindAttribLocation(p->prog, 2, "in_st0");
	glBindAttribLocation(p->prog, 3, "in_st1");

	{
		GLuint vs = gles3_compileStage(GL_VERTEX_SHADER, defines, gles3_gen_vp, logBuf, sizeof(logBuf));
		GLuint fs = gles3_compileStage(GL_FRAGMENT_SHADER, defines, gles3_gen_fp, logBuf, sizeof(logBuf));

		glAttachShader(p->prog, vs);
		glAttachShader(p->prog, fs);
		glLinkProgram(p->prog);
		glDeleteShader(vs);
		glDeleteShader(fs);
	}

	glGetProgramiv(p->prog, GL_LINK_STATUS, &linked);
	if (!linked)
	{
		GLsizei outLen = 0;
		glGetProgramInfoLog(p->prog, sizeof(logBuf), &outLen, logBuf);
		Ren_Fatal("gles3: program link failed (units=%d texMode=%d atest=%d fog=%d clip=%d):\n%s\n", units, texMode, atest, fog, clip, logBuf);
	}

	p->locMVP       = glGetUniformLocation(p->prog, "u_MVP");
	p->locMV        = glGetUniformLocation(p->prog, "u_MV");
	p->locFogColor  = glGetUniformLocation(p->prog, "u_FogColor");
	p->locFogParams = glGetUniformLocation(p->prog, "u_FogParams");
	p->locClipPlane = glGetUniformLocation(p->prog, "u_ClipPlane");

	// sampler uniforms default to 0, so an unset u_tex1 would sample unit 0
	// (diffuse instead of the lightmap); pin each sampler to its own unit
	// once at link time, the locations never change afterwards
	{
		GLint locTex0 = glGetUniformLocation(p->prog, "u_tex0");
		GLint locTex1 = glGetUniformLocation(p->prog, "u_tex1");
		GLint valTex0 = -1;
		GLint valTex1 = -1;

		glUseProgram(p->prog);

		if (locTex0 >= 0)
		{
			glUniform1i(locTex0, 0);
			glGetUniformiv(p->prog, locTex0, &valTex0);
		}
		if (locTex1 >= 0)
		{
			glUniform1i(locTex1, 1);
			glGetUniformiv(p->prog, locTex1, &valTex1);
		}

		Ren_Print("gles3: prog %u: u_tex0=%d u_tex1=%d\n", p->prog, valTex0, valTex1);
	}

	gles3_programs_count++;

	Ren_Print("gles3: program units=%d texMode=%d atest=%d fog=%d clip=%d linked\n", units, texMode, atest, fog, clip);

	return p->prog;
}

/**
 * @brief Uniform locations for a program returned by gles3_GetProgram.
 */
const int *gles3_ProgramLocs(GLuint prog)
{
	int i;

	for (i = 0; i < GLES3_MAX_PROGRAMS; i++)
	{
		if (gles3_programs[i].inUse && gles3_programs[i].prog == prog)
		{
			return &gles3_programs[i].locMVP; // locMVP..locClipPlane are contiguous
		}
	}

	return NULL;
}

/**
 * @brief Number of programs created so far (for stats).
 */
int gles3_ProgramCount(void)
{
	return gles3_programs_count;
}

void gles3_ShaderCacheShutdown(void)
{
	int i;

	for (i = 0; i < GLES3_MAX_PROGRAMS; i++)
	{
		if (gles3_programs[i].inUse)
		{
			glDeleteProgram(gles3_programs[i].prog);
			gles3_programs[i].inUse = qfalse;
		}
	}
	gles3_programs_count = 0;
}
