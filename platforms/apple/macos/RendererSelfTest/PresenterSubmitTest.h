#pragma once

#import <AppKit/AppKit.h>
#import <Metal/Metal.h>

// The presenter accepts a frame before the engine GPU work completes, and
// reports the completion later. Tests each scaler.
bool RunPresenterSubmitTest(NSView *view, id<MTLDevice> device);
