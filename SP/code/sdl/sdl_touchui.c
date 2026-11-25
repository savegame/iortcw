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

// Aurora touch-UI - gameplay virtual gamepad (port stage "Тач-UI
// (виртуальный геймпад)", gameport/docs/touch_ui.md; research in
// research/touch_ui_research.md). C port of jedi's shared/sdl/sdl_touchui.cpp
// with the rtcw action set. Layout/hit-test/action-dispatch only - drawing
// is the renderer's job (renderergles3/gles3_touchui*.c), reached once a
// frame via refexport_t::Aurora_SetTouchOverlay (tr_public.h).
//
// Design points (gameport/docs/touch_ui.md):
//   - floating stick (left half): centre lands where the finger touched,
//     normalized vector with a dead zone;
//   - camera pad (right half): emulates the mouse, through the SAME rotation
//     transform real mouse motion goes through (stage 4, sdl_input.c);
//   - action buttons call the engine's real +action/-action commands via
//     Cbuf_ExecuteText (never key emulation);
//   - multitouch: stick, pad and every button own an SDL_FingerID;
//   - millimetre sizing from physical DPI;
//   - gameplay-only visibility, physical-input override, edge margins.

#include <SDL.h>
#include <math.h>

#include "../qcommon/q_shared.h"
#include "../qcommon/qcommon.h"
#include "../client/client.h"
#include "sdl_touchui.h"

// window-pixel accessor from sdl_input.c (same executable)
extern void IN_GetActualWindowSize( int *width, int *height );
#include "sdl_stickmath.h"

#ifdef AURORA

extern refexport_t re;

// ---------------------------------------------------------------------------
// cvars
// ---------------------------------------------------------------------------

static cvar_t *cl_touchUI;				// 0 off, 1 auto (touch seen, no physical input), 2 always on
static cvar_t *cl_touchUIAlpha;			// 0.1..1.0 overlay opacity
static cvar_t *cl_touchUIButtonSize;		// mm, action button diameter
static cvar_t *cl_touchUIEdgeMargin;		// mm, kept clear of Aurora's edge gestures
static cvar_t *cl_touchUIStickRadius;		// mm, stick travel to reach full deflection
static cvar_t *cl_touchUIStickDeadZone;	// mm
static cvar_t *cl_touchUIStickCurve;		// 0 linear, 1 quadratic response, stick move magnitude only
static cvar_t *cl_touchUILookSpeed;		// mouse units per mm the camera-pad finger travels
static cvar_t *cl_touchUIDebug;			// CVAR_TEMP: log button press/release and stick moves

// ---------------------------------------------------------------------------
// action buttons
// ---------------------------------------------------------------------------

typedef enum {
	TB_MENU,
	TB_FIRE,
	TB_AIM,
	TB_JUMP,
	TB_CROUCH,
	TB_USE,
	TB_RELOAD,
	TB_SPRINT,
	TB_LEANL,
	TB_LEANR,
	TB_WEAP_PREV,
	TB_WEAP_NEXT,
	TB_KICK,
	TB_GREN,
	TB_NOTE,
	TB_SAVE,
	TB_LOAD,
	TB_COUNT
} touchButtonIndex_t;

typedef struct {
	const char			*downCmd;	// "+attack\n" etc - NULL for the menu button (sends K_ESCAPE instead)
	const char			*upCmd;		// "-attack\n" - NULL for the menu button and for oneShot buttons
	auroraTouchIcon_t	icon;		// used only by a circle without a label (radius > 0, label == NULL)
	const char			*label;		// NULL: circle with `icon`. Non-NULL + radius > 0: circle with this
									// static text centred. Non-NULL + radius == 0: capsule with this text
	int					oneShot;	// 1: a tap fires downCmd once, nothing on release (stateless commands)
	int					toggle;		// 1: a tap latches the action on, the next tap lets it go (aim/crouch/sprint/lean)

	// runtime state
	int			held;
	SDL_FingerID	finger;
	int			down;		// action held by the finger (non-oneShot, non-toggle buttons)
	int			latched;	// toggle: the action is fixed on until the next tap or a forced release

	// A finger holding an action button keeps driving the camera with its
	// own delta (jedi's user-report fix). Not used by the menu button or by
	// oneShot buttons.
	float		lookLastX, lookLastY;	// WINDOW px, last processed point for this finger
	float		lookRemX, lookRemY;		// sub-pixel carry

	// layout, VISUAL mm (see Aurora_TouchUI_Layout) - centre, plus either a
	// circle radius (every round button; also carries the text when
	// label != NULL) or a capsule's half-extents (label != NULL, radius == 0)
	float		cx, cy, radiusMm;
	float		capHalfWMm, capHalfHMm;
} touchButton_t;

static touchButton_t touchButtons[TB_COUNT] = {
	{ NULL,             NULL,              AURORA_TOUCH_ICON_MENU,      NULL,   0, 0 },
	{ "+attack\n",      "-attack\n",       AURORA_TOUCH_ICON_FIRE,      NULL,   0, 0 },
	{ "+zoom\n",        "-zoom\n",         AURORA_TOUCH_ICON_ALTFIRE,   NULL,   0, 1 },  // ADS, toggle
	{ "+moveup\n",      "-moveup\n",       AURORA_TOUCH_ICON_JUMP,      NULL,   0, 0 },
	{ "+movedown\n",    "-movedown\n",     AURORA_TOUCH_ICON_CROUCH,    NULL,   0, 1 },  // toggle
	{ "+activate\n",    "-activate\n",     AURORA_TOUCH_ICON_USE,       NULL,   0, 0 },
	{ "+reload\n",      "-reload\n",       AURORA_TOUCH_ICON_ROLL,      NULL,   0, 0 },  // arc = "cycle"
	{ "+sprint\n",      "-sprint\n",       AURORA_TOUCH_ICON_FORCE,     NULL,   0, 1 },  // rays = "burst", toggle
	{ "+leanleft\n",    "-leanleft\n",     AURORA_TOUCH_ICON_FORCE_PREV, NULL,  0, 1 },  // chevron left, toggle
	{ "+leanright\n",   "-leanright\n",    AURORA_TOUCH_ICON_FORCE_NEXT, NULL,  0, 1 },  // chevron right, toggle
	{ "weapprev\n",     NULL,              AURORA_TOUCH_ICON_WEAP_PREV, NULL,   1, 0 },
	{ "weapnext\n",     NULL,              AURORA_TOUCH_ICON_WEAP_NEXT, NULL,   1, 0 },
	{ "+kick\n",        "-kick\n",         AURORA_TOUCH_ICON_MENU,      "K",    0, 0 },
	{ "+quickgren\n",   "-quickgren\n",    AURORA_TOUCH_ICON_MENU,      "G",    0, 0 },
	{ "notebook\n",     NULL,              AURORA_TOUCH_ICON_MENU,      "NOTE", 1, 0 },  // notebook toggles itself
	{ "savegame quicksave\n", NULL,        AURORA_TOUCH_ICON_MENU,      "SAVE", 1, 0 },
	{ "loadgame quicksave\n", NULL,        AURORA_TOUCH_ICON_MENU,      "LOAD", 1, 0 },
};

// A latched lean is fine-aim: past this movement-stick magnitude (the same
// 0..1 magnitude the stick reports, curved or not) a full-tilt run drops it,
// and it refuses to latch in the first place.
#define AURORA_TOUCHUI_LEAN_RUN_MAG 0.6f

// ---------------------------------------------------------------------------
// stick (left half) and camera pad (right half)
// ---------------------------------------------------------------------------

static struct {
	int				held;
	SDL_FingerID	finger;
	float			baseX, baseY;	// VISUAL mm, where the finger landed
	float			curX, curY;		// VISUAL mm, current finger position

	// Analog move - dead-zone-rescaled and curve-shaped by the shared
	// Aurora_Stick_Radial (sdl_stickmath.h). Read once per usercmd by
	// Aurora_TouchUI_GetMove(), not applied here.
	float			side, forward;	// -1..1, movement axes
	float			magnitude;		// 0..1
	qboolean		active;			// past the dead zone
} touchStick;

