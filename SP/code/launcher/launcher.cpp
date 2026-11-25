/*
launcher.cpp - AuroraOS in-process ImGui launcher
Copyright (C) 2026

This program is free software: you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation, either version 3 of the License, or
(at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.
*/

/*
Scope:
  * Create an SDL window + GLES3 context with the same attributes the
    engine will later expect.
  * Initialise ImGui (SDL2 platform + OpenGL3 renderer, ES3 mode), apply
    the port's theme (theme.cpp, palette from docs/imgui-theme-spec.md).
  * Tabs: Game (resource picker + start buttons, one per mod/DLC),
    Settings (FBO scale), About (disclaimer + links).
  * Touch: SDL on AuroraOS sends finger events (tfinger, normalised 0..1),
    not mouse events (mouse-from-touch synthesis is disabled by a hint in
    Launcher_Run). A tap (<16 px of travel) becomes a mouse down+up pair;
    a drag becomes MouseWheel pulses so ImGui lists scroll 1:1 under the
    finger.
  * On Start: shut down ImGui (releases its own VAO/VBO/program/font
    texture) but leave the SDL window and GL context alive. The engine's
    window-creation code must see Launcher_GetWindow/GLContext non-NULL
    and skip its own creation calls — critical on AuroraOS where the
    compositor terminates apps whose window disappears even briefly.
*/

#include "launcher.h"
#include "theme.h"

#include <SDL.h>
#include <SDL_video.h>
#include <SDL_misc.h> /* SDL_OpenURL */

#include <GLES3/gl3.h>

#include "imgui.h"
#include "backends/imgui_impl_sdl2.h"
#include "backends/imgui_impl_opengl3.h"

/* Font embedded into the package: Noto Sans Bold (Cyrillic), stb-compressed
   array. Regenerate with binary_to_compressed_c from the TTF if needed. */
#include "fonts/NotoSansBold.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <dirent.h>
#include <unistd.h>
#include <pwd.h>

#include <string>
#include <vector>
#include <algorithm>

/* Sandbox identifiers (the build system passes them as string defines; they
   must match the organisation/application identifiers in port_config.json
   and the RPM spec — see AGENTS.MD). */
#ifndef AURORA_ORG
#define AURORA_ORG "org.example"
#endif
#ifndef AURORA_APP
#define AURORA_APP "mygame"
#endif

