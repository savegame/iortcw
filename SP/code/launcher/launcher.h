/*
launcher.h - AuroraOS in-process launcher (ImGui)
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

#pragma once
#ifndef LAUNCHER_H
#define LAUNCHER_H

#ifdef __cplusplus
extern "C" {
#endif

// Return value of Launcher_Run().
typedef enum
{
	LAUNCHER_CONTINUE = 0, // user pressed Continue → start the engine
	LAUNCHER_QUIT     = 1, // user closed the launcher → exit process
} launcher_result_t;

// Show the launcher UI. Creates the SDL window + GL context and keeps them
// alive after returning so the engine's window-creation code can reuse them.
// Blocks until the user either continues or quits.
launcher_result_t Launcher_Run( void );

// Returns the SDL_Window* the launcher created (or NULL if not launched).
// Cast to (SDL_Window *) on the caller side. Used by the engine's
// window-creation code to avoid creating a second window — AuroraOS will
// kill the process if its window disappears even briefly.
void *Launcher_GetWindow( void );

// Returns the SDL_GLContext the launcher created (or NULL). Same lifetime
// caveats as Launcher_GetWindow().
void *Launcher_GetGLContext( void );

// Called from the engine's window-creation code after the engine has taken
// ownership of the window/context. The launcher will no longer report them
// as its own and will not try to free them on engine shutdown.
void Launcher_ReleaseOwnership( void );

// The reverse of Launcher_ReleaseOwnership(): the engine's renderer shutdown
// (vid_restart) parks the live window/context here instead of destroying
// them, so the next window-creation call adopts the same window again.
void Launcher_ReturnOwnership( void *window, void *context );

// The picked resource root ("" when none). Valid after LAUNCHER_CONTINUE.
const char *Launcher_GetResourceDir( void );

// The FBO content scale picked on the Settings tab.
float Launcher_GetFboScale( void );

// Engine parameters from the Settings table, "name value" lines.
const char *Launcher_GetEngineParams( void );

#ifdef __cplusplus
} // extern "C"
#endif

#endif // LAUNCHER_H