static struct {
	int				held;
	SDL_FingerID	finger;
	float			lastX, lastY;	// WINDOW px (native, matches SDL_MOUSEMOTION's own space)
	float			remX, remY;		// mouse units, sub-pixel carry
} touchPad;

// ---------------------------------------------------------------------------
// cinematic skip - top-left, the same corner the menu button occupies during
// normal gameplay. A separate control, not an entry in touchButtons[].
// ---------------------------------------------------------------------------

static struct {
	int				held;
	SDL_FingerID	finger;
	float			cx, cy;				// VISUAL mm, capsule centre
	float			capHalfWMm, capHalfHMm;	// VISUAL mm, capsule half-extents
} touchSkip;

// ---------------------------------------------------------------------------
// in-game menu BACK button - a capsule (SAVE/LOAD's shape) centred exactly
// on the TB_MENU gameplay button's spot (top-left), shown while the esc-menu
// is open so a touchscreen can close it. A separate control, not an entry in
// touchButtons[]: the menu/console branch of sdl_input.c asks for it BEFORE
// its touchMouse trackpad. Main menu (CA_DISCONNECTED) and the console
// deliberately get no BACK.
// ---------------------------------------------------------------------------

static struct {
	int				held;
	SDL_FingerID	finger;
	float			capHalfWMm, capHalfHMm;	// VISUAL mm, capsule half-extents
} touchMenuBack;

// ---------------------------------------------------------------------------
// visibility state
// ---------------------------------------------------------------------------

static int touchScreenSeen = 0;			// a real SDL_FINGERDOWN has happened at least once
static int touchPhysicalOverride = 0;	// a real mouse/key/gamepad event since the last touch
static int touchJoystickConnected = 0;

static int touchLayoutWindowW = 0;
static int touchLayoutWindowH = 0;
static float touchPixelsPerMm = 96.0f / 25.4f;

/*
=================
Aurora_TouchUI_PixelsPerMm

Diagonal DPI first, then vertical, then a sane 96dpi default.
=================
*/
static float Aurora_TouchUI_PixelsPerMm( void )
{
	SDL_Window *window = Aurora_TouchUI_GetWindow();
	float ddpi = 0.0f, hdpi = 0.0f, vdpi = 0.0f, dpi = 0.0f;
	int display = window ? SDL_GetWindowDisplayIndex( window ) : -1;

	if ( SDL_GetDisplayDPI( display >= 0 ? display : 0, &ddpi, &hdpi, &vdpi ) == 0 )
	{
		dpi = ( ddpi > 1.0f ) ? ddpi : vdpi;
	}
	if ( dpi <= 1.0f )
	{
		dpi = 96.0f;
	}

	dpi = dpi / 25.4f;
	if ( dpi < 2.0f ) dpi = 2.0f;
	if ( dpi > 40.0f ) dpi = 40.0f;
	return dpi;
}

/*
=================
Aurora_TouchUI_WindowToVisual / VisualToWindow

The window is a fixed physical rectangle that never resizes on a pure
rotation; the "visual" space this module lays the gamepad out in is always
the LANDSCAPE orientation the player currently sees. visualW/visualH are the
window's two dimensions relabelled landscape (max/min).

The rotation table inverts/matches r_fboRotate (rtcw's FBO quad rotation -
no hidden flip, unlike quake3e's offset case). Absolute points additionally
centre/re-offset around each rectangle's own centre; a vector (delta) needs
no such translation.
=================
*/
static void Aurora_TouchUI_VisualSize( int windowW, int windowH, int *visualW, int *visualH )
{
	if ( windowW >= windowH )
	{
		*visualW = windowW;
		*visualH = windowH;
	}
	else
	{
		*visualW = windowH;
		*visualH = windowW;
	}
}

static void Aurora_TouchUI_WindowToVisual( float wx, float wy, int windowW, int windowH, float *vx, float *vy )
{
	const int t = Aurora_TouchUI_GetTransform();
	int visualW, visualH;
	float wx2, wy2, cx2, cy2;

	Aurora_TouchUI_VisualSize( windowW, windowH, &visualW, &visualH );

	wx2 = wx - (float)windowW * 0.5f;
	wy2 = wy - (float)windowH * 0.5f;

	switch ( t )
	{
		default:
		case 0: cx2 =  wx2; cy2 =  wy2; break;	// WL_OUTPUT_TRANSFORM_NORMAL
		case 1: cx2 = -wy2; cy2 =  wx2; break;	// 90
		case 2: cx2 = -wx2; cy2 = -wy2; break;	// 180
		case 3: cx2 =  wy2; cy2 = -wx2; break;	// 270
	}

	*vx = cx2 + (float)visualW * 0.5f;
	*vy = cy2 + (float)visualH * 0.5f;
}

static void Aurora_TouchUI_VisualToWindow( float vx, float vy, int windowW, int windowH, float *wx, float *wy )
{
	const int t = Aurora_TouchUI_GetTransform();
	int visualW, visualH;
	float vx2, vy2, wx2, wy2;

	Aurora_TouchUI_VisualSize( windowW, windowH, &visualW, &visualH );

	vx2 = vx - (float)visualW * 0.5f;
	vy2 = vy - (float)visualH * 0.5f;

	// inverse of the table above
	switch ( t )
	{
		default:
		case 0: wx2 =  vx2; wy2 =  vy2; break;
		case 1: wx2 =  vy2; wy2 = -vx2; break;
		case 2: wx2 = -vx2; wy2 = -vy2; break;
		case 3: wx2 = -vy2; wy2 =  vx2; break;
	}

	*wx = wx2 + (float)windowW * 0.5f;
	*wy = wy2 + (float)windowH * 0.5f;
}

// A word in capitals is guessed at half its em height wide per letter, an
// 'I' a quarter - erring wide on purpose (the renderer's real font metrics
// live across the dlopen boundary and can't be asked).
#define AURORA_TOUCH_FONT_HEIGHT_FRACTION	0.5f	// of the capsule's height
#define AURORA_TOUCH_TEXT_PADDING_FRACTION	0.45f	// per side, of the capsule's height

static float Aurora_TouchUI_TextWidthMm( const char *text, float fontHeightMm )
{
	float width = 0.0f;

	for ( ; *text; text++ )
	{
		width += ( *text == 'I' ) ? 0.25f * fontHeightMm : 0.5f * fontHeightMm;
	}
	return width;
}

static float Aurora_TouchUI_CapsuleWidthMm( const char *text, float heightMm )
{
	return Aurora_TouchUI_TextWidthMm( text, AURORA_TOUCH_FONT_HEIGHT_FRACTION * heightMm ) + 2.0f * AURORA_TOUCH_TEXT_PADDING_FRACTION * heightMm;
}

