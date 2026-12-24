//
//  macOS: the game window's native mouse cursor.
//
//  Cursors are installed through GLFW: the game window is a GLFW window and
//  GLFW overwrites the cursor from its own state on every AppKit cursor
//  update/enter, so a plain [NSCursor set] or cursor rect would be reverted.
//  Game cursors arrive decoded as RGBA frames (CursorFile.h) and become GLFW
//  cursors here; animated ones are advanced from the window's per-frame tick.
//
#include "YoghourtCursor.h"

#import <AppKit/AppKit.h>
#include <GLFW/glfw3.h>

#include <algorithm>
#include <chrono>
#include <map>
#include <optional>
#include <vector>

#include "CursorFile.h"

//---------------------------------------------------------------------------
// Cursor state
//---------------------------------------------------------------------------
namespace {

struct NativeCursor {
    std::vector<GLFWcursor *> Frames;
    std::vector<size_t> StepFrames;
    std::vector<tjs_uint64> StepEnds;
};

struct CursorHost {
    GLFWwindow *Window = nullptr;
    int Handle = crDefault;
    bool Hidden = false;
    bool TemporarilyHidden = false;
    GLFWcursor *Installed = nullptr;
    GLFWcursor *Transparent = nullptr;
    const NativeCursor *Animation = nullptr;
    std::optional<long long> AnimationStart;
    std::map<int, NativeCursor> Loaded;
    std::map<int, GLFWcursor *> Standard;

    void Install(GLFWcursor *cursor, bool force = false);
    void Apply(bool force = false);
    GLFWcursor *HiddenCursor();
    GLFWcursor *StandardCursor(int handle);
    const NativeCursor *LoadedCursor(int handle);
};

CursorHost Host;

//! Cursor shown when the game hides the pointer.  NSCursor's hide/unhide would
//! also hide the pointer outside the game window and needs balanced calls; a
//! fully transparent cursor only covers our window and survives app switches.
GLFWcursor *CursorHost::HiddenCursor() {
    if(!Transparent) {
        unsigned char pixel[4] = { 0, 0, 0, 0 };
        GLFWimage image = { 1, 1, pixel };
        Transparent = glfwCreateCursor(&image, 0, 0);
    }
    return Transparent;
}

//! Maps a cr* id onto a system cursor.  Returns nullptr for "plain arrow",
//! which is also the fallback for shapes macOS has no counterpart for.
GLFWcursor *CursorHost::StandardCursor(int handle) {
    int shape;
    switch(handle) {
        case crIBeam:
        case crHBeam:
            shape = GLFW_IBEAM_CURSOR;
            break;
        case crCross:
            shape = GLFW_CROSSHAIR_CURSOR;
            break;
        case crHandPoint:
            shape = GLFW_POINTING_HAND_CURSOR;
            break;
        case crSize:
        case crSizeAll:
        case crDrag:
        case crMultiDrag:
            shape = GLFW_RESIZE_ALL_CURSOR;
            break;
        case crSizeNESW:
            shape = GLFW_RESIZE_NESW_CURSOR;
            break;
        case crSizeNS:
        case crVSplit:
            shape = GLFW_RESIZE_NS_CURSOR;
            break;
        case crSizeNWSE:
            shape = GLFW_RESIZE_NWSE_CURSOR;
            break;
        case crSizeWE:
        case crHSplit:
            shape = GLFW_RESIZE_EW_CURSOR;
            break;
        case crNoDrop:
        case crNo:
            shape = GLFW_NOT_ALLOWED_CURSOR;
            break;
        default:
            // crDefault, crArrow, crUpArrow, crHourGlass, crSQLWait,
            // crAppStart and crHelp have no macOS counterpart.
            return nullptr;
    }

    auto [entry, inserted] = Standard.try_emplace(shape, nullptr);
    if(inserted)
        entry->second = glfwCreateStandardCursor(shape);
    return entry->second;
}

const NativeCursor *CursorHost::LoadedCursor(int handle) {
    auto [entry, inserted] = Loaded.try_emplace(handle);
    NativeCursor &native = entry->second;
    if(!inserted)
        return native.Frames.empty() ? nullptr : &native;

    const tTVPCursorResource *resource = TVPCursorFind(handle);
    if(!resource || resource->Steps.empty())
        return nullptr;

    native.Frames.reserve(resource->Frames.size());
    for(const tTVPCursorImage &frame : resource->Frames) {
        GLFWimage image = { frame.Width, frame.Height,
                           const_cast<unsigned char *>(frame.Pixels.data()) };
        GLFWcursor *cursor = glfwCreateCursor(
            &image, std::clamp(resource->HotSpotX, 0, frame.Width - 1),
            std::clamp(resource->HotSpotY, 0, frame.Height - 1));
        if(!cursor) {
            for(GLFWcursor *created : native.Frames)
                glfwDestroyCursor(created);
            native.Frames.clear();
            return nullptr;
        }
        native.Frames.push_back(cursor);
    }

    tjs_uint64 end = 0;
    for(const tTVPCursorStep &step : resource->Steps) {
        end += std::max<tjs_uint64>(step.DurationMS, 1);
        native.StepEnds.push_back(end);
        native.StepFrames.push_back(step.FrameIndex);
    }
    return &native;
}

void CursorHost::Install(GLFWcursor *cursor, bool force) {
    if(force || cursor != Installed) {
        glfwSetCursor(Window, cursor);
        Installed = cursor;
    }
}

void CursorHost::Apply(bool force) {
    Animation = nullptr;
    AnimationStart.reset();
    if(!Window)
        return;

    GLFWcursor *cursor = nullptr;
    if(Hidden || Handle == crNone) {
        cursor = HiddenCursor();
    } else if(Handle >= TVPCursorHandleBase) {
        if(const NativeCursor *native = LoadedCursor(Handle)) {
            cursor = native->Frames[native->StepFrames.front()];
            if(native->Frames.size() > 1)
                Animation = native;
        }
    } else {
        cursor = StandardCursor(Handle);
    }
    Install(cursor, force);
}

} // namespace