namespace {

SDL_Window    *g_window  = nullptr;
SDL_GLContext  g_context = nullptr;
bool           g_owned   = false; // true while launcher still owns the window/context

/* Launcher widgets are 20% more compact than the font scale: at a
   comfortable font size the default widget metrics looked oversized. All
   explicit widget sizes are derived from ES() instead of
   ImGui::GetFontSize() (the font itself is not scaled), and the theme
   metrics are additionally multiplied by kElemScale after ApplyTheme
   (see Launcher_Run). */
static const float kElemScale = 0.8f;
static inline float ES() { return ImGui::GetFontSize() * kElemScale; }

/* Extra vertical compression (font untouched): buttons 20% lower,
   tabs 30% lower. */
static const float kBtnScale = 0.8f;
static const float kTabScale = 0.7f;

/* Height of the switches and the sliders of the settings: one value, so
   that a switch and a slider in the same tab are the same height. */
static inline float ControlHeight() { return ES() * 1.6f; }

// ----------------------------------------------------------------------
// Resource picker state and launcher result
// ----------------------------------------------------------------------
struct PickerState
{
	std::string current_dir; // directory currently shown in the browser
	std::string selected;    // last confirmed pick (the resource root)
	bool        browser_open = false;
	bool        valid_pick   = false; // selected points at a valid resource root
	/* Presence of mods/DLC (see kMods). Scanned ONCE when `selected`
	   changes — probing the filesystem every frame would spam the log and
	   stall the UI. */
	std::vector<bool> mod_present;
};

PickerState g_picker;

/* Deferred directory-browser open: the "Browse..." button fires on the
   tap release, and the browser window is drawn later in the same frame —
   without the deferral the same release would "fall through" into the
   just-opened window and click whatever sits under the finger. The flag is
   set on click, the open happens at the start of the next frame
   (DrawLauncherUI). */
bool g_browser_open_pending = false;

/* Result: which game variant to start ("" = base game, otherwise the mod
   id from kMods). */
bool        g_launch = false;
std::string g_launch_mod;

/* Touch: tap vs drag. Finger motion is NOT translated into mouse motion
   (buttons would drag-select): a drag becomes MouseWheel pulses to the
   hovered ImGui window, a tap is a single down+up at the touch point. */
struct TouchState
{
	bool  active     = false;
	float start_x    = 0.f, start_y = 0.f;
	float last_x     = 0.f, last_y  = 0.f;
	float total_dist = 0.f;
	bool  drag       = false; // started on a slider: drives the mouse instead of scrolling
};
TouchState g_touch;

/* Screen rectangles (x0, y0, x1, y1) of the sliders drawn in the last frame.
   A finger that lands on one drags it, everywhere else a drag scrolls. The
   list is rebuilt while the UI is drawn; the events are handled before
   that, so they are tested against the previous frame, which is where the
   sliders still are. */
std::vector<ImVec4> g_drag_rects;

void RegisterDragRect( const float r[4] )
{
	g_drag_rects.push_back( ImVec4( r[0], r[1], r[2], r[3] ));
}

bool InDragRect( float x, float y )
{
	for( const ImVec4 &r : g_drag_rects )
		if( x >= r.x && x <= r.z && y >= r.y && y <= r.w )
			return true;
	return false;
}

void PushMouseButton( Uint32 timestamp, Uint32 type, float x, float y )
{
	SDL_Event e = {};
	e.type = type;
	e.button.timestamp = timestamp;
	e.button.windowID  = SDL_GetWindowID( g_window );
	e.button.which     = SDL_TOUCH_MOUSEID;
	e.button.button    = SDL_BUTTON_LEFT;
	e.button.state     = type == SDL_MOUSEBUTTONDOWN ? SDL_PRESSED : SDL_RELEASED;
	e.button.clicks    = 1;
	e.button.x         = (int)x;
	e.button.y         = (int)y;
	SDL_PushEvent( &e );
}
float      g_scroll_pending_px = 0.f;

// ----------------------------------------------------------------------
// Filesystem helpers and resource-root validation
// ----------------------------------------------------------------------
bool PathExists( const std::string &p )
{
	struct stat st;
	return stat( p.c_str(), &st ) == 0;
}

bool IsDir( const std::string &p )
{
	struct stat st;
	return stat( p.c_str(), &st ) == 0 && S_ISDIR( st.st_mode );
}

/* RTCW resource root: a directory containing main/pak0.pk3
   (the SP base pak). Steam installations name the directory "Main"
   (capital M) -- accept both; the engine resolves the casing itself
   (FS_AddGameDirectory's case-tolerant lookup, qcommon/files.c). */
bool ValidateResourceDir( const std::string &dir )
{
	if( !IsDir( dir )) return false;
	return PathExists( dir + "/main/pak0.pk3" ) || PathExists( dir + "/Main/pak0.pk3" );
}

/* RTCW SP: no mods/DLC to launch separately. */
struct ModDef { const char *label; const char *id; };
static const std::vector<ModDef> kMods = {
};

/* A mod is present if <dir>/<mod>/ contains at least one regular file.
   Adapt the filter to the engine (e.g. require a specific extension). */
bool HasMod( const std::string &dir, const char *mod )
{
	std::string sub = dir + "/" + mod;
	DIR *d = opendir( sub.c_str());
	if( !d ) return false;
	bool found = false;
	dirent *ent;
	while(( ent = readdir( d )))
	{
		const char *n = ent->d_name;
		if( n[0] == '.' ) continue;
		std::string full = sub + "/" + n;
		struct stat st;
		if( stat( full.c_str(), &st ) == 0 && S_ISREG( st.st_mode ))
		{
			found = true;
			break;
		}
	}
	closedir( d );
	printf( "Launcher: mod '%s' in '%s': %s\n", mod, sub.c_str(), found ? "found" : "not found" );
	return found;
}

/* Rescan mods once per picked directory. */
void RescanMods()
{
	g_picker.mod_present.assign( kMods.size(), false );
	if( g_picker.selected.empty())
		return;
	for( size_t i = 0; i < kMods.size(); ++i )
		g_picker.mod_present[i] = HasMod( g_picker.selected, kMods[i].id );
}

// ----------------------------------------------------------------------
// Persistent config: ~/.config/<org>/<app>/launcher.conf, key=value.
//   path         — last picked resource root
//   r_3d_scale   — offscreen render scale factor (FBO)
//   param.<name> — an engine parameter, see kGameSettings
// ----------------------------------------------------------------------
std::string HomeDir()
{
	const char *home = getenv( "HOME" );
	if( !home || !*home )
	{
		passwd *pw = getpwuid( getuid());
		home = pw ? pw->pw_dir : "/tmp";
	}
	return std::string( home );
}

std::string ConfigDir()
{
	/* The AuroraOS sandbox only allows writes under ~/.config/<org>/<app>
	   (and ~/.local/share, ~/.cache) — elsewhere the write is silently
	   swallowed and the config is lost on the next launch. */
	return HomeDir() + "/.config/" AURORA_ORG "/" AURORA_APP;
}

std::string ConfigFile() { return ConfigDir() + "/launcher.conf"; }

void MakeDirsP( const std::string &path )
{
	std::string acc;
	for( size_t i = 1; i <= path.size(); ++i )
	{
		if( i == path.size() || path[i] == '/' )
		{
			acc.assign( path, 0, i );
			if( !acc.empty()) mkdir( acc.c_str(), 0755 );
		}
	}
}

struct LauncherSettings
{
	std::string path;
	float       r_3d_scale = 0.5f;
};

LauncherSettings g_settings;

// ----------------------------------------------------------------------
// Engine parameters set from the launcher, as a table: one row per
// setting, the Settings tab draws them in a loop. A row may hang on a
// switch (requires / requiresOff), which indents it under that switch and
// greys it out while it can't be used, and two switches that do the same
// thing two ways exclude each other (excludes).
// ----------------------------------------------------------------------
enum SettingKind
{
	SETTING_TOGGLE,   // on/off
	SETTING_CHOICE,   // one of a few values, as a row of buttons
	SETTING_SLIDER,   // a value in a range, a slider with a step
};

struct SettingChoice { const char *label; const char *value; };

struct GameSetting
{
	const char *key;                       // the engine parameter
	const char *label;
	const char *hint;                      // a line under the setting, or nullptr
	SettingKind kind;
	const char *defaultValue;
	bool        inverted;                  // SETTING_TOGGLE: "1" means off (skip-style parameters)
	std::vector<SettingChoice> choices;    // SETTING_CHOICE
	float       minValue, maxValue, step;  // SETTING_SLIDER
	const char *requires;                  // usable only while this switch is on (and usable itself)
	const char *requiresOff;               // usable only while this switch is off
	const char *excludes;                  // SETTING_TOGGLE: turning this on turns that one off
};

/* EXAMPLE: cvars of an idTech4 engine (DIII4A / idTech4A++). Replace them
   with the parameters your engine takes. The shadows show the grouping:
   two ways of soft shadows under the shadows switch, which exclude each
   other, the quality under the one it belongs to. */
static const std::vector<GameSetting> kGameSettings = {
	{ "cg_shadows", "Тени", "Тени персонажей. Объёмные заметно нагружают GPU.",
		SETTING_CHOICE, "1", false, { { "Выкл", "0" }, { "Простые", "1" }, { "Объёмные", "2" } }, 0, 0, 0 },
	{ "r_wolffog", "Туман", "Объёмный туман на картах.",
		SETTING_TOGGLE, "1", false, {}, 0, 0, 0 },
	{ "r_dynamiclight", "Динамическое освещение", "Вспышки выстрелов и пр. освещают мир.",
		SETTING_TOGGLE, "1", false, {}, 0, 0, 0 },
	{ "com_maxfps", "Лимит FPS", "Меньше нагрев и расход батареи.",
		SETTING_CHOICE, "76", false, { { "Нет", "0" }, { "30", "30" }, { "60", "60" }, { "76", "76" } }, 0, 0, 0 },
};

/* Current value of every setting, in the order of the table. */
std::vector<std::string> g_paramValues;

void ResetGameSettings()
{
	g_paramValues.clear();
	for( const GameSetting &g : kGameSettings )
		g_paramValues.push_back( g.defaultValue );
}

int FindGameSetting( const std::string &key )
{
	for( size_t i = 0; i < kGameSettings.size(); ++i )
		if( key == kGameSettings[i].key )
			return (int)i;
	return -1;
}

/* A switch reads as on, whichever way its parameter counts. */
bool SettingIsOn( int i )
{
	if( i < 0 || i >= (int)g_paramValues.size())
		return false;
	return ( atoi( g_paramValues[i].c_str()) != 0 ) != kGameSettings[i].inverted;
}

void SettingSetOn( int i, bool on )
{
	if( i >= 0 && i < (int)g_paramValues.size())
		g_paramValues[i] = ( on != kGameSettings[i].inverted ) ? "1" : "0";
}

/* Whether a setting can be changed: what it requires is on and usable in
   turn, what it requires off is off. */
bool SettingIsUsable( int i )
{
	const GameSetting &g = kGameSettings[i];
	if( g.requires )
	{
		const int r = FindGameSetting( g.requires );
		if( r >= 0 && ( !SettingIsOn( r ) || !SettingIsUsable( r )))
			return false;
	}
	if( g.requiresOff && SettingIsOn( FindGameSetting( g.requiresOff )))
		return false;
	return true;
}

/* How deep a setting sits under the switches it requires. */
int SettingDepth( int i )
{
	int depth = 0;
	while( i >= 0 && kGameSettings[i].requires )
	{
		i = FindGameSetting( kGameSettings[i].requires );
		++depth;
	}
	return depth;
}

std::string TrimStr( const std::string &s )
{
	size_t a = 0, b = s.size();
	while( a < b && ( s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n' )) ++a;
	while( b > a && ( s[b-1] == ' ' || s[b-1] == '\t' || s[b-1] == '\r' || s[b-1] == '\n' )) --b;
	return s.substr( a, b - a );
}

void LoadSettings()
{
	ResetGameSettings();
	FILE *f = fopen( ConfigFile().c_str(), "rb" );
	if( !f ) return;
	char line[4096];
	while( fgets( line, sizeof( line ), f ))
	{
		std::string s = TrimStr( line );
		if( s.empty() || s[0] == '#' ) continue;
		size_t eq = s.find( '=' );
		if( eq == std::string::npos ) continue;
		std::string k = TrimStr( s.substr( 0, eq ));
		std::string v = TrimStr( s.substr( eq + 1 ));
		if( k == "path" )            g_settings.path = v;
		else if( k == "r_3d_scale" ) g_settings.r_3d_scale = (float)atof( v.c_str());
		else if( k.compare( 0, 6, "param." ) == 0 )
		{
			const int i = FindGameSetting( k.substr( 6 ));
			if( i >= 0 && !v.empty())
				g_paramValues[i] = v;
		}
	}
	fclose( f );

	/* a config from before two switches excluded each other may have both
	   on: the one listed first wins */
	for( size_t i = 0; i < kGameSettings.size(); ++i )
		if( kGameSettings[i].excludes && SettingIsOn( (int)i ))
			SettingSetOn( FindGameSetting( kGameSettings[i].excludes ), false );

	if( g_settings.r_3d_scale < 0.25f ) g_settings.r_3d_scale = 0.25f;
	if( g_settings.r_3d_scale > 2.0f )  g_settings.r_3d_scale = 2.0f;
}

void SaveSettings()
{
	MakeDirsP( ConfigDir());
	FILE *f = fopen( ConfigFile().c_str(), "wb" );
	if( !f ) return;
	fprintf( f, "path=%s\n",         g_settings.path.c_str());
	fprintf( f, "r_3d_scale=%.3f\n", g_settings.r_3d_scale );
	for( size_t i = 0; i < kGameSettings.size() && i < g_paramValues.size(); ++i )
		fprintf( f, "param.%s=%s\n", kGameSettings[i].key, g_paramValues[i].c_str());
	fclose( f );
}

/* Browser start directory: the picked path if any, else the conventional
   AuroraOS location ~/Downloads/Games/<app>, else ~/Downloads. */
std::string DefaultBrowserDir()
{
	if( !g_picker.selected.empty()) return g_picker.selected;
	std::string home = HomeDir();
	std::string games = home + "/Downloads/Games/" AURORA_APP;
	if( IsDir( games ))                    return games;
	if( IsDir( home + "/Downloads" ))      return home + "/Downloads";
	return home;
}

// ----------------------------------------------------------------------
// Touch events: tap vs drag (finger coordinates are normalised 0..1)
// ----------------------------------------------------------------------
void ProcessTouchEvent( const SDL_Event &in, int win_w, int win_h )
{
	if( in.type != SDL_FINGERDOWN && in.type != SDL_FINGERUP && in.type != SDL_FINGERMOTION )
		return;

	/* tfinger.x/y are normalised 0..1 — scale to window pixels. */
	float px = in.tfinger.x * (float)win_w;
	float py = in.tfinger.y * (float)win_h;

	const float TAP_THRESHOLD = 16.f;

	if( in.type == SDL_FINGERDOWN )
	{
		g_touch.active     = true;
		g_touch.start_x    = px;
		g_touch.start_y    = py;
		g_touch.last_x     = px;
		g_touch.last_y     = py;
		g_touch.total_dist = 0.f;
		g_touch.drag       = InDragRect( px, py );

		/* Move the ImGui "mouse" under the finger so the hover test picks
		   the right window for any subsequent scroll. */
		SDL_Event mv = {};
		mv.type = SDL_MOUSEMOTION;
		mv.motion.timestamp = in.tfinger.timestamp;
		mv.motion.windowID  = SDL_GetWindowID( g_window );
		mv.motion.which     = SDL_TOUCH_MOUSEID;
		mv.motion.x         = (int)px;
		mv.motion.y         = (int)py;
		SDL_PushEvent( &mv );

		/* on a slider the finger holds the mouse button down right away */
		if( g_touch.drag )
			PushMouseButton( in.tfinger.timestamp, SDL_MOUSEBUTTONDOWN, px, py );
	}
	else if( in.type == SDL_FINGERMOTION && g_touch.active && g_touch.drag )
	{
		/* dragging a slider: the mouse follows the finger, no scroll */
		g_touch.last_x = px;
		g_touch.last_y = py;

		SDL_Event mv = {};
		mv.type = SDL_MOUSEMOTION;
		mv.motion.timestamp = in.tfinger.timestamp;
		mv.motion.windowID  = SDL_GetWindowID( g_window );
		mv.motion.which     = SDL_TOUCH_MOUSEID;
		mv.motion.state     = SDL_BUTTON_LMASK;
		mv.motion.x         = (int)px;
		mv.motion.y         = (int)py;
		SDL_PushEvent( &mv );
	}
	else if( in.type == SDL_FINGERUP && g_touch.active && g_touch.drag )
	{
		PushMouseButton( in.tfinger.timestamp, SDL_MOUSEBUTTONUP, px, py );
		g_touch.active = false;
		g_touch.drag = false;
	}
	else if( in.type == SDL_FINGERMOTION && g_touch.active )
	{
		float dx = px - g_touch.last_x;
		float dy = py - g_touch.last_y;
		g_touch.total_dist += sqrtf( dx * dx + dy * dy );
		g_touch.last_x = px;
		g_touch.last_y = py;
		/* The finger has clearly moved — the gesture is a scroll. */
		if( g_touch.total_dist >= TAP_THRESHOLD )
			g_scroll_pending_px += dy;
	}
	else if( in.type == SDL_FINGERUP && g_touch.active )
	{
		if( g_touch.total_dist < TAP_THRESHOLD )
		{
			/* Tap — down+up at the original point so ImGui sees a click. */
			SDL_Event d = {};
			d.type = SDL_MOUSEBUTTONDOWN;
			d.button.timestamp = in.tfinger.timestamp;
			d.button.which     = SDL_TOUCH_MOUSEID;
			d.button.button    = SDL_BUTTON_LEFT;
			d.button.state     = SDL_PRESSED;
			d.button.clicks    = 1;
			d.button.x         = (int)g_touch.start_x;
			d.button.y         = (int)g_touch.start_y;
			SDL_PushEvent( &d );

			SDL_Event u = d;
			u.type = SDL_MOUSEBUTTONUP;
			u.button.state = SDL_RELEASED;
			SDL_PushEvent( &u );
		}
		g_touch.active = false;
	}
}

void ApplyPendingScroll()
{
	if( g_scroll_pending_px == 0.f ) return;
	ImGuiIO &io = ImGui::GetIO();
	/* Pixels -> wheel ticks: ImGui scrolls 5*FontSize px per tick
	   (UpdateMouseWheel: scroll_step = min(5*FontSize, 0.67*window
	   height)). Dividing by exactly that step makes the content track the
	   finger 1:1. */
	const float px_per_tick = 5.f * ImGui::GetFontSize();
	io.MouseWheel += g_scroll_pending_px / px_per_tick;
	g_scroll_pending_px = 0.f;
}

// ----------------------------------------------------------------------
// Directory listing helper (subdirectories only)
// ----------------------------------------------------------------------
std::vector<std::string> ListSubdirs( const std::string &dir )
{
	std::vector<std::string> out;
	DIR *d = opendir( dir.c_str());
	if( !d ) return out;
	dirent *ent;
	while(( ent = readdir( d )))
	{
		const char *n = ent->d_name;
		if( n[0] == '.' ) continue; /* skip hidden entries and . / .. */
		std::string full = dir + "/" + n;
		if( IsDir( full )) out.push_back( n );
	}
	closedir( d );
	std::sort( out.begin(), out.end(), []( const std::string &a, const std::string &b )
	{
		return strcasecmp( a.c_str(), b.c_str()) < 0;
	});
	return out;
}

std::string ParentOf( const std::string &dir )
{
	if( dir.empty() || dir == "/" ) return "/";
	size_t s = dir.find_last_of( '/' );
	if( s == std::string::npos || s == 0 ) return "/";
	return dir.substr( 0, s );
}

// ----------------------------------------------------------------------
// GL attributes: mirror the set the engine will request for its own
// window/context. Keep these in sync.
// ----------------------------------------------------------------------
void SetGLAttributesForEngine()
{
	SDL_GL_SetAttribute( SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_ES );
	SDL_GL_SetAttribute( SDL_GL_CONTEXT_MAJOR_VERSION, 3 );
	SDL_GL_SetAttribute( SDL_GL_CONTEXT_MINOR_VERSION, 0 );
#ifdef SDL_HINT_VIDEO_X11_FORCE_EGL
	SDL_SetHint( SDL_HINT_VIDEO_X11_FORCE_EGL, "1" );
#endif
#ifdef SDL_HINT_OPENGL_ES_DRIVER
	SDL_SetHint( SDL_HINT_OPENGL_ES_DRIVER, "1" );
#endif

	SDL_GL_SetAttribute( SDL_GL_RED_SIZE,     8 );
	SDL_GL_SetAttribute( SDL_GL_GREEN_SIZE,   8 );
	SDL_GL_SetAttribute( SDL_GL_BLUE_SIZE,    8 );
	SDL_GL_SetAttribute( SDL_GL_ALPHA_SIZE,   8 );
	SDL_GL_SetAttribute( SDL_GL_DEPTH_SIZE,  24 );
	SDL_GL_SetAttribute( SDL_GL_STENCIL_SIZE, 8 );
	SDL_GL_SetAttribute( SDL_GL_DOUBLEBUFFER, 1 );
}

// ----------------------------------------------------------------------
// Directory browser (on top of the main launcher window)
// ----------------------------------------------------------------------
void DrawDirectoryBrowser( int win_w, int win_h )
{
	if( !g_picker.browser_open ) return;

	const float fs = ES();
	ImGui::SetNextWindowPos(  ImVec2( fs * 0.5f, fs * 0.5f ));
	ImGui::SetNextWindowSize( ImVec2( win_w - fs, win_h - fs ));
	ImGuiWindowFlags flags = ImGuiWindowFlags_NoTitleBar
		| ImGuiWindowFlags_NoResize
		| ImGuiWindowFlags_NoMove
		| ImGuiWindowFlags_NoCollapse
		| ImGuiWindowFlags_NoSavedSettings;
	ImGui::Begin( "##browser", nullptr, flags );

	ImGui::PushStyleVar( ImGuiStyleVar_FramePadding, ImVec2( fs * 0.6f, fs * 0.5f ));
	ImGui::PushStyleVar( ImGuiStyleVar_ItemSpacing,  ImVec2( fs * 0.4f, fs * 0.6f ));

	ImGui::Text( "Текущий путь:" );
	ImGui::TextWrapped( "%s", g_picker.current_dir.c_str());
	ImGui::Spacing();

	const float row_h = fs * 2.5f * kBtnScale;

	/* Action buttons span the full width and stack vertically (touch). */
	if( ImGui::Button( "Выбрать эту папку", ImVec2( -1, row_h )))
	{
		g_picker.selected     = g_picker.current_dir;
		g_picker.valid_pick   = ValidateResourceDir( g_picker.selected );
		g_picker.browser_open = false;
		RescanMods();
	}
	if( ImGui::Button( "Вверх", ImVec2( -1, row_h )))
		g_picker.current_dir = ParentOf( g_picker.current_dir );
	if( ImGui::Button( "Отмена", ImVec2( -1, row_h )))
		g_picker.browser_open = false;

	ImGui::Separator();

	/* Subdirectories — a flat list (visually NOT buttons): Selectable with
	   no background, left-aligned text, a "[  ]" marker before the name
	   (no emoji in the font — the glyph ranges don't include them). The
	   first entry is always "[  ] .." — go up one level. Every entry is
	   inset 3 mm from both edges of the scroll view (the launcher font is
	   4.5 mm, so compute from the real font size, not the squashed ES). */
	const float pad_x  = ImGui::GetFontSize() * ( 3.f / 4.5f );
	const float item_h = row_h * 0.9f;
	ImGui::BeginChild( "##dir_list", ImVec2( 0, 0 ), false,
		ImGuiWindowFlags_AlwaysVerticalScrollbar );

	/* Highlight entries only while the finger is on the screen. After
	   FINGERUP the synthetic mouse stays at the tap point, and the entry
	   with the same index in the NEW list would stay "hovered" — without a
	   touch, suppress hover/active. */
	const bool highlight = g_touch.active;
	if( !highlight )
	{
		ImGui::PushStyleColor( ImGuiCol_HeaderHovered, ImVec4( 0, 0, 0, 0 ));
		ImGui::PushStyleColor( ImGuiCol_HeaderActive,  ImVec4( 0, 0, 0, 0 ));
	}

	auto drawItem = [&]( const char *label ) -> bool
	{
		ImGui::SetCursorPosX( ImGui::GetCursorPosX() + pad_x );
		return ImGui::Selectable( label, false, 0,
			ImVec2( ImGui::GetContentRegionAvail().x - pad_x, item_h ));
	};

	if( drawItem( "[  ] .." ))
		g_picker.current_dir = ParentOf( g_picker.current_dir );

	auto subs = ListSubdirs( g_picker.current_dir );
	for( const auto &name : subs )
	{
		std::string label = "[  ] " + name;
		if( drawItem( label.c_str()))
		{
			std::string next = g_picker.current_dir;
			if( next != "/" ) next += "/";
			next += name;
			g_picker.current_dir = next;
		}
	}

	if( !highlight )
		ImGui::PopStyleColor( 2 );

	ImGui::EndChild();

	ImGui::PopStyleVar( 2 );
	ImGui::End();
}

// ----------------------------------------------------------------------
// Tab "Game"
// ----------------------------------------------------------------------
void StartGame( const char *mod )
{
	g_launch     = true;
	g_launch_mod = mod;
}

void DrawTab_Game()
{
	const float fs    = ES();
	const float btn_h = fs * 3.3f * kBtnScale;

	ImGui::Text( "Путь к ресурсам:" );
	ImGui::TextWrapped( "%s", g_picker.selected.empty()
		? "(не выбран)"
		: g_picker.selected.c_str());

	ImGui::Spacing();
	if( ImGui::Button( "Выбрать папку...", ImVec2( -1, btn_h )))
		g_browser_open_pending = true; /* opens on the next frame */

	ImGui::Spacing();
	if( g_picker.selected.empty())
	{
		ImGui::TextColored( ImVec4( 0.9f, 0.7f, 0.2f, 1.f ),
			"Выберите папку с ресурсами игры" );
	}
	else if( g_picker.valid_pick )
	{
		ImGui::TextColored( ImVec4( 0.4f, 0.9f, 0.4f, 1.f ),
			"Ресурсы найдены." );
	}
	else
	{
		ImGui::TextColored( ImVec4( 0.95f, 0.4f, 0.4f, 1.f ),
			"В выбранной папке не найдены ресурсы игры." );
	}

	ImGui::Dummy( ImVec2( 0, fs * 0.5f ));

	const bool can_launch = !g_picker.selected.empty() && g_picker.valid_pick;
	ImGui::BeginDisabled( !can_launch );

	/* Base game. TODO: button label — the game's name. */
	if( ImGui::Button( "Начать игру", ImVec2( -1, btn_h )))
		StartGame( "" );

	/* Mod/DLC buttons: always visible, disabled when the mod's files were
	   not found under the picked directory (RescanMods cache). */
	for( size_t i = 0; i < kMods.size(); ++i )
	{
		ImGui::BeginDisabled( !g_picker.mod_present[i] );
		if( ImGui::Button( kMods[i].label, ImVec2( -1, btn_h )))
			StartGame( kMods[i].id );
		ImGui::EndDisabled();
	}
	if( !kMods.empty())
		ImGui::TextDisabled( "Дополнения активны при наличии их файлов в папке ресурсов" );

	ImGui::EndDisabled();
}

// ----------------------------------------------------------------------
// Engine parameters, part of the "Settings" tab
// ----------------------------------------------------------------------
void DrawGameSettings()
{
	const float fs = ES();
	const float btn_h = fs * 3.f * kBtnScale;
	const ImVec4 on_color( 0x3B / 255.f, 0x82 / 255.f, 0xF6 / 255.f, 1.f );

	ImGui::Dummy( ImVec2( 0, fs ));
	ImGui::Separator();
	ImGui::Dummy( ImVec2( 0, fs * 0.5f ));
	ImGui::TextUnformatted( "Графика" );

	for( size_t i = 0; i < kGameSettings.size(); ++i )
	{
		const GameSetting &g = kGameSettings[i];
		std::string &value = g_paramValues[i];

		ImGui::PushID( (int)i );
		ImGui::Dummy( ImVec2( 0, fs * 0.5f ));

		/* settings that hang on a switch sit under it, greyed out while
		   they can't be used */
		const float indent = fs * 1.5f * SettingDepth( (int)i );
		if( indent > 0.0f )
			ImGui::Indent( indent );
		ImGui::BeginDisabled( !SettingIsUsable( (int)i ));

		switch( g.kind )
		{
		case SETTING_TOGGLE:
		{
			bool on = SettingIsOn( (int)i );
			if( AuroraLauncher_LabelToggle( g.label, &on, ControlHeight()))
			{
				SettingSetOn( (int)i, on );
				if( on && g.excludes )
					SettingSetOn( FindGameSetting( g.excludes ), false );
			}
			break;
		}
		case SETTING_CHOICE:
		{
			ImGui::TextUnformatted( g.label );
			const size_t n = g.choices.size();
			const float w = ( ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x * ( n - 1 )) / n;
			for( size_t c = 0; c < n; ++c )
			{
				const bool picked = value == g.choices[c].value;
				if( picked )
					ImGui::PushStyleColor( ImGuiCol_Button, on_color );
				if( ImGui::Button( g.choices[c].label, ImVec2( w, btn_h )))
					value = g.choices[c].value;
				if( picked )
					ImGui::PopStyleColor();
				if( c + 1 < n )
					ImGui::SameLine();
			}
			break;
		}
		case SETTING_SLIDER:
		{
			ImGui::TextUnformatted( g.label );
			float f = (float)atof( value.c_str());
			float rect[4];
			if( AuroraLauncher_StepSlider( g.key, &f, g.minValue, g.maxValue, g.step, "%.2f", ControlHeight(), rect ))
			{
				char buf[32];
				snprintf( buf, sizeof( buf ), "%.2f", f );
				value = buf;
			}
			RegisterDragRect( rect );
			break;
		}
		}

		if( g.hint )
			ImGui::TextDisabled( "%s", g.hint );

		ImGui::EndDisabled();
		if( indent > 0.0f )
			ImGui::Unindent( indent );

		ImGui::PopID();
	}

	ImGui::Dummy( ImVec2( 0, fs ));
	if( ImGui::Button( "Сбросить", ImVec2( -1, btn_h )))
		ResetGameSettings();
}

// ----------------------------------------------------------------------
// Tab "Settings"
// ----------------------------------------------------------------------
void DrawTab_Settings()
{
	const float fs = ES();

	ImGui::Dummy( ImVec2( 0, fs * 0.5f ));
	ImGui::TextWrapped( "Разрешение рендера (3D scale)" );
	ImGui::TextWrapped(
		"Множитель размера буфера рендеринга относительно экрана. "
		"0.5 = половина разрешения (быстрее), 1.0 = полное, "
		"2.0 = supersampling (чётче, но медленнее)." );
	ImGui::Dummy( ImVec2( 0, fs * 0.5f ));

	/* a slider with - and + at its sides, stepping by 0.05; its track is
	   registered so that a finger on it drags rather than scrolls */
	{
		float rect[4];
		AuroraLauncher_StepSlider( "r_3d_scale", &g_settings.r_3d_scale, 0.25f, 2.0f, 0.05f,
			"%.2f", ControlHeight(), rect );
		RegisterDragRect( rect );
	}

	ImGui::Spacing();
	/* Presets — large finger targets. */
	const float btn_h = fs * 3.f * kBtnScale;
	const float btn_w = (( ImGui::GetContentRegionAvail().x - fs * 2.f ) / 5.f );
	auto preset = [&]( const char *label, float value )
	{
		if( ImGui::Button( label, ImVec2( btn_w, btn_h )))
			g_settings.r_3d_scale = value;
	};
	preset( "0.25", 0.25f ); ImGui::SameLine();
	preset( "0.50", 0.50f ); ImGui::SameLine();
	preset( "0.75", 0.75f ); ImGui::SameLine();
	preset( "1.0",  1.00f ); ImGui::SameLine();
	preset( "2.0",  2.00f );

	ImGui::Dummy( ImVec2( 0, fs ));
	ImGui::TextColored( ImVec4( 0.6f, 0.8f, 1.f, 1.f ),
		"Текущее значение: %.2f", g_settings.r_3d_scale );

	DrawGameSettings();
}

// ----------------------------------------------------------------------
// Tab "About"
// ----------------------------------------------------------------------
void DrawTab_About()
{
	ImGui::TextWrapped(
		"Программа предоставляется AS IS, без каких-либо гарантий.\n\n"
		"Ресурсы игры не распространяются с этим приложением — "
		"приобретите игру легально и укажите путь к ним во вкладке «Игра»." );
	ImGui::Spacing();
	ImGui::Separator();
	ImGui::Spacing();
	ImGui::TextWrapped(
		"Движок: iortcw (Return to Castle Wolfenstein SP), лицензия GPLv3.\n"
		"Исходный код: https://github.com/iortcw/iortcw" );
	ImGui::Spacing();
	ImGui::TextWrapped(
		"Подписывайтесь в телеграм. Свежие порты игр и новости об ОС Аврора:" );

	/* Clickable link: underlined text in the theme accent colour, opened
	   via SDL_OpenURL on tap. */
	{
		const ImVec4 accent( 0x3B / 255.f, 0x82 / 255.f, 0xF6 / 255.f, 1.f );
		ImGui::PushStyleColor( ImGuiCol_Text, accent );
		ImGui::TextUnformatted( "sashikknox Все портит! — t.me/auroraosgames" );
		ImGui::PopStyleColor();
		ImVec2 rmin = ImGui::GetItemRectMin();
		ImVec2 rmax = ImGui::GetItemRectMax();
		ImGui::GetWindowDrawList()->AddLine(
			ImVec2( rmin.x, rmax.y ), ImVec2( rmax.x, rmax.y ),
			ImGui::GetColorU32( accent ));
		if( ImGui::IsItemClicked())
			SDL_OpenURL( "https://t.me/auroraosgames" );
	}

	ImGui::Spacing();
	ImGui::Separator();
	ImGui::Spacing();
	ImGui::TextWrapped(
		"Сторонние компоненты:\n"
		"  Dear ImGui (c) Omar Cornut, лицензия MIT\n"
		"  SDL2, лицензия zlib" );
}

// ----------------------------------------------------------------------
// Tab row: custom buttons in the theme style (the stock ImGui TabBar is
// blue and doesn't fit), rounded at the top only. The row itself is fixed
// — only the content below it scrolls.
// ----------------------------------------------------------------------
int g_active_tab = 0;

void DrawTabsRow()
{
	static const char *names[] = { "Игра", "Настройки", "О программе" };
	const float fs       = ES();
	const float tab_h    = fs * 2.6f * kTabScale;
	const float gap      = fs * 0.4f;
	const float avail    = ImGui::GetContentRegionAvail().x;
	const float tab_w    = ( avail - gap * 2.f ) / 3.f;
	const float rounding = fs * 0.8f;

	/* Colours come from the active theme: the active tab is accented, the
	   rest look like inactive frames. */
	const ImVec4 accent  = ImGui::GetStyleColorVec4( ImGuiCol_SliderGrab );
	const ImVec4 normal  = ImGui::GetStyleColorVec4( ImGuiCol_FrameBg );
	const ImVec4 hovered = ImGui::GetStyleColorVec4( ImGuiCol_FrameBgHovered );

	ImDrawList *dl = ImGui::GetWindowDrawList();
	for( int i = 0; i < 3; i++ )
	{
		if( i > 0 )
			ImGui::SameLine( 0.f, gap );

		ImGui::PushID( i );
		ImGui::InvisibleButton( "##tab", ImVec2( tab_w, tab_h ));
		const bool sel = ( g_active_tab == i );
		if( ImGui::IsItemClicked())
			g_active_tab = i;

		const ImVec4 col  = sel ? accent : ( ImGui::IsItemHovered() ? hovered : normal );
		const ImVec2 rmin = ImGui::GetItemRectMin();
		const ImVec2 rmax = ImGui::GetItemRectMax();
		dl->AddRectFilled( rmin, rmax, ImGui::GetColorU32( col ),
			rounding, ImDrawFlags_RoundCornersTop );

		const ImVec2 ts = ImGui::CalcTextSize( names[i] );
		dl->AddText( ImVec2( rmin.x + ( tab_w - ts.x ) * 0.5f,
				rmin.y + ( tab_h - ts.y ) * 0.5f ),
			ImGui::GetColorU32( ImGuiCol_Text ), names[i] );
		ImGui::PopID();
	}
}

// ----------------------------------------------------------------------
// Root launcher window (fullscreen, undecorated)
// ----------------------------------------------------------------------
void DrawLauncherUI( bool &user_quit, int win_w, int win_h )
{
	/* the sliders register themselves again as they are drawn */
	g_drag_rects.clear();

	/* Deferred browser open — here, at the start of the frame: the tap
	   release that opened it is already in the previous frame and can't
	   fall through into the window. */
	if( g_browser_open_pending )
	{
		g_browser_open_pending = false;
		g_picker.current_dir   = DefaultBrowserDir();
		g_picker.browser_open  = true;
	}

	ImGui::SetNextWindowPos(  ImVec2( 0, 0 ));
	ImGui::SetNextWindowSize( ImVec2( (float)win_w, (float)win_h ));
	ImGuiWindowFlags flags = ImGuiWindowFlags_NoTitleBar
		| ImGuiWindowFlags_NoResize
		| ImGuiWindowFlags_NoMove
		| ImGuiWindowFlags_NoCollapse
		| ImGuiWindowFlags_NoBringToFrontOnFocus
		| ImGuiWindowFlags_NoSavedSettings;

	ImGui::Begin( "##launcher", nullptr, flags );

	const float fs = ES();
	ImGui::PushStyleVar( ImGuiStyleVar_FramePadding, ImVec2( fs * 1.0f, fs * 0.6f ));
	ImGui::PushStyleVar( ImGuiStyleVar_ItemSpacing,  ImVec2( fs * 0.5f, fs * 0.6f ));

	ImVec2 hdr = ImGui::CalcTextSize( AURORA_APP " (AuroraOS)" );
	ImGui::SetCursorPos( ImVec2(( win_w - hdr.x ) * 0.5f, fs * 1.2f ));
	ImGui::TextUnformatted( AURORA_APP " (AuroraOS)" );

	/* Tab row — fixed, not scrollable. */
	DrawTabsRow();
	ImGui::Spacing();

	/* Active tab content lives in a scrollable child: with the large font
	   and the mod buttons it can overflow the screen height. */
	const float exit_h = fs * 3.3f * kBtnScale;
	const float avail_h = win_h - ImGui::GetCursorPosY() - exit_h
		- fs * 1.5f - ImGui::GetStyle().ItemSpacing.y;
	ImGui::BeginChild( "##content", ImVec2( 0, avail_h ), false );

	switch( g_active_tab )
	{
	case 0:  DrawTab_Game();     break;
	case 1:  DrawTab_Settings(); break;
	default: DrawTab_About();    break;
	}

	ImGui::EndChild();

	/* "Exit" — at the bottom, full width. */
	ImGui::SetCursorPosY( win_h - exit_h - fs * 1.5f );
	if( ImGui::Button( "Выход", ImVec2( -1, exit_h )))
		user_quit = true;

	ImGui::PopStyleVar( 2 );
	ImGui::End();

	DrawDirectoryBrowser( win_w, win_h );
}

/* One "LOADING" frame before handing control to the engine: engine init
   and the first asset load take a noticeable while, and a frozen frame
   with a pressed button looks broken. */
void DrawLoadingFrame()
{
	int win_w = 0, win_h = 0;
	SDL_GetWindowSize( g_window, &win_w, &win_h );

	/* Drain queued events so NewFrame sees a clean state. */
	SDL_Event drain;
	while( SDL_PollEvent( &drain ))
		ImGui_ImplSDL2_ProcessEvent( &drain );

	ImGui_ImplOpenGL3_NewFrame();
	ImGui_ImplSDL2_NewFrame();
	ImGui::NewFrame();

	ImGui::SetNextWindowPos(  ImVec2( 0, 0 ));
	ImGui::SetNextWindowSize( ImVec2( (float)win_w, (float)win_h ));
	ImGuiWindowFlags wflags = ImGuiWindowFlags_NoTitleBar
		| ImGuiWindowFlags_NoResize
		| ImGuiWindowFlags_NoMove
		| ImGuiWindowFlags_NoCollapse
		| ImGuiWindowFlags_NoBringToFrontOnFocus
		| ImGuiWindowFlags_NoSavedSettings
		| ImGuiWindowFlags_NoScrollbar;
	ImGui::Begin( "##loading", nullptr, wflags );
	const char *txt = "ЗАГРУЗКА";
	ImVec2 sz = ImGui::CalcTextSize( txt );
	ImGui::SetCursorPos( ImVec2(( win_w - sz.x ) * 0.5f, ( win_h - sz.y ) * 0.5f ));
	ImGui::TextUnformatted( txt );
	ImGui::End();

	ImGui::Render();
	glViewport( 0, 0, win_w, win_h );
	glClearColor( 0.08f, 0.08f, 0.10f, 1.0f );
	glClear( GL_COLOR_BUFFER_BIT );
	ImGui_ImplOpenGL3_RenderDrawData( ImGui::GetDrawData() );
	SDL_GL_SwapWindow( g_window );
}

} // namespace

extern "C" {

launcher_result_t Launcher_Run( void )
{
	/* Don't let SDL synthesise mouse events from touch: the launcher
	   converts taps/drags itself (ProcessTouchEvent), and with synthesis
	   enabled every tap arrives twice (SDL's pair + ours) — double clicks
	   on buttons. Set BEFORE SDL_Init(SDL_INIT_VIDEO): the hint value is
	   picked up by a callback during mouse initialisation. */
	SDL_SetHint( SDL_HINT_TOUCH_MOUSE_EVENTS, "0" );

	/* SDL_INIT_VIDEO was normally already done by the engine's platform
	   init before we got here. If it wasn't, bring it up. */
	if( SDL_WasInit( SDL_INIT_VIDEO ) == 0 )
	{
		if( SDL_Init( SDL_INIT_VIDEO | SDL_INIT_EVENTS ) < 0 )
		{
			fprintf( stderr, "Launcher: SDL_Init failed: %s\n", SDL_GetError() );
			return LAUNCHER_QUIT;
		}
	}

	SetGLAttributesForEngine();

	/* Window size: prefer usable bounds (on a portrait panel that's e.g.
	   1080x2400 — already accounting for the compositor transform), fall
	   back to the desktop mode. Do NOT use a bare SDL_GetDesktopDisplayMode:
	   it can report the panel's native landscape (e.g. 2400x1080) without
	   rotation — the window comes out landscape and the FBO blit targets a
	   wrong viewport. */
	int win_w = 1080, win_h = 1920;
	{
		SDL_Rect bounds;
		if( SDL_GetDisplayUsableBounds( 0, &bounds ) == 0 && bounds.w > 0 && bounds.h > 0 )
		{
			win_w = bounds.w;
			win_h = bounds.h;
		}
		else
		{
			SDL_DisplayMode dm;
			if( SDL_GetDesktopDisplayMode( 0, &dm ) == 0 )
			{
				win_w = dm.w;
				win_h = dm.h;
			}
		}
		printf( "Launcher: window %dx%d\n", win_w, win_h );
		fflush( stdout );
	}

	g_window = SDL_CreateWindow( AURORA_APP " (AuroraOS)",
		SDL_WINDOWPOS_UNDEFINED, SDL_WINDOWPOS_UNDEFINED,
		win_w, win_h,
		SDL_WINDOW_OPENGL | SDL_WINDOW_FULLSCREEN );
	if( !g_window )
	{
		fprintf( stderr, "Launcher: SDL_CreateWindow failed: %s\n", SDL_GetError() );
		return LAUNCHER_QUIT;
	}

	g_context = SDL_GL_CreateContext( g_window );
	if( !g_context )
	{
		fprintf( stderr, "Launcher: SDL_GL_CreateContext failed: %s\n", SDL_GetError() );
		SDL_DestroyWindow( g_window );
		g_window = nullptr;
		return LAUNCHER_QUIT;
	}

	SDL_GL_MakeCurrent( g_window, g_context );
	SDL_GL_SetSwapInterval( 1 );

	g_owned = true;

	IMGUI_CHECKVERSION();
	ImGui::CreateContext();
	ImGuiIO &io = ImGui::GetIO();
	io.IniFilename = nullptr; /* don't write imgui.ini (sandbox) */
	io.LogFilename = nullptr;

	/* Font size from the physical DPI: target ~4.5 mm (clamp 14..96 px so
	   a broken/zero DPI can't produce a microscopic or gigantic font). */
	float vdpi = 96.f;
	SDL_GetDisplayDPI( SDL_GetWindowDisplayIndex( g_window ), nullptr, nullptr, &vdpi );
	if( vdpi <= 1.f ) vdpi = 96.f;
	float font_px = 4.5f * ( vdpi / 25.4f );
	if( font_px < 14.f ) font_px = 14.f;
	if( font_px > 96.f ) font_px = 96.f;

	/* Theme: palette + metrics from docs/imgui-theme-spec.md. */
	AuroraLauncher_ApplyTheme( font_px );
	/* Launcher widgets 20% more compact at the same font (paddings,
	   roundings and other theme metrics; explicit sizes go through ES()). */
	ImGui::GetStyle().ScaleAllSizes( kElemScale );

	/* Font — embedded Noto Sans Bold (glyph ranges listed explicitly:
	   Latin-1 + Cyrillic + General Punctuation; the em-dash 0x2014 etc.
	   are NOT in GetGlyphRangesCyrillic and would render as "?"). Emoji
	   ranges deliberately excluded. */
	static const ImWchar kGlyphRanges[] = {
		0x0020, 0x00FF, /* Latin-1 + punctuation */
		0x0400, 0x04FF, /* Cyrillic */
		0x2010, 0x205E, /* General Punctuation (— „ “ ” …) */
		0,
	};
	if( io.Fonts->AddFontFromMemoryCompressedTTF(
		NotoSansBold_compressed_data, NotoSansBold_compressed_size,
		font_px, nullptr, kGlyphRanges ) == nullptr )
	{
		/* Fall back to ImGui's built-in font, scaled. */
		io.FontGlobalScale = font_px / 13.f;
	}

	ImGui_ImplSDL2_InitForOpenGL( g_window, g_context );
	ImGui_ImplOpenGL3_Init( "#version 300 es" );

	/* Config + resource pre-pick: the saved path, else the conventional
	   ~/Downloads/Games/<app> — if valid, the user just presses Start. */
	LoadSettings();
	{
		std::string defdir = HomeDir() + "/Downloads/Games/" AURORA_APP;
		if( !g_settings.path.empty() && ValidateResourceDir( g_settings.path ))
		{
			g_picker.selected   = g_settings.path;
			g_picker.valid_pick = true;
		}
		else if( ValidateResourceDir( defdir ))
		{
			g_picker.selected   = defdir;
			g_picker.valid_pick = true;
		}
		RescanMods();
	}
	// TEMP device debug: which resource path did the launcher end up with
	printf( "Launcher: picked path='%s' valid=%d (saved='%s')\n",
		g_picker.selected.c_str(), (int)g_picker.valid_pick, g_settings.path.c_str() );

	bool user_quit = false;

	/* Debug autostart (env AURORA_LAUNCHER_AUTO=1): after ~2.5 s call the
	   same callback the start button would. */
	const bool auto_start = getenv( "AURORA_LAUNCHER_AUTO" ) != nullptr;
	const Uint32 loop_start = SDL_GetTicks();
	bool auto_fired = false;

	while( !g_launch && !user_quit )
	{
		SDL_GetWindowSize( g_window, &win_w, &win_h );

		SDL_Event ev;
		while( SDL_PollEvent( &ev ))
		{
			ImGui_ImplSDL2_ProcessEvent( &ev );

			if( ev.type == SDL_QUIT )
				user_quit = true;
			else if( ev.type == SDL_FINGERDOWN || ev.type == SDL_FINGERUP || ev.type == SDL_FINGERMOTION )
				ProcessTouchEvent( ev, win_w, win_h );
		}

		if( auto_start && !auto_fired && SDL_GetTicks() - loop_start >= 2500 )
		{
			auto_fired = true;
			StartGame( "" );
		}

		ImGui_ImplOpenGL3_NewFrame();
		ImGui_ImplSDL2_NewFrame();
		ApplyPendingScroll();
		ImGui::NewFrame();

		DrawLauncherUI( user_quit, win_w, win_h );

		ImGui::Render();
		glViewport( 0, 0, win_w, win_h );
		glClearColor( 0.08f, 0.08f, 0.10f, 1.0f );
		glClear( GL_COLOR_BUFFER_BIT );
		ImGui_ImplOpenGL3_RenderDrawData( ImGui::GetDrawData() );

		SDL_GL_SwapWindow( g_window );
	}

	if( g_launch )
	{
		/* Hand the pick over to the engine via env vars (read by the
		   engine at init). Variable names must match what the engine
		   actually reads. */
		setenv( "GAME_RESDIR",    g_picker.selected.c_str(), 1 );
		setenv( "GAME_MOD",       g_launch_mod.c_str(),      1 );
		char scale_buf[32];
		snprintf( scale_buf, sizeof( scale_buf ), "%.3f", g_settings.r_3d_scale );
		setenv( "GAME_R_3D_SCALE", scale_buf, 1 );

		/* the engine parameters, "name value" a line; the engine turns
		   them into its own settings (an idTech engine: +set name value) */
		std::string params;
		for( size_t i = 0; i < kGameSettings.size() && i < g_paramValues.size(); ++i )
		{
			params += kGameSettings[i].key;
			params += ' ';
			params += g_paramValues[i];
			params += '\n';
		}
		setenv( "GAME_PARAMS", params.c_str(), 1 );

		// Only persist a non-empty pick: StartGame via autostart or an
		// abandoned picker must not wipe the saved path with "" (that
		// permanently poisoned launcher.conf on device - an empty path
		// can never recover because the ~/Downloads/Games/<app> default
		// doesn't match the real "RTCW" dir name)
		if( !g_picker.selected.empty() )
		{
			g_settings.path = g_picker.selected;
		}
	}
	/* Save the config on quit too — settings must not be lost. */
	SaveSettings();

	if( g_launch )
	{
		DrawLoadingFrame();
	}

	/* Tear down ImGui — it releases its own VAO/VBO/program/font texture.
	   The SDL window and GL context stay alive and become the engine's.
	   No SDL_Quit here. */
	ImGui_ImplOpenGL3_Shutdown();
	ImGui_ImplSDL2_Shutdown();
	ImGui::DestroyContext();

	if( !g_launch )
	{
		/* User asked to quit before the engine ran. Tear down our own
		   window/context. */
		if( g_context ) { SDL_GL_DeleteContext( g_context ); g_context = nullptr; }
		if( g_window  ) { SDL_DestroyWindow ( g_window  );  g_window  = nullptr; }
		g_owned = false;
		return LAUNCHER_QUIT;
	}

	/* Hand the bare GL context back to a clean state for the engine. */
	SDL_GL_MakeCurrent( g_window, g_context );
	return LAUNCHER_CONTINUE;
}

void *Launcher_GetWindow( void )
{
	return g_owned ? (void *)g_window : nullptr;
}

void *Launcher_GetGLContext( void )
{
	return g_owned ? (void *)g_context : nullptr;
}

void Launcher_ReleaseOwnership( void )
{
	/* Engine has adopted the window/context; we no longer free them. */
	g_owned = false;
}

void Launcher_ReturnOwnership( void *window, void *context )
{
	/* Renderer restart: keep the window alive for the next adoption. */
	g_window  = (SDL_Window *)window;
	g_context = (SDL_GLContext)context;
	g_owned   = ( g_window != nullptr );
}

/* The picked resource root ("" when none). Valid only after a Continue. */
const char *Launcher_GetResourceDir( void )
{
	return g_picker.selected.c_str();
}

/* The FBO content scale picked on the Settings tab. */
float Launcher_GetFboScale( void )
{
	return g_settings.r_3d_scale;
}

/* Engine parameters from the Settings table, "name value" lines. The
   pointer is stable for the process lifetime. */
const char *Launcher_GetEngineParams( void )
{
	static std::string params;
	params.clear();
	for( size_t i = 0; i < kGameSettings.size() && i < g_paramValues.size(); ++i )
	{
		params += kGameSettings[i].key;
		params += ' ';
		params += g_paramValues[i];
		params += '\n';
	}
	return params.c_str();
}

} // extern "C"