/*
=================
Aurora_TouchUI_Layout

Positions every button and the stick/pad zones in VISUAL millimetres,
landscape, regardless of the physical orientation. Re-run whenever the
window size or the relevant cvars change.
=================
*/
static void Aurora_TouchUI_Layout( void )
{
	SDL_Window *window = Aurora_TouchUI_GetWindow();
	int windowW = 0, windowH = 0;
	int visualW, visualH;
	float margin, sizeMm, smallMm, bigMm, gapMm;
	float visualWmm, visualHmm, right, bottom;
	static float lastButtonSize = -1.0f, lastEdgeMargin = -1.0f;

	if ( window )
	{
		IN_GetActualWindowSize( &windowW, &windowH );	// drawable size, not glConfig
	}
	if ( windowW <= 0 ) windowW = 1;
	if ( windowH <= 0 ) windowH = 1;

	if ( windowW == touchLayoutWindowW && windowH == touchLayoutWindowH &&
		cl_touchUIButtonSize->value == lastButtonSize &&
		cl_touchUIEdgeMargin->value == lastEdgeMargin )
	{
		return;
	}

	touchLayoutWindowW = windowW;
	touchLayoutWindowH = windowH;
	lastButtonSize = cl_touchUIButtonSize->value;
	lastEdgeMargin = cl_touchUIEdgeMargin->value;
	touchPixelsPerMm = Aurora_TouchUI_PixelsPerMm();

	Aurora_TouchUI_VisualSize( windowW, windowH, &visualW, &visualH );
	visualWmm = (float)visualW / touchPixelsPerMm;
	visualHmm = (float)visualH / touchPixelsPerMm;

	margin  = cl_touchUIEdgeMargin->value;
	sizeMm  = cl_touchUIButtonSize->value;
	smallMm = sizeMm * 0.85f;
	bigMm   = sizeMm * 1.35f;
	gapMm   = sizeMm * 0.35f;

	right  = visualWmm - margin;
	bottom = visualHmm - margin;

	// Top-left corner: the menu button with the notebook capsule beside it;
	// SKIP takes the menu button's corner while a cinematic plays.
	touchButtons[TB_MENU].radiusMm = smallMm * 0.46f;
	touchButtons[TB_MENU].cx = margin + smallMm * 0.5f;
	touchButtons[TB_MENU].cy = margin + smallMm * 0.5f;

	// NOTE/SAVE/LOAD capsules (and SKIP's and BACK's widths), one shared
	// height, laid out left to right after the menu button: NOTE keeps its
	// menu-side slot, SAVE and LOAD continue the row to its right, the same
	// gapMm between capsules.
	{
		const float capHmm = smallMm * 0.7f;
		float backWmm, skipWmm, saveWmm, loadWmm, noteWmm;

		skipWmm = Aurora_TouchUI_CapsuleWidthMm( "SKIP", capHmm );
		touchSkip.capHalfWMm = skipWmm * 0.5f;
		touchSkip.capHalfHMm = capHmm * 0.5f;
		touchSkip.cx = margin + skipWmm * 0.5f;
		touchSkip.cy = margin + capHmm * 0.5f;

		// the in-game menu's BACK capsule: SAVE/LOAD's height and width
		// formula, centred exactly on the menu button (TB_MENU above) - its
		// centre, not its circle, is what BACK shares
		backWmm = Aurora_TouchUI_CapsuleWidthMm( "BACK", capHmm );
		touchMenuBack.capHalfWMm = backWmm * 0.5f;
		touchMenuBack.capHalfHMm = capHmm * 0.5f;

		saveWmm = Aurora_TouchUI_CapsuleWidthMm( "SAVE", capHmm );
		loadWmm = Aurora_TouchUI_CapsuleWidthMm( "LOAD", capHmm );
		noteWmm = Aurora_TouchUI_CapsuleWidthMm( "NOTE", capHmm );

		touchButtons[TB_NOTE].capHalfWMm = noteWmm * 0.5f;
		touchButtons[TB_NOTE].capHalfHMm = capHmm * 0.5f;
		touchButtons[TB_NOTE].cx = margin + smallMm + gapMm + noteWmm * 0.5f;
		touchButtons[TB_NOTE].cy = margin + capHmm * 0.5f;

		touchButtons[TB_SAVE].capHalfWMm = saveWmm * 0.5f;
		touchButtons[TB_SAVE].capHalfHMm = capHmm * 0.5f;
		touchButtons[TB_SAVE].cx = touchButtons[TB_NOTE].cx + noteWmm * 0.5f + gapMm + saveWmm * 0.5f;
		touchButtons[TB_SAVE].cy = touchButtons[TB_NOTE].cy;

		touchButtons[TB_LOAD].capHalfWMm = loadWmm * 0.5f;
		touchButtons[TB_LOAD].capHalfHMm = capHmm * 0.5f;
		touchButtons[TB_LOAD].cx = touchButtons[TB_SAVE].cx + saveWmm * 0.5f + gapMm + loadWmm * 0.5f;
		touchButtons[TB_LOAD].cy = touchButtons[TB_NOTE].cy;
	}

	// Right-hand side: use owns the top-right corner; sprint (the rays
	// button) sits one small-button step to its left; the lean pair is
	// centred on the top edge; jump/aim/crouch hold the right-edge column;
	// fire is the big button inward of the bottom-right corner and keeps
	// its original up-left shift - 23% of the visual screen's width and
	// height, bottom-right corner stays clear for the thumb and the look
	// pad - followed by a new shift right by 1.2 of fire's diameter (d =
	// bigMm) and up by 0.2 of it, then back left by 0.2 and down by 0.2 (net
	// +1.0d right); grenade/reload/kick ring fire's FINAL
	// centre on ONE orbit - radius bigMm*0.5 + gapMm + smallMm*0.5 - at
	// 10/50/90 degrees in screen coordinates (y down): G right of fire a
	// touch up, K up-right, reload directly above; G and K are round letter
	// buttons, every
	// small round button is drawn at smallMm * 0.46f radius, fire keeps its
	// big radius, note/save/load keep their capsule half-extents; the
	// weapon-step pair is centred on the bottom edge - the left half stays
	// clear for the floating stick.
	touchButtons[TB_USE].radiusMm = smallMm * 0.46f;
	touchButtons[TB_USE].cx = right - smallMm * 0.5f;
	touchButtons[TB_USE].cy = margin + smallMm * 0.5f;

	// sprint (the rays icon) takes the slot one small button left of use
	touchButtons[TB_SPRINT].radiusMm = smallMm * 0.46f;
	touchButtons[TB_SPRINT].cx = touchButtons[TB_USE].cx - smallMm - gapMm;
	touchButtons[TB_SPRINT].cy = touchButtons[TB_USE].cy;

	// the lean toggles as a pair centred on the top edge: lean left, lean right
	touchButtons[TB_LEANL].radiusMm = smallMm * 0.46f;
	touchButtons[TB_LEANL].cx = visualWmm * 0.5f - ( smallMm + gapMm ) * 0.5f;
	touchButtons[TB_LEANL].cy = margin + smallMm * 0.5f;

	touchButtons[TB_LEANR].radiusMm = smallMm * 0.46f;
	touchButtons[TB_LEANR].cx = visualWmm * 0.5f + ( smallMm + gapMm ) * 0.5f;
	touchButtons[TB_LEANR].cy = margin + smallMm * 0.5f;

	touchButtons[TB_FIRE].radiusMm = bigMm * 0.5f;
	touchButtons[TB_FIRE].cx = right - bigMm * 1.25f;
	touchButtons[TB_FIRE].cy = bottom - bigMm * 1.25f;

	// the original shift: up-left by 23% of the visual screen's width and
	// height, so the bottom-right corner stays clear for the thumb
	touchButtons[TB_FIRE].cx -= visualWmm * 0.23f;
	touchButtons[TB_FIRE].cy -= visualHmm * 0.23f;

	// the new shift on top of that: right by 1.2 of fire's diameter and up
	// by 0.2 of it, then back left by 0.2 and down by 0.2 (d = bigMm; net
	// +1.0d right, the two 0.2d vertical steps cancel)
	touchButtons[TB_FIRE].cx += bigMm * 1.2f;
	touchButtons[TB_FIRE].cy -= bigMm * 0.2f;
	touchButtons[TB_FIRE].cx -= bigMm * 0.2f;
	touchButtons[TB_FIRE].cy += bigMm * 0.2f;

	// right-edge column: crouch in the corner, jump on top
	touchButtons[TB_AIM].radiusMm = smallMm * 0.46f;
	touchButtons[TB_AIM].cx = right - smallMm * 0.5f;
	touchButtons[TB_AIM].cy = bottom - smallMm * 1.5f - gapMm;

	touchButtons[TB_CROUCH].radiusMm = smallMm * 0.46f;
	touchButtons[TB_CROUCH].cx = right - smallMm * 0.5f;
	touchButtons[TB_CROUCH].cy = bottom - smallMm * 0.5f;

	touchButtons[TB_JUMP].radiusMm = smallMm * 0.46f;
	touchButtons[TB_JUMP].cx = right - smallMm * 0.5f;
	touchButtons[TB_JUMP].cy = bottom - smallMm * 2.5f - gapMm * 2.0f;

	// grenade/reload/kick on one orbit around fire's FINAL centre - screen
	// coordinates, y down: G at 10 deg (right of fire, a touch up), K at
	// 50 deg (up-right), reload at 90 deg (directly above); all three round
	// at smallMm * 0.46f radius, the G/K letters centred in their circles
	{
		const float orbit = bigMm * 0.5f + gapMm + smallMm * 0.5f;

		touchButtons[TB_GREN].radiusMm = smallMm * 0.46f;
		touchButtons[TB_GREN].capHalfWMm = 0.0f;
		touchButtons[TB_GREN].capHalfHMm = 0.0f;
		touchButtons[TB_GREN].cx = touchButtons[TB_FIRE].cx + orbit * 0.984807753f;
		touchButtons[TB_GREN].cy = touchButtons[TB_FIRE].cy - orbit * 0.173648178f;

		touchButtons[TB_RELOAD].radiusMm = smallMm * 0.46f;
		touchButtons[TB_RELOAD].capHalfWMm = 0.0f;
		touchButtons[TB_RELOAD].capHalfHMm = 0.0f;
		touchButtons[TB_RELOAD].cx = touchButtons[TB_FIRE].cx;
		touchButtons[TB_RELOAD].cy = touchButtons[TB_FIRE].cy - orbit;

		touchButtons[TB_KICK].radiusMm = smallMm * 0.46f;
		touchButtons[TB_KICK].capHalfWMm = 0.0f;
		touchButtons[TB_KICK].capHalfHMm = 0.0f;
		touchButtons[TB_KICK].cx = touchButtons[TB_FIRE].cx + orbit * 0.642787610f;
		touchButtons[TB_KICK].cy = touchButtons[TB_FIRE].cy - orbit * 0.766044443f;
	}

	// the weapon-step pair centred on the bottom edge: prev left, next right
	touchButtons[TB_WEAP_PREV].radiusMm = smallMm * 0.46f;
	touchButtons[TB_WEAP_PREV].cx = visualWmm * 0.5f - ( smallMm + gapMm ) * 0.5f;
	touchButtons[TB_WEAP_PREV].cy = bottom - smallMm * 0.5f;

	touchButtons[TB_WEAP_NEXT].radiusMm = smallMm * 0.46f;
	touchButtons[TB_WEAP_NEXT].cx = visualWmm * 0.5f + ( smallMm + gapMm ) * 0.5f;
	touchButtons[TB_WEAP_NEXT].cy = bottom - smallMm * 0.5f;
}

