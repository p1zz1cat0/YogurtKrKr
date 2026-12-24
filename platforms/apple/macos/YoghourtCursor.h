//
//  macOS: the game window's native mouse cursor.
//
#pragma once

extern "C" {

//! Attach the GLFW window from GLViewImpl::getWindow().
void YoghourtCursorAttachWindow(void *glfwWindow);

//! Applies a layer cursor.  The handle is one of the cr* constants or a value
//! returned by TVPGetCursor(); crDefault keeps the plain arrow.
void YoghourtCursorApply(int handle);

//! tTVPMouseCursorState::mcsHidden: no cursor over the game window until the
//! script asks for a visible one again.
void YoghourtCursorSetHidden(int hidden);

//! mcsTempHidden and Window.hideMouseCursor(): invisible until the mouse moves.
void YoghourtCursorHideUntilMouseMoves(void);

//! Advances an animated cursor.  Call once per frame.
void YoghourtCursorTick(void);

//! Advances an animated cursor at a monotonic timestamp in milliseconds.
//! Component checks supply timestamps here; the runtime uses Tick().
void YoghourtCursorTickAt(long long now);
}
