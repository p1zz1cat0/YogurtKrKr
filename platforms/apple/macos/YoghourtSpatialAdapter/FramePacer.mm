#include "FramePacer.h"

#import <QuartzCore/QuartzCore.h>

#include <algorithm>
#include <chrono>

@interface YoghourtVSyncTarget : NSObject {
@public
    yoghourt_spatial_adapter::VSyncClock *_clock;
}
- (void)onVSync:(CADisplayLink *)link;
@end

@implementation YoghourtVSyncTarget
- (void)onVSync:(CADisplayLink *)link {
    {
        std::lock_guard<std::mutex> lock(_clock->mutex);
        ++_clock->count;
        const double period = link.targetTimestamp - link.timestamp;
        if (period > 0.0) _clock->period = period;
    }
    _clock->changed.notify_one();
}
@end

namespace yoghourt_spatial_adapter {

void FramePacer::setLimit(int fps) { limit_ = std::max(fps, 0); }

// The main thread runs the cocos loop and does not run its run loop, so the
// link runs on its own thread. The thread stops when the link is invalidated.
void FramePacer::followWindow(NSWindow *window) {
    if (link_ && window_ == window) return;
    [link_ invalidate];
    YoghourtVSyncTarget *target = [YoghourtVSyncTarget new];
    target->_clock = &clock_;
    CADisplayLink *link = [window displayLinkWithTarget:target selector:@selector(onVSync:)];
    link_ = link;
    window_ = window;
    NSThread *thread = [[NSThread alloc] initWithBlock:^{
        [link addToRunLoop:NSRunLoop.currentRunLoop forMode:NSDefaultRunLoopMode];
        [NSRunLoop.currentRunLoop run];
    }];
    thread.name = @"Yoghourt VSync";
    thread.qualityOfService = NSQualityOfServiceUserInteractive;
    [thread start];
}

void FramePacer::waitForFrameStart(NSWindow *window) {
    followWindow(window);
    // The link stops while the window is hidden or the display sleeps.
    // Then present at a low rate instead of a stop.
    constexpr auto kLinkTimeout = std::chrono::milliseconds(50);
    {
        std::unique_lock<std::mutex> lock(clock_.mutex);
        for (;;) {
            if (!clock_.changed.wait_for(lock, kLinkTimeout, [this] { return clock_.count != seen_; }))
                break;
            seen_ = clock_.count;
            // A limit below the refresh rate skips vsyncs. Half a period of
            // tolerance puts each frame start on the nearest vsync.
            if (CACurrentMediaTime() >= next_ - clock_.period / 2) break;
        }
    }
    // Keep the long-term rate at the limit. After a slow frame, start again
    // from now and do not present a burst.
    next_ = std::max(next_ + 1.0 / limit_, CACurrentMediaTime());
}

void FramePacer::stop() {
    [link_ invalidate];
    link_ = nil;
    window_ = nil;
}

} // namespace yoghourt_spatial_adapter