/*
=================
Aurora_TouchUI_Enabled

Off (0): never. Always (2): always - mainly for testing on a host with no
touchscreen. Auto (1, default): whenever the touchscreen is the thing being
used - hidden the moment physical input shows up, back on the next touch.
=================
*/
static int Aurora_TouchUI_Enabled( void )
{
	switch ( cl_touchUI->integer )
	{
		case 0: return 0;
		case 2: return 1;
	}
	return touchScreenSeen && !touchPhysicalOverride && !touchJoystickConnected;
}

static int Aurora_TouchUI_InGameplay( void )
{
	return clc.state == CA_ACTIVE && !( Key_GetCatcher() & ( KEYCATCH_UI | KEYCATCH_CONSOLE ) );
}

/*
=================
Aurora_TouchUI_InMenuBack

The in-game menu only: CA_ACTIVE with the UI keycatcher (the esc-menu and
its children - notebook, save/load ...). The console is deliberately left
out (its text input wants the trackpad) and CA_DISCONNECTED (the main
menu) gets no BACK button at all - the trackpad owns both.
=================
*/
static int Aurora_TouchUI_InMenuBack( void )
{
	return clc.state == CA_ACTIVE && ( Key_GetCatcher() & KEYCATCH_UI );
}

/*
=================
Aurora_TouchUI_CinematicSkippable / SkipCinematic

rtcw has two cutscene mechanisms visible here:
- full-screen video, clc.state == CA_CINEMATIC (RoQ via cl_cin.c);
- in-engine scripted camera (ai script "startcam", e.g. the escape1 intro):
  clc.state stays CA_ACTIVE, cl.cameraMode is set by the cgame.
Both are skipped by a K_ESCAPE key event - exactly the path a hardware
Escape takes (video: any key stops it; camera: CL_KeyEvent sends
"cameraInterrupt"). Skippable additionally requires !Key_GetCatcher() (a
menu/console would eat the key). While a cutscene runs only the SKIP
button is shown, in the menu button's corner.
=================
*/
static int Aurora_TouchUI_InCutscene( void )
{
	return clc.state == CA_CINEMATIC || ( clc.state == CA_ACTIVE && cl.cameraMode );
}

static int Aurora_TouchUI_CinematicSkippable( void )
{
	return Aurora_TouchUI_InCutscene() && !Key_GetCatcher();
}

static void Aurora_TouchUI_SkipCinematic( void )
{
	Com_QueueEvent( Sys_Milliseconds(), SE_KEY, K_ESCAPE, qtrue, 0, NULL );
	Com_QueueEvent( Sys_Milliseconds(), SE_KEY, K_ESCAPE, qfalse, 0, NULL );
}

/*
=================
Aurora_TouchUI_UnlatchButton

Drop a toggle's fixed-on state, sending its -command. Used by the next
tap, by mutual exclusion (lean left/right, jump vs crouch), by the
full-tilt-run lean drop and by every forced release.
=================
*/
static void Aurora_TouchUI_UnlatchButton( touchButton_t *b )
{
	if ( !b->latched )
	{
		return;
	}

	b->latched = 0;
	Cbuf_ExecuteText( EXEC_APPEND, b->upCmd );
	if ( cl_touchUIDebug && cl_touchUIDebug->integer )
		Com_Printf( "touchui: button %d unlatch '%s'\n", (int)( b - touchButtons ), b->upCmd );
}

/*
=================
Aurora_TouchUI_LetGoButton

The finger lifted: the part of the action held by the finger ends here. A
latched (toggled-on) action survives - only the next tap or a forced
release lets it go.
=================
*/
static void Aurora_TouchUI_LetGoButton( touchButton_t *b )
{
	if ( !b->held )
	{
		return;
	}

	b->held = 0;

	if ( !b->downCmd )
	{
		return;	// the menu button - the press already queued both key events
	}

	if ( !b->oneShot && b->down )
	{
		Cbuf_ExecuteText( EXEC_APPEND, b->upCmd );
		b->down = 0;
		if ( cl_touchUIDebug && cl_touchUIDebug->integer )
			Com_Printf( "touchui: button %d up '%s'\n", (int)( b - touchButtons ), b->upCmd );
	}
}

/*
=================
Aurora_TouchUI_ReleaseButton

Forced full release - overlay hidden, menu/console, cinematic, shutdown:
the finger is gone for good, so a latched toggle goes down too and sends
its -command; nothing may stick when the overlay disappears mid-action.
=================
*/
static void Aurora_TouchUI_ReleaseButton( touchButton_t *b )
{
	if ( !b->held && !b->down && !b->latched )
	{
		return;
	}

	Aurora_TouchUI_LetGoButton( b );
	Aurora_TouchUI_UnlatchButton( b );
}

