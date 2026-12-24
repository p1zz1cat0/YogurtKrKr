#pragma once

#include "tjs.h"

class tTJSNI_BaseLayer;

namespace motion {

    class SeparateLayerAdaptor;

    // Ensure and size the private host Layer for SeparateLayerAdaptor.
    iTJSDispatch2 *ensurePrivateMotionGLL(SeparateLayerAdaptor &sla,
                                          const tTJSVariant &ownerVariant,
                                          const tTJSVariant &targetLayerVariant,
                                          iTJSDispatch2 *targetLayerObject,
                                          int canvasWidth, int canvasHeight);

    // Resolve the native Layer instance from a PrivateMotionGLL dispatch object.
    tTJSNI_BaseLayer *resolvePrivateMotionGLLNative(iTJSDispatch2 *object);

} // namespace motion
