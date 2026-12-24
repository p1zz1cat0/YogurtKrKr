#pragma once

#import <AppKit/AppKit.h>
#import <QuartzCore/CADisplayLink.h>

#include <condition_variable>
#include <cstdint>
#include <mutex>

namespace yoghourt_spatial_adapter {

// Written by the display link thread, read by the game thread.
struct VSyncClock {
    std::mutex mutex;
    std::condition_variable changed;
    uint64_t count = 0;
    double period = 1.0 / 60.0;
};

// Starts game frames on the vsync of the game window.
class FramePacer {
public:
    // At most fps frames a second. Zero disables pacing.
    void setLimit(int fps);
    bool enabled() const { return limit_ > 0; }

    // Blocks until a vsync that is newer than the previous frame start.
    void waitForFrameStart(NSWindow *window);

    void stop();

private:
    void followWindow(NSWindow *window);

    VSyncClock clock_;
    CADisplayLink *link_ = nil;
    __weak NSWindow *window_ = nil;
    int limit_ = 0;
    uint64_t seen_ = 0;
    double next_ = 0.0;
};

} // namespace yoghourt_spatial_adapter