/*
=================
Aurora_TouchUI_PressButton
=================
*/
static void Aurora_TouchUI_PressButton( touchButton_t *b, SDL_FingerID finger )
{
	b->held = 1;
	b->finger = finger;

	if ( !b->downCmd )
	{
		Com_QueueEvent( Sys_Milliseconds(), SE_KEY, K_ESCAPE, qtrue, 0, NULL );
		Com_QueueEvent( Sys_Milliseconds(), SE_KEY, K_ESCAPE, qfalse, 0, NULL );
		return;
	}

	if ( b->oneShot )
	{
		// fire once on the tap; b->down stays 0 so a later LetGo/Release has
		// nothing to undo
		Cbuf_ExecuteText( EXEC_APPEND, b->downCmd );
		if ( cl_touchUIDebug && cl_touchUIDebug->integer )
			Com_Printf( "touchui: button %d one-shot '%s'\n", (int)( b - touchButtons ), b->downCmd );
		return;
	}

	// toggle buttons (aim/crouch/sprint/lean): a tap fixes the action on,
	// the next tap lets it go; while the finger merely holds the button it
	// only turns the camera (b->down stays 0 - the latch holds the action)
	if ( b->toggle )
	{
		if ( b->latched )
		{
			Aurora_TouchUI_UnlatchButton( b );
		}
		else if ( ( b == &touchButtons[TB_LEANL] || b == &touchButtons[TB_LEANR] ) &&
				touchStick.held && touchStick.magnitude > AURORA_TOUCHUI_LEAN_RUN_MAG )
		{
			// already at a full-tilt run - a fixed lean would drop the
			// instant it was set, so don't set it at all
		}
		else
		{
			b->latched = 1;
			Cbuf_ExecuteText( EXEC_APPEND, b->downCmd );
			if ( cl_touchUIDebug && cl_touchUIDebug->integer )
				Com_Printf( "touchui: button %d latch '%s'\n", (int)( b - touchButtons ), b->downCmd );

			// the two leans exclude each other
			if ( b == &touchButtons[TB_LEANL] )
			{
				Aurora_TouchUI_UnlatchButton( &touchButtons[TB_LEANR] );
			}
			else if ( b == &touchButtons[TB_LEANR] )
			{
				Aurora_TouchUI_UnlatchButton( &touchButtons[TB_LEANL] );
			}
		}
		return;
	}

	// jumping gets up from a toggled crouch
	if ( b == &touchButtons[TB_JUMP] )
	{
		Aurora_TouchUI_UnlatchButton( &touchButtons[TB_CROUCH] );
	}

	if ( !b->down )
	{
		Cbuf_ExecuteText( EXEC_APPEND, b->downCmd );
		b->down = 1;
		if ( cl_touchUIDebug && cl_touchUIDebug->integer )
			Com_Printf( "touchui: button %d down '%s'\n", (int)( b - touchButtons ), b->downCmd );
	}
}

static void Aurora_TouchUI_StickStop( void )
{
	touchStick.held = 0;
	touchStick.side = touchStick.forward = touchStick.magnitude = 0.0f;
	touchStick.active = qfalse;
}

static void Aurora_TouchUI_StickMove( float vx, float vy )
{
	const float radiusMm = cl_touchUIStickRadius->value;
	const float deadMm = ( cl_touchUIStickDeadZone->value < radiusMm * 0.5f ) ? cl_touchUIStickDeadZone->value : radiusMm * 0.5f;
	float dx = vx - touchStick.baseX;
	float dy = vy - touchStick.baseY;
	float len = sqrtf( dx * dx + dy * dy );

	if ( len > radiusMm )
	{
		dx *= radiusMm / len;
		dy *= radiusMm / len;
	}
	touchStick.curX = touchStick.baseX + dx;
	touchStick.curY = touchStick.baseY + dy;

	// screen-down is negative forward
	touchStick.active = Aurora_Stick_Radial( dx / radiusMm, -dy / radiusMm, deadMm / radiusMm,
		(qboolean)cl_touchUIStickCurve->integer,
		&touchStick.side, &touchStick.forward, &touchStick.magnitude );

	if ( cl_touchUIDebug && cl_touchUIDebug->integer )
		Com_Printf( "touchui: stick fwd=%.2f side=%.2f mag=%.2f active=%d\n",
			touchStick.forward, touchStick.side, touchStick.magnitude, touchStick.active );

	// a fixed lean is fine-aim: a full-tilt run drops it once - Unlatch is a
	// no-op once the latch is gone, so a held-fast stick can't spam -commands
	if ( touchStick.magnitude > AURORA_TOUCHUI_LEAN_RUN_MAG )
	{
		Aurora_TouchUI_UnlatchButton( &touchButtons[TB_LEANL] );
		Aurora_TouchUI_UnlatchButton( &touchButtons[TB_LEANR] );
	}
}

/*
=================
Aurora_TouchUI_PadMove

Camera pad: synthesizes the exact same SE_MOUSE deltas a real SDL_MOUSEMOTION
would produce, through the identical rotation table the stage-4 transform
uses (Aurora_TouchUI_GetTransform == r_fboRotate). LookMove first converts
the finger's window-px travel to mouse units via the physical DPI
(touchPixelsPerMm) and cl_touchUILookSpeed (mouse units per mm, default 25.6,
the only sensitivity knob), so the same physical finger displacement gives
the same camera turn at any r_fboScale or resolution; RotateDelta below only
rotates those ready mouse-unit deltas, it never rescales them.
=================
*/
static void Aurora_TouchUI_RotateDelta( float dx, float dy, float *outx, float *outy )
{
	const int t = Aurora_TouchUI_GetTransform();
	float fx = dx, fy = dy;

	switch ( t )
	{
		default:
		case 0: *outx =  fx; *outy =  fy; break;
		case 1: *outx = -fy; *outy =  fx; break;
		case 2: *outx = -fx; *outy = -fy; break;
		case 3: *outx =  fy; *outy = -fx; break;
	}
}

// Shared by the camera pad and by any action button held while dragging.
static void Aurora_TouchUI_LookMove( float windowX, float windowY, float *lastX, float *lastY, float *remX, float *remY )
{
	const float mmPerPx = 1.0f / touchPixelsPerMm;
	const float unitsPerMm = cl_touchUILookSpeed->value;
	float dxWin = windowX - *lastX;
	float dyWin = windowY - *lastY;
	float dxUnits, dyUnits, tdx, tdy;
	int idx, idy;

	*lastX = windowX;
	*lastY = windowY;

	dxUnits = dxWin * mmPerPx * unitsPerMm;
	dyUnits = dyWin * mmPerPx * unitsPerMm;

	Aurora_TouchUI_RotateDelta( dxUnits, dyUnits, &tdx, &tdy );

	*remX += tdx;
	*remY += tdy;
	idx = (int)*remX;
	idy = (int)*remY;
	*remX -= (float)idx;
	*remY -= (float)idy;

	if ( cl_touchUIDebug && cl_touchUIDebug->integer )
		Com_Printf( "touchui: look dx=%.1f dy=%.1f -> queued (%d,%d)\n", dxUnits, dyUnits, idx, idy );

	if ( idx || idy )
	{
		Com_QueueEvent( Sys_Milliseconds(), SE_MOUSE, idx, idy, 0, NULL );
	}
}

static void Aurora_TouchUI_PadMove( float windowX, float windowY )
{
	Aurora_TouchUI_LookMove( windowX, windowY, &touchPad.lastX, &touchPad.lastY, &touchPad.remX, &touchPad.remY );
}

/*
=================
Aurora_TouchUI_ButtonHit

A capsule (label != NULL, radius == 0) hit-tests as its rectangle; a circle
- with or without a label - as its circle (label != NULL, radius > 0 is a
round letter button). dx/dy are the touch point relative to the button's
centre, VISUAL mm.
=================
*/
static int Aurora_TouchUI_ButtonHit( const touchButton_t *b, float dx, float dy )
{
	if ( b->label && b->radiusMm <= 0.0f )
	{
		return fabsf( dx ) <= b->capHalfWMm && fabsf( dy ) <= b->capHalfHMm;
	}
	return dx * dx + dy * dy <= b->radiusMm * b->radiusMm;
}