//---------------------------------------------------------------------------
// Entry points
//---------------------------------------------------------------------------
extern "C" void YoghourtCursorAttachWindow(void *glfwWindow) {
    auto *window = static_cast<GLFWwindow *>(glfwWindow);
    if(Host.Window == window)
        return;
    Host.Window = window;
    Host.Apply(true);
    if(Host.TemporarilyHidden) {
        [NSCursor setHiddenUntilMouseMoves:NO];
        Host.TemporarilyHidden = false;
    }
}

extern "C" void YoghourtCursorApply(int handle) {
    if(Host.Handle == handle)
        return;
    Host.Handle = handle;
    if(!Host.Hidden)
        Host.Apply();
}

extern "C" void YoghourtCursorSetHidden(int hidden) {
    const bool value = hidden != 0;
    if(Host.Hidden != value) {
        Host.Hidden = value;
        Host.Apply();
    }
    if(Host.TemporarilyHidden) {
        [NSCursor setHiddenUntilMouseMoves:NO];
        Host.TemporarilyHidden = false;
    }
}

extern "C" void YoghourtCursorHideUntilMouseMoves(void) {
    if(!Host.Window)
        return;
    [NSCursor setHiddenUntilMouseMoves:YES];
    Host.TemporarilyHidden = true;
    if(Host.Hidden) {
        Host.Hidden = false;
        Host.Apply();
    }
}

extern "C" void YoghourtCursorTick(void) {
    if(!Host.Animation)
        return;
    using namespace std::chrono;
    const auto now = duration_cast<milliseconds>(
        steady_clock::now().time_since_epoch()).count();
    YoghourtCursorTickAt(now);
}

extern "C" void YoghourtCursorTickAt(long long now) {
    const NativeCursor *animation = Host.Animation;
    if(!animation)
        return;
    if(!Host.AnimationStart)
        Host.AnimationStart = now;
    if(now < *Host.AnimationStart)
        return;

    const auto elapsed = static_cast<tjs_uint64>(now) -
        static_cast<tjs_uint64>(*Host.AnimationStart);
    const auto phase = elapsed % animation->StepEnds.back();
    const auto step = std::upper_bound(animation->StepEnds.begin(),
                                       animation->StepEnds.end(), phase) -
        animation->StepEnds.begin();
    Host.Install(animation->Frames[animation->StepFrames[step]]);
}