/*
=================
Aurora_TouchUI_FingerEvent
=================
*/
void Aurora_TouchUI_FingerEvent( const SDL_Event *ev )
{
	const SDL_TouchFingerEvent *finger = &ev->tfinger;
	int windowW = touchLayoutWindowW, windowH = touchLayoutWindowH;
	float vx, vy;
	int i;

	Aurora_TouchUI_Layout();
	windowW = touchLayoutWindowW;
	windowH = touchLayoutWindowH;
	if ( windowW <= 0 || windowH <= 0 )
	{
		return;
	}

	if ( ev->type == SDL_FINGERDOWN )
	{
		touchScreenSeen = 1;
		touchPhysicalOverride = 0;
	}

	// SDL_TouchFingerEvent's x/y are normalized [0,1] over the WINDOW
	// (native axes) - convert to window px, then to visual (landscape,
	// rotation-corrected) mm for layout/hit-test.
	{
		float px = finger->x * (float)windowW;
		float py = finger->y * (float)windowH;
		float visX, visY;

		Aurora_TouchUI_WindowToVisual( px, py, windowW, windowH, &visX, &visY );
		vx = visX / touchPixelsPerMm;
		vy = visY / touchPixelsPerMm;
	}

	if ( Aurora_TouchUI_CinematicSkippable() )
	{
		// Skip-only mode: the rest of the overlay is not drawn, so it must
		// not react to touches either - only the skip control is live.
		if ( ev->type == SDL_FINGERDOWN && !touchSkip.held && Aurora_TouchUI_Enabled() )
		{
			float dx = vx - touchSkip.cx, dy = vy - touchSkip.cy;

			if ( fabsf( dx ) <= touchSkip.capHalfWMm && fabsf( dy ) <= touchSkip.capHalfHMm )
			{
				touchSkip.held = 1;
				touchSkip.finger = finger->fingerId;
				Aurora_TouchUI_SkipCinematic();
			}
		}
		else if ( ev->type == SDL_FINGERUP )
		{
			// Let go of anything this finger held right as the cinematic
			// started - a cinematic starting mid-gesture must not leave a
			// gameplay button/stick/pad stuck.
			for ( i = 0; i < TB_COUNT; i++ )
			{
				if ( touchButtons[i].held && touchButtons[i].finger == finger->fingerId )
				{
					Aurora_TouchUI_ReleaseButton( &touchButtons[i] );
				}
			}
			if ( touchStick.held && touchStick.finger == finger->fingerId ) Aurora_TouchUI_StickStop();
			if ( touchPad.held && touchPad.finger == finger->fingerId ) touchPad.held = 0;
			if ( touchSkip.held && touchSkip.finger == finger->fingerId ) touchSkip.held = 0;
		}
		return;
	}

	if ( !Aurora_TouchUI_Enabled() || !Aurora_TouchUI_InGameplay() )
	{
		// The overlay is not shown - still let go of anything this finger
		// held, so hiding mid-gesture cannot leave a button stuck down.
		if ( ev->type == SDL_FINGERUP )
		{
			for ( i = 0; i < TB_COUNT; i++ )
			{
				if ( touchButtons[i].held && touchButtons[i].finger == finger->fingerId )
				{
					Aurora_TouchUI_ReleaseButton( &touchButtons[i] );
				}
			}
			if ( touchStick.held && touchStick.finger == finger->fingerId ) Aurora_TouchUI_StickStop();
			if ( touchPad.held && touchPad.finger == finger->fingerId ) touchPad.held = 0;
			if ( touchSkip.held && touchSkip.finger == finger->fingerId ) touchSkip.held = 0;
		}
		return;
	}

	if ( ev->type == SDL_FINGERDOWN )
	{
		// buttons take priority over the stick/pad zones
		for ( i = 0; i < TB_COUNT; i++ )
		{
			touchButton_t *b = &touchButtons[i];
			float dx = vx - b->cx, dy = vy - b->cy;

			if ( b->held ) continue;
			if ( !Aurora_TouchUI_ButtonHit( b, dx, dy ) ) continue;

			Aurora_TouchUI_PressButton( b, finger->fingerId );

			// the same finger also drives the camera while it holds an
			// action button - never for the menu button or oneShots
			if ( b->downCmd && !b->oneShot )
			{
				b->lookLastX = finger->x * (float)windowW;
				b->lookLastY = finger->y * (float)windowH;
				b->lookRemX = b->lookRemY = 0.0f;
			}
			return;
		}

		{
			const float margin = cl_touchUIEdgeMargin->value;
			int visualW, visualH;
			float visualWmm, visualHmm;

			Aurora_TouchUI_VisualSize( windowW, windowH, &visualW, &visualH );
			visualWmm = (float)visualW / touchPixelsPerMm;
			visualHmm = (float)visualH / touchPixelsPerMm;

			if ( vx < margin || vx > visualWmm - margin || vy < margin || vy > visualHmm - margin )
			{
				return;
			}

			if ( vx < visualWmm * 0.5f )
			{
				if ( !touchStick.held )
				{
					touchStick.held = 1;
					touchStick.finger = finger->fingerId;
					touchStick.baseX = touchStick.curX = vx;
					touchStick.baseY = touchStick.curY = vy;
					touchStick.side = touchStick.forward = touchStick.magnitude = 0.0f;
					touchStick.active = qfalse;
				}
			}
			else
			{
				if ( !touchPad.held )
				{
					touchPad.held = 1;
					touchPad.finger = finger->fingerId;
					touchPad.lastX = finger->x * (float)windowW;
					touchPad.lastY = finger->y * (float)windowH;
					touchPad.remX = touchPad.remY = 0.0f;
				}
			}
		}
		return;
	}

	if ( ev->type == SDL_FINGERMOTION )
	{
		if ( touchStick.held && touchStick.finger == finger->fingerId )
		{
			Aurora_TouchUI_StickMove( vx, vy );
			return;
		}
		if ( touchPad.held && touchPad.finger == finger->fingerId )
		{
			Aurora_TouchUI_PadMove( finger->x * (float)windowW, finger->y * (float)windowH );
			return;
		}

		// A finger holding an action button keeps turning the camera as it
		// slides - the button stays held. Not for oneShot buttons.
		for ( i = 0; i < TB_COUNT; i++ )
		{
			touchButton_t *b = &touchButtons[i];

			if ( b->held && b->finger == finger->fingerId && b->downCmd && !b->oneShot )
			{
				Aurora_TouchUI_LookMove( finger->x * (float)windowW, finger->y * (float)windowH,
					&b->lookLastX, &b->lookLastY, &b->lookRemX, &b->lookRemY );
				return;
			}
		}
		return;
	}

	// SDL_FINGERUP - LetGo, not Release: the held part of the action ends
	// with the finger, a latched toggle stays on until its next tap
	for ( i = 0; i < TB_COUNT; i++ )
	{
		if ( touchButtons[i].held && touchButtons[i].finger == finger->fingerId )
		{
			Aurora_TouchUI_LetGoButton( &touchButtons[i] );
		}
	}
	if ( touchStick.held && touchStick.finger == finger->fingerId )
	{
		Aurora_TouchUI_StickStop();
	}
	if ( touchPad.held && touchPad.finger == finger->fingerId )
	{
		touchPad.held = 0;
	}
	if ( touchSkip.held && touchSkip.finger == finger->fingerId )
	{
		touchSkip.held = 0;
	}
}

/*
=================
Aurora_TouchUI_MenuFingerEvent

Menu/console entry (sdl_input.c calls this BEFORE the touchMouse
trackpad). Active only in the in-game menu (CA_ACTIVE + KEYCATCH_UI) and
only while the touch UI is enabled. A FINGERDOWN inside the BACK capsule
- a SAVE/LOAD-shaped rectangle centred on TB_MENU's spot, in visual mm
through the same WindowToVisual conversion the gameplay hit-test uses -
owns the finger and queues K_ESCAPE down/up, exactly what the gameplay
menu button's press does; the owning finger's FINGERUP is consumed as
well, so the released tap cannot also become a trackpad K_MOUSE1 click.
Every other event (missed taps, other fingers, motion, console, main
menu) returns qfalse and reaches the trackpad untouched.
=================
*/
qboolean Aurora_TouchUI_MenuFingerEvent( const SDL_Event *ev )
{
	const SDL_TouchFingerEvent *finger = &ev->tfinger;
	int windowW, windowH;

	if ( ev->type != SDL_FINGERDOWN && ev->type != SDL_FINGERUP )
	{
		return qfalse;
	}

	if ( !Aurora_TouchUI_InMenuBack() || !Aurora_TouchUI_Enabled() )
	{
		return qfalse;
	}

	Aurora_TouchUI_Layout();
	windowW = touchLayoutWindowW;
	windowH = touchLayoutWindowH;
	if ( windowW <= 0 || windowH <= 0 )
	{
		return qfalse;
	}

	if ( ev->type == SDL_FINGERDOWN )
	{
		const touchButton_t *menu = &touchButtons[TB_MENU];
		float px = finger->x * (float)windowW;
		float py = finger->y * (float)windowH;
		float visX, visY, dx, dy;

		if ( touchMenuBack.held )
		{
			return qfalse;	// already own a finger - the trackpad may have this one
		}

		// SDL_TouchFingerEvent's x/y are normalized [0,1] over the WINDOW
		// (native axes) - the same conversion Aurora_TouchUI_FingerEvent does
		Aurora_TouchUI_WindowToVisual( px, py, windowW, windowH, &visX, &visY );
		dx = visX / touchPixelsPerMm - menu->cx;
		dy = visY / touchPixelsPerMm - menu->cy;

		// capsule hit-test, centred on TB_MENU exactly like the overlay
		if ( fabsf( dx ) > touchMenuBack.capHalfWMm || fabsf( dy ) > touchMenuBack.capHalfHMm )
		{
			return qfalse;
		}

		touchMenuBack.held = 1;
		touchMenuBack.finger = finger->fingerId;

		Com_QueueEvent( Sys_Milliseconds(), SE_KEY, K_ESCAPE, qtrue, 0, NULL );
		Com_QueueEvent( Sys_Milliseconds(), SE_KEY, K_ESCAPE, qfalse, 0, NULL );
		if ( cl_touchUIDebug && cl_touchUIDebug->integer )
		{
			Com_Printf( "touchui: menu BACK -> escape\n" );
		}
		return qtrue;
	}

	// SDL_FINGERUP of the finger that pressed BACK - swallow it, the tap
	// was already a key press and must not click whatever is under it now
	if ( touchMenuBack.held && touchMenuBack.finger == finger->fingerId )
	{
		touchMenuBack.held = 0;
		return qtrue;
	}

	return qfalse;
}

void Aurora_TouchUI_NotePhysicalInput( void )
{
	touchPhysicalOverride = 1;
}

/*
=================
Aurora_TouchUI_RealJoystickConnected

Only USB/Bluetooth joysticks count as a physical gamepad: the on-board key
pads and stray evdev nodes show up over the internal bus (jedi's mtk-kpd
lesson - the SDL joystick GUID's first two LE bytes are the evdev bus type).
=================
*/
static int Aurora_TouchUI_RealJoystickConnected( void )
{
	int i;

	for ( i = 0; i < SDL_NumJoysticks(); i++ )
	{
		const SDL_JoystickGUID guid = SDL_JoystickGetDeviceGUID( i );
		const unsigned int bus = guid.data[0] | ( (unsigned int)guid.data[1] << 8 );

		if ( bus == 0x03 /* BUS_USB */ || bus == 0x05 /* BUS_BLUETOOTH */ )
		{
			return qtrue;
		}
	}
	return qfalse;
}

void Aurora_TouchUI_NoteJoystickChange( void )
{
	touchJoystickConnected = Aurora_TouchUI_RealJoystickConnected();
	if ( touchJoystickConnected )
	{
		touchPhysicalOverride = 1;
	}
}

/*
=================
Aurora_TouchUI_GetMove

touchStick.side/forward/magnitude are already dead-zone-rescaled and
curve-shaped as of the last SDL_FINGERMOTION; a finger held still keeps
reporting the same value, exactly like a physical stick held in place.
=================
*/
qboolean Aurora_TouchUI_GetMove( int *forwardmove, int *rightmove, qboolean *walking )
{
	if ( !touchStick.held || !touchStick.active )
	{
		return qfalse;
	}

	*forwardmove = (int)( touchStick.forward * 127.0f );
	*rightmove = (int)( touchStick.side * 127.0f );
	*walking = (qboolean)( touchStick.magnitude < AURORA_STICK_RUN_FRACTION );
	return qtrue;
}

/*
=================
Aurora_TouchUI_Frame
=================
*/
void Aurora_TouchUI_Frame( void )
{
	int enabled, gameplay, i;
	auroraTouchOverlay_t overlay;
	int windowW, windowH;

	Aurora_TouchUI_Layout();
	windowW = touchLayoutWindowW;
	windowH = touchLayoutWindowH;

	// force-clear the skip control the moment no cinematic is active,
	// independent of whether its finger's FINGERUP was ever seen
	if ( touchSkip.held && !Aurora_TouchUI_InCutscene() )
	{
		touchSkip.held = 0;
	}

	// same for the menu BACK button: its escape tap closes the menu at
	// once, so the finger's FINGERUP can land outside this mode entirely
	if ( touchMenuBack.held && !Aurora_TouchUI_InMenuBack() )
	{
		touchMenuBack.held = 0;
	}

	if ( Aurora_TouchUI_CinematicSkippable() && Aurora_TouchUI_Enabled() )
	{
		// Skip-only overlay: every other control is released and NOT sent
		// to the renderer - only the skip button, top-left.
		for ( i = 0; i < TB_COUNT; i++ )
		{
			Aurora_TouchUI_ReleaseButton( &touchButtons[i] );
		}
		Aurora_TouchUI_StickStop();
		touchPad.held = 0;

		Com_Memset( &overlay, 0, sizeof( overlay ) );
		overlay.windowWidth = windowW;
		overlay.windowHeight = windowH;
		overlay.pixelsPerMm = touchPixelsPerMm;
		overlay.alpha = cl_touchUIAlpha->value;
		overlay.transform = Aurora_TouchUI_GetTransform();

		overlay.numButtons = 1;
		{
			float wx, wy;

			Aurora_TouchUI_VisualToWindow( touchSkip.cx * touchPixelsPerMm, touchSkip.cy * touchPixelsPerMm, windowW, windowH, &wx, &wy );

			overlay.buttons[0].x = wx;
			overlay.buttons[0].y = wy;
			overlay.buttons[0].halfWidth = touchSkip.capHalfWMm * touchPixelsPerMm;
			overlay.buttons[0].halfHeight = touchSkip.capHalfHMm * touchPixelsPerMm;
			overlay.buttons[0].label = "SKIP";
			overlay.buttons[0].pressed = touchSkip.held;
		}

		if ( re.Aurora_SetTouchOverlay )
		{
			re.Aurora_SetTouchOverlay( &overlay );
		}
		return;
	}

	if ( Aurora_TouchUI_InMenuBack() && Aurora_TouchUI_Enabled() )
	{
		// Menu-back overlay: the gameplay gamepad is released and NOT sent
		// to the renderer - only the BACK capsule, centred on TB_MENU's
		// exact spot (the menu/console branch of sdl_input.c hit-tests the
		// same capsule through Aurora_TouchUI_MenuFingerEvent).
		for ( i = 0; i < TB_COUNT; i++ )
		{
			Aurora_TouchUI_ReleaseButton( &touchButtons[i] );
		}
		Aurora_TouchUI_StickStop();
		touchPad.held = 0;

		Com_Memset( &overlay, 0, sizeof( overlay ) );
		overlay.windowWidth = windowW;
		overlay.windowHeight = windowH;
		overlay.pixelsPerMm = touchPixelsPerMm;
		overlay.alpha = cl_touchUIAlpha->value;
		overlay.transform = Aurora_TouchUI_GetTransform();

		overlay.numButtons = 1;
		{
			const touchButton_t *menu = &touchButtons[TB_MENU];
			float wx, wy;

			Aurora_TouchUI_VisualToWindow( menu->cx * touchPixelsPerMm, menu->cy * touchPixelsPerMm, windowW, windowH, &wx, &wy );

			overlay.buttons[0].x = wx;
			overlay.buttons[0].y = wy;
			overlay.buttons[0].radius = 0.0f;	// capsule: half-extents, not a circle
			overlay.buttons[0].halfWidth = touchMenuBack.capHalfWMm * touchPixelsPerMm;
			overlay.buttons[0].halfHeight = touchMenuBack.capHalfHMm * touchPixelsPerMm;
			overlay.buttons[0].label = "BACK";
			overlay.buttons[0].pressed = touchMenuBack.held;
		}

		if ( re.Aurora_SetTouchOverlay )
		{
			re.Aurora_SetTouchOverlay( &overlay );
		}
		return;
	}

	enabled = Aurora_TouchUI_Enabled();
	gameplay = Aurora_TouchUI_InGameplay();

	if ( !enabled || !gameplay )
	{
		// Whatever is no longer on screen is released for good, held AND
		// latched alike - a menu opening mid-drag must not leave a button
		// or a latched toggle stuck down.
		for ( i = 0; i < TB_COUNT; i++ )
		{
			Aurora_TouchUI_ReleaseButton( &touchButtons[i] );
		}
		Aurora_TouchUI_StickStop();
		touchPad.held = 0;
		touchSkip.held = 0;

		if ( re.Aurora_SetTouchOverlay )
		{
			re.Aurora_SetTouchOverlay( NULL );
		}
		return;
	}

	Com_Memset( &overlay, 0, sizeof( overlay ) );
	overlay.windowWidth = windowW;
	overlay.windowHeight = windowH;
	overlay.pixelsPerMm = touchPixelsPerMm;
	overlay.alpha = cl_touchUIAlpha->value;
	overlay.transform = Aurora_TouchUI_GetTransform();

	overlay.numButtons = TB_COUNT;
	if ( overlay.numButtons > AURORA_TOUCH_MAX_BUTTONS )
	{
		overlay.numButtons = AURORA_TOUCH_MAX_BUTTONS;
	}
	for ( i = 0; i < overlay.numButtons; i++ )
	{
		const touchButton_t *b = &touchButtons[i];
		float wx, wy;

		Aurora_TouchUI_VisualToWindow( b->cx * touchPixelsPerMm, b->cy * touchPixelsPerMm, windowW, windowH, &wx, &wy );

		overlay.buttons[i].x = wx;
		overlay.buttons[i].y = wy;
		overlay.buttons[i].radius = b->radiusMm * touchPixelsPerMm;
		overlay.buttons[i].halfWidth = b->capHalfWMm * touchPixelsPerMm;
		overlay.buttons[i].halfHeight = b->capHalfHMm * touchPixelsPerMm;
		overlay.buttons[i].icon = b->icon;
		overlay.buttons[i].label = b->label;
		overlay.buttons[i].pressed = b->held || b->latched;
		overlay.buttons[i].disabled = 0;	// rtcw SP saves anywhere; no save-gating bridge
	}

	if ( touchStick.held )
	{
		float wx, wy, kx, ky;

		Aurora_TouchUI_VisualToWindow( touchStick.baseX * touchPixelsPerMm, touchStick.baseY * touchPixelsPerMm, windowW, windowH, &wx, &wy );
		Aurora_TouchUI_VisualToWindow( touchStick.curX * touchPixelsPerMm, touchStick.curY * touchPixelsPerMm, windowW, windowH, &kx, &ky );

		overlay.stick = 1;
		overlay.stickBaseX = wx;
		overlay.stickBaseY = wy;
		overlay.stickKnobX = kx;
		overlay.stickKnobY = ky;
		overlay.stickRadius = cl_touchUIStickRadius->value * touchPixelsPerMm;
	}

	if ( re.Aurora_SetTouchOverlay )
	{
		re.Aurora_SetTouchOverlay( &overlay );
	}
}

// ---------------------------------------------------------------------------
// host-side self-test (AURORA builds): inject a synthetic finger event from
// the console (touchui_down/motion/up <x> <y>, normalized 0..1 window coords)
// ---------------------------------------------------------------------------

void Aurora_TouchUI_TestFinger( int type, float fx, float fy )
{
	SDL_Event ev;

	Com_Memset( &ev, 0, sizeof( ev ) );
	ev.type = type;
	ev.tfinger.fingerId = 1;
	ev.tfinger.x = fx;
	ev.tfinger.y = fy;
	ev.tfinger.dx = 0.0f;
	ev.tfinger.dy = 0.0f;

	Aurora_TouchUI_FingerEvent( &ev );
}

void Aurora_TouchUI_Init( void )
{
	cl_touchUI = Cvar_Get( "cl_touchUI", "1", CVAR_ARCHIVE );
	Cvar_CheckRange( cl_touchUI, 0.0f, 2.0f, qtrue );
	cl_touchUIAlpha = Cvar_Get( "cl_touchUIAlpha", "0.3", CVAR_ARCHIVE );
	Cvar_CheckRange( cl_touchUIAlpha, 0.1f, 1.0f, qfalse );
	cl_touchUIButtonSize = Cvar_Get( "cl_touchUIButtonSize", "11", CVAR_ARCHIVE );
	Cvar_CheckRange( cl_touchUIButtonSize, 6.0f, 25.0f, qfalse );
	cl_touchUIEdgeMargin = Cvar_Get( "cl_touchUIEdgeMargin", "3", CVAR_ARCHIVE );
	Cvar_CheckRange( cl_touchUIEdgeMargin, 0.0f, 20.0f, qfalse );
	cl_touchUIStickRadius = Cvar_Get( "cl_touchUIStickRadius", "12", CVAR_ARCHIVE );
	Cvar_CheckRange( cl_touchUIStickRadius, 4.0f, 40.0f, qfalse );
	cl_touchUIStickDeadZone = Cvar_Get( "cl_touchUIStickDeadZone", "1.5", CVAR_ARCHIVE );
	Cvar_CheckRange( cl_touchUIStickDeadZone, 0.0f, 10.0f, qfalse );
	cl_touchUIStickCurve = Cvar_Get( "cl_touchUIStickCurve", "1", CVAR_ARCHIVE );
	Cvar_CheckRange( cl_touchUIStickCurve, 0.0f, 1.0f, qtrue );
	cl_touchUILookSpeed = Cvar_Get( "cl_touchUILookSpeed", "25.6", CVAR_ARCHIVE );
	Cvar_CheckRange( cl_touchUILookSpeed, 1.0f, 200.0f, qfalse );
	cl_touchUIDebug = Cvar_Get( "cl_touchUIDebug", "0", CVAR_TEMP );

	Com_Memset( &touchStick, 0, sizeof( touchStick ) );
	Com_Memset( &touchPad, 0, sizeof( touchPad ) );
	Com_Memset( &touchSkip, 0, sizeof( touchSkip ) );
	Com_Memset( &touchMenuBack, 0, sizeof( touchMenuBack ) );
	touchLayoutWindowW = touchLayoutWindowH = 0;

	// a gamepad may already be connected at launch - IN_Init calls this
	// after making sure SDL_INIT_JOYSTICK is up
	touchJoystickConnected = Aurora_TouchUI_RealJoystickConnected();
}

void Aurora_TouchUI_Shutdown( void )
{
	int i;

	for ( i = 0; i < TB_COUNT; i++ )
	{
		Aurora_TouchUI_ReleaseButton( &touchButtons[i] );
	}
	Aurora_TouchUI_StickStop();
	touchPad.held = 0;
	touchSkip.held = 0;
	touchMenuBack.held = 0;

	if ( re.Aurora_SetTouchOverlay )
	{
		re.Aurora_SetTouchOverlay( NULL );
	}
}

#else // !AURORA

void Aurora_TouchUI_Init( void ) {}
void Aurora_TouchUI_Shutdown( void ) {}
void Aurora_TouchUI_Frame( void ) {}
void Aurora_TouchUI_FingerEvent( const SDL_Event *ev ) {}
qboolean Aurora_TouchUI_MenuFingerEvent( const SDL_Event *ev ) { return qfalse; }
void Aurora_TouchUI_NotePhysicalInput( void ) {}
void Aurora_TouchUI_NoteJoystickChange( void ) {}
void Aurora_TouchUI_TestFinger( int type, float fx, float fy ) {}
qboolean Aurora_TouchUI_GetMove( int *forwardmove, int *rightmove, qboolean *walking ) { return qfalse; }

#endif // AURORA
