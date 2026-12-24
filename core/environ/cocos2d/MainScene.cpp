#include "MainScene.h"

#include <cstdlib>
#include <filesystem>
#include "ConsoleWindow.h"

#include <cocos2d.h>
#include <cocos-ext.h>
#include "platform/desktop/CCGLViewImpl-desktop.h"

#include "tjsCommHead.h"
#include "StorageIntf.h"
#include "WindowImpl.h"
#include "CursorFile.h"
#include "LayerBitmapImpl.h"
#include "TickCount.h"
#include "UtilStreams.h"
#include "vkdefine.h"
#include "ConfigManager/IndividualConfigManager.h"
#include "Platform.h"
#include "Application.h"
#include "ScriptMgnIntf.h"
#include "impl/TVPWindow.h"
#include "RenderManager.h"

#include "CCKeyCodeConv.h"
#include "RenderUtils.h"
#if CC_TARGET_PLATFORM == CC_PLATFORM_MAC
#include "YoghourtSpatialAdapter.h"
#endif

USING_NS_CC;

enum SCENE_ORDER {
    GAME_SCENE_ORDER,
    GAME_CONSOLE_ORDER,
    GAME_CURSOR_ORDER,
    GAME_STATS_ORDER,
};

static float _mouseCursorScale;
static cocos2d::Vec2 _mouseTouchPoint, _mouseBeginPoint;
static std::set<cocos2d::Touch *> _mouseTouches;
static bool _mouseMoved, _mouseClickedDown;

static tjs_uint16 _keymap[0x200];
static cocos2d::Label *_fpsLabel = nullptr;

static TVPMainScene *_instance = nullptr;

TVPMainScene *TVPMainScene::GetInstance() { return _instance; }

TVPMainScene *TVPMainScene::CreateInstance() {
    _instance = create();
    return _instance;
}

void TVPMainScene::initialize() {
    auto glview = cocos2d::Director::getInstance()->getOpenGLView();
    cocos2d::Size screenSize = glview->getFrameSize();
    cocos2d::Size designSize = glview->getDesignResolutionSize();
    designSize.width = designSize.height * screenSize.width / screenSize.height;
    initWithSize(designSize);
    addChild(LayerColor::create(Color4B::BLACK, designSize.width,
                                designSize.height));
    GameNode = cocos2d::Node::create();
    GameNode->setContentSize(designSize);
    GameNode->setAnchorPoint(Vec2(0, 0));
    addChild(GameNode, GAME_SCENE_ORDER);

    EventListenerKeyboard *keylistener = EventListenerKeyboard::create();
    keylistener->onKeyPressed = CC_CALLBACK_2(TVPMainScene::onKeyPressed, this);
    keylistener->onKeyReleased =
        CC_CALLBACK_2(TVPMainScene::onKeyReleased, this);
    _eventDispatcher->addEventListenerWithFixedPriority(keylistener, 1);

    auto *touchListener = EventListenerTouchOneByOne::create();
    touchListener->onTouchBegan =
        CC_CALLBACK_2(TVPMainScene::onTouchBegan, this);
    touchListener->onTouchMoved =
        CC_CALLBACK_2(TVPMainScene::onTouchMoved, this);
    touchListener->onTouchEnded =
        CC_CALLBACK_2(TVPMainScene::onTouchEnded, this);
    touchListener->onTouchCancelled =
        CC_CALLBACK_2(TVPMainScene::onTouchCancelled, this);

    _eventDispatcher->addEventListenerWithSceneGraphPriority(touchListener,
                                                             this);

    EventListenerController *ctrllistener = EventListenerController::create();
    ctrllistener->onAxisEvent = CC_CALLBACK_3(TVPMainScene::onAxisEvent, this);
    ctrllistener->onKeyDown = CC_CALLBACK_3(TVPMainScene::onPadKeyDown, this);
    ctrllistener->onKeyUp = CC_CALLBACK_3(TVPMainScene::onPadKeyUp, this);
    ctrllistener->onKeyRepeat =
        CC_CALLBACK_3(TVPMainScene::onPadKeyRepeat, this);
    _eventDispatcher->addEventListenerWithSceneGraphPriority(ctrllistener,
                                                             this);
    cocos2d::Controller::startDiscoveryController(); // for win32 &
                                                     // iOS

    // initialize() derives the design width from the screen aspect ratio so
    // the viewport always covers the whole window, leaving RecalcPaintBox's
    // game-aspect letterbox as the only one. It runs once, so after a resize
    // GameNode kept the launch-time aspect and the viewport picked up a
    // centering offset that the MetalFX presenter does not have -- the
    // pointer then lands left of what is drawn. Redo that math on resize.
    _eventDispatcher->addCustomEventListener(
        cocos2d::GLViewImpl::EVENT_WINDOW_RESIZED,
        [this](cocos2d::EventCustom *) { relayoutForWindowSize(); });
}

void TVPMainScene::relayoutForWindowSize() {
    auto *glview = cocos2d::Director::getInstance()->getOpenGLView();
    if(!glview)
        return;
    const cocos2d::Size screenSize = glview->getFrameSize();
    if(screenSize.width <= 0 || screenSize.height <= 0)
        return;

    cocos2d::Size designSize = glview->getDesignResolutionSize();
    if(designSize.height <= 0)
        return;
    designSize.width =
        designSize.height * screenSize.width / screenSize.height;
    if(designSize.width <= 0)
        return;

    glview->setDesignResolutionSize(designSize.width, designSize.height,
                                    glview->getResolutionPolicy());
    cocos2d::Director::getInstance()->setViewport();

    setContentSize(designSize);
    if(!GameNode)
        return;
    GameNode->setContentSize(designSize);
    // Window layers keep their own contentSize (the game's resolution); only
    // the view they are letterboxed into follows the window.
    for(auto *child : GameNode->getChildren()) {
        if(auto *layer = dynamic_cast<TVPWindowLayer *>(child)) {
            layer->setViewSize(designSize);
            layer->RecalcPaintBox();
        }
    }
}

TVPMainScene *TVPMainScene::create() {
    TVPMainScene *ret = new TVPMainScene;
    ret->initialize();
    ret->autorelease();

    TVPWindowLayer::_touchMoveThresholdSq = cocos2d::Device::getDPI() / 10.0f;
    TVPWindowLayer::_touchMoveThresholdSq *=
        TVPWindowLayer::_touchMoveThresholdSq;
    return ret;
}

bool TVPMainScene::startupFrom(const std::string &path) {
    // startup from dir
    if(!TVPCheckStartupPath(path)) {
        return false;
    }

    IndividualConfigManager *pGlobalCfgMgr =
        IndividualConfigManager::GetInstance();
    pGlobalCfgMgr->UsePreferenceAt(
        std::filesystem::path(path).parent_path().string());

    if(GlobalConfigManager::GetInstance()->GetValue<bool>("keep_screen_alive",
                                                          true)) {
        Device::setKeepScreenOn(true);
    }

    for(int i = 0; i < std::size(_keymap); ++i) {
        _keymap[i] = i;
    }

    const auto &keymap = pGlobalCfgMgr->GetKeyMap();
    for(const auto &it : keymap) {
        if(!it.second)
            continue;
        _keymap[it.first] = _keymap[it.second];
    }
    scheduleOnce([this, path](float delay) { doStartup(delay, path); }, 0,
                 "startup");

    return true;
}

void TVPMainScene::doStartup(float dt, std::string path) {
    unschedule("startup");
    IndividualConfigManager *pGlobalCfgMgr =
        IndividualConfigManager::GetInstance();
    TVPWindowLayer::_consoleWin = TVPConsoleWindow::create(24, nullptr);

    auto glview = cocos2d::Director::getInstance()->getOpenGLView();
    cocos2d::Size screenSize = glview->getFrameSize();
    float scale = screenSize.height / getContentSize().height;
    TVPWindowLayer::_consoleWin->setScale(1 / scale);
    TVPWindowLayer::_consoleWin->setContentSize(getContentSize() * scale);
    GameNode->addChild(TVPWindowLayer::_consoleWin, GAME_CONSOLE_ORDER);
    ::Application->StartApplication(path);
    // update one frame
    update(0);
    //_ResotreGLStatues(); // already in update()
    if(TVPWindowLayer::_consoleWin) {
        TVPWindowLayer::_consoleWin->removeFromParent();
        TVPWindowLayer::_consoleWin = nullptr;
        scheduleUpdate();

        cocos2d::Director::getInstance()->purgeCachedData();
    }

    TVPWindowLayer *pWin = TVPWindowLayer::_lastWindowLayer;
    while(pWin) {
        pWin->setVisible(true);
        pWin = pWin->_prevWindow;
    }

    bool showFps = pGlobalCfgMgr->GetValue<bool>("showfps", false);
#if CC_TARGET_PLATFORM == CC_PLATFORM_MAC
    // Android-oriented port packages sometimes ship with showfps enabled in
    // their global configuration.  That debug overlay then obscures the
    // native macOS game window even though the user never requested it.
    // Keep an explicit escape hatch for runtime diagnostics.
    const char *showFpsOverride = std::getenv("YOGHOURT_KRKR_SHOW_FPS");
    showFps =
        showFpsOverride != nullptr &&
        (showFpsOverride[0] == '1' || showFpsOverride[0] == 'y' ||
         showFpsOverride[0] == 'Y' || showFpsOverride[0] == 't' ||
         showFpsOverride[0] == 'T');
#endif
    if(showFps) {
        _fpsLabel =
            cocos2d::Label::createWithTTF("", "NotoSansCJK-Regular.ttc", 16);
        _fpsLabel->setAnchorPoint(Vec2(0, 1));
        _fpsLabel->setPosition(Vec2(0, GameNode->getContentSize().height));
        _fpsLabel->setColor(Color3B::WHITE);
        _fpsLabel->enableOutline(Color4B::BLACK, 1);
        GameNode->addChild(_fpsLabel, GAME_STATS_ORDER);
    }
    int fps = pGlobalCfgMgr->GetValue<int>("fps_limit", 60);
#if CC_TARGET_PLATFORM == CC_PLATFORM_MAC
    // The window vsync paces the frames. The cocos loop sleeps on a 16 ms
    // integer timer, which runs ahead of a 60 Hz display, so turn it off.
    YoghourtKrKrSetFrameLimit(fps);
    cocos2d::Director::getInstance()->setAnimationInterval(0.0f);
#else
    cocos2d::Director::getInstance()->setAnimationInterval(1.0f / fps);
#endif
}

extern ttstr TVPGetErrorDialogTitle();

void TVPOnError();

tjs_uint TVPGetGraphicCacheTotalBytes();

void TVPMainScene::update(float delta) {
    ::Application->Run();
    //	if (TVPWindowLayer::_currentWindowLayer)
    // TVPWindowLayer::_currentWindowLayer->UpdateOverlay();
    iTVPTexture2D::RecycleProcess();
    //_ResotreGLStatues();
    if(_postUpdate)
        _postUpdate();
    if(_fpsLabel) {
        unsigned int drawCount;
        uint64_t vmemsize;
        TVPGetRenderManager()->GetRenderStat(drawCount, vmemsize);
        static timeval _lastUpdate;
        // static int _lastUpdateReq = gettimeofday(&_lastUpdate,
        // nullptr);
        struct timeval now;
        gettimeofday(&now, nullptr);
        float _deltaTime = (now.tv_sec - _lastUpdate.tv_sec) +
            (now.tv_usec - _lastUpdate.tv_usec) / 1000000.0f;
        _lastUpdate = now;

        static float prevDeltaTime = 0.016f; // 60FPS
        static const float FPS_FILTER = 0.10f;
        static float _accumDt = 0;
        static unsigned int prevDrawCount = 0;
        _accumDt += _deltaTime;
        float dt = _deltaTime * FPS_FILTER + (1 - FPS_FILTER) * prevDeltaTime;
        prevDeltaTime = dt;
        if(drawCount > prevDrawCount)
            prevDrawCount = drawCount;

        char buffer[30];
        if(_accumDt > 0.1f) {
            sprintf(buffer, "%.1f (%d draws)", 1 / dt, drawCount);
            _fpsLabel->setString(buffer);
            // #ifdef _MSC_VER
            std::string msg = buffer;
            msg += "\n";
            // sprintf(buffer, "%.2f MB",
            // TVPGetGraphicCacheTotalBytes() / (float)(1024 * 1024));
            vmemsize >>= 10;
            sprintf(buffer, "%d MB(%.2f MB) %d MB\n", TVPGetSelfUsedMemory(),
                    (float)vmemsize / 1024.f, TVPGetSystemFreeMemory());
            msg += buffer;
            _fpsLabel->setString(msg);
            // #endif
            _accumDt = 0;
            prevDrawCount = 0;
        }
    }
}

void TVPMainScene::addLayer(TVPWindowLayer *lay) {
    GameNode->addChild(lay, GAME_SCENE_ORDER);
    lay->setViewSize(GameNode->getContentSize());
    lay->setContentSize(lay->getViewSize());
}

void TVPMainScene::onKeyPressed(EventKeyboard::KeyCode keyCode, Event *event) {
    switch(keyCode) {
        case EventKeyboard::KeyCode::KEY_BACK:
            keyCode = EventKeyboard::KeyCode::KEY_ESCAPE;
            break;
#ifdef _DEBUG
        case EventKeyboard::KeyCode::KEY_F12:
            if(TVPGetCurrentShiftKeyState() & ssShift) {
                std::vector<ttstr> btns({ "OK", "Cancel" });
                ttstr text;
                tTJSVariant result;
                if(TVPShowSimpleInputBox(text, "console command", "", btns) ==
                   0) {
                    try {
                        TVPExecuteExpression(text, &result);
                    } catch(...) {
                        ;
                    }
                }
                result = text;
            }
            break;
#endif
        default:
            break;
    }
    unsigned int code = TVPConvertKeyCodeToVKCode(keyCode);
    if(!code || code >= 0x200)
        return;
    code = _keymap[code];

    TVPWindowLayer::_scancode[code] = 0x11;
    if(TVPWindowLayer::_currentWindowLayer) {
        TVPWindowLayer::_currentWindowLayer->InternalKeyDown(
            code, TVPGetCurrentShiftKeyState());
    }
}

void TVPMainScene::onKeyReleased(EventKeyboard::KeyCode keyCode, Event *event) {
    if(keyCode == EventKeyboard::KeyCode::KEY_BACK)
        keyCode = EventKeyboard::KeyCode::KEY_ESCAPE;
    if(keyCode == EventKeyboard::KeyCode::KEY_PLAY) { // auto play
        iTJSDispatch2 *global = TVPGetScriptDispatch();
        tTJSVariant var;
        if(global->PropGet(0, TJS_W("kag"), nullptr, &var, global) ==
               TJS_S_OK &&
           var.Type() == tvtObject) {
            iTJSDispatch2 *kag = var.AsObjectNoAddRef();
            if(kag->PropGet(0, TJS_W("autoMode"), nullptr, &var, kag) ==
               TJS_S_OK) {
                if(var.operator bool()) {
                    if(kag->PropGet(0, TJS_W("cancelAutoMode"), nullptr, &var,
                                    kag) == TJS_S_OK &&
                       var.Type() == tvtObject) {
                        iTJSDispatch2 *fn = var.AsObjectNoAddRef();
                        if(fn->IsInstanceOf(0, 0, 0, TJS_W("Function"), fn)) {
                            tTJSVariant *args = nullptr;
                            fn->FuncCall(0, nullptr, nullptr, nullptr, 0, &args,
                                         kag);
                            return;
                        }
                    }
                } else {
                    if(kag->PropGet(0, TJS_W("enterAutoMode"), nullptr, &var,
                                    kag) == TJS_S_OK &&
                       var.Type() == tvtObject) {
                        iTJSDispatch2 *fn = var.AsObjectNoAddRef();
                        if(fn->IsInstanceOf(0, 0, 0, TJS_W("Function"), fn)) {
                            tTJSVariant *args = nullptr;
                            fn->FuncCall(0, nullptr, nullptr, nullptr, 0, &args,
                                         kag);
                            return;
                        }
                    }
                }
            }
        }
        global->Release();
    }
    unsigned int code = TVPConvertKeyCodeToVKCode(keyCode);
    if(!code || code >= 0x200)
        return;
    code = _keymap[code];
    bool isPressed = TVPWindowLayer::_scancode[code] & 1;
    TVPWindowLayer::_scancode[code] &= 0x10;
    if(isPressed && TVPWindowLayer::TVPWindowLayer::_currentWindowLayer) {
        TVPWindowLayer::TVPWindowLayer::_currentWindowLayer->OnKeyUp(
            code, TVPGetCurrentShiftKeyState());
    }
}

void TVPMainScene::toggleVirtualMouseCursor() {
    showVirtualMouseCursor(
        !TVPWindowLayer::TVPWindowLayer::_mouseCursor ||
        !TVPWindowLayer::TVPWindowLayer::_mouseCursor->isVisible());
}

//! 把解码好的光标帧做成虚拟指针用的精灵：热点当锚点，按屏幕 DPI 缩放。
static Sprite *TVPCreateCursorSprite(const tTVPCursorImage &image, int hotSpotX,
                                     int hotSpotY) {
    cocos2d::Image *surface = new cocos2d::Image;
    // kFmtRawData 只支持 RGBA8888，正好是解码器给出的通道顺序。
    surface->initWithRawData(image.Pixels.data(), image.Pixels.size(),
                             image.Width, image.Height, 8, false);
    Texture2D *tex = new Texture2D();
    tex->initWithImage(surface);
    surface->release();

    Sprite *sprite = Sprite::create();
    sprite->setTexture(tex);
    sprite->setTextureRect(cocos2d::Rect(0, 0, image.Width, image.Height));
    sprite->setAnchorPoint(Vec2((float)hotSpotX / image.Width,
                                1.f - (float)hotSpotY / image.Height));
    sprite->setScale(sqrtf(Device::getDPI() / 150.f));
    return sprite;
}

Sprite *TVPCreateCUR() {
    std::string fullPath =
        FileUtils::getInstance()->fullPathForFilename("default.cur");
    Data buf = FileUtils::getInstance()->getDataFromFile(fullPath);

    tTVPCursorResource resource;
    if(!TVPDecodeCursorFile(buf.getBytes(), buf.getSize(), resource))
        return nullptr;
    const auto &frame = resource.Frames[resource.Steps.front().FrameIndex];
    return TVPCreateCursorSprite(frame, resource.HotSpotX, resource.HotSpotY);
}

void TVPMainScene::showVirtualMouseCursor(bool bVisible) {
    if(!bVisible) {
        if(TVPWindowLayer::TVPWindowLayer::_mouseCursor)
            TVPWindowLayer::TVPWindowLayer::_mouseCursor->setVisible(false);
        TVPWindowLayer::_virutalMouseMode = bVisible;
        return;
    }
    if(!TVPWindowLayer::TVPWindowLayer::_mouseCursor) {
        TVPWindowLayer::TVPWindowLayer::_mouseCursor = TVPCreateCUR();
        if(!TVPWindowLayer::TVPWindowLayer::_mouseCursor)
            return;

        _mouseCursorScale =
            TVPWindowLayer::TVPWindowLayer::_mouseCursor->getScale() *
            convertCursorScale(
                IndividualConfigManager::GetInstance()->GetValue<float>(
                    "vcursor_scale", 0.5f));
        TVPWindowLayer::TVPWindowLayer::_mouseCursor->setScale(
            _mouseCursorScale);
        GameNode->addChild(TVPWindowLayer::TVPWindowLayer::_mouseCursor,
                           GAME_CURSOR_ORDER);
        TVPWindowLayer::TVPWindowLayer::_mouseCursor->setPosition(
            GameNode->getContentSize() / 2);
    }
    TVPWindowLayer::TVPWindowLayer::_mouseCursor->setVisible(true);
    TVPWindowLayer::_virutalMouseMode = bVisible;
}

bool TVPMainScene::isVirtualMouseMode() const {
    return TVPWindowLayer::TVPWindowLayer::_mouseCursor &&
        TVPWindowLayer::TVPWindowLayer::_mouseCursor->isVisible();
}

bool TVPMainScene::onTouchBegan(cocos2d::Touch *touch, cocos2d::Event *event) {
    if(!TVPWindowLayer::_currentWindowLayer)
        return false;
    if(!TVPWindowLayer::_virutalMouseMode)
        return TVPWindowLayer::_currentWindowLayer->onTouchBegan(touch, event);
    _mouseTouches.insert(touch);
    switch(_mouseTouches.size()) {
        case 1:
            _mouseTouchPoint =
                GameNode->convertToNodeSpace(touch->getLocation());
            _mouseBeginPoint = TVPWindowLayer::_mouseCursor->getPosition();
            TVPWindowLayer::_touchBeginTick = TVPGetRoughTickCount32();
            _mouseMoved = false;
            _mouseClickedDown = false;
            _mouseBtn = ::mbLeft;
            TVPWindowLayer::_mouseCursor->stopAllActions();
            TVPWindowLayer::_mouseCursor->setOpacity(255);
            TVPWindowLayer::_mouseCursor->setScale(_mouseCursorScale);
            TVPWindowLayer::_mouseCursor->runAction(
                Sequence::createWithTwoActions(
                    DelayTime::create(1), CallFuncN::create([this](Node *p) {
                        p->setScale(_mouseCursorScale * 0.8f);
                        TVPWindowLayer::TVPWindowLayer::_currentWindowLayer
                            ->onMouseMove(GameNode->convertToWorldSpace(
                                _mouseBeginPoint));
                        TVPWindowLayer::_currentWindowLayer->onMouseDown(
                            GameNode->convertToWorldSpace(_mouseBeginPoint));
                        _mouseClickedDown = true;
                        _mouseMoved = true;
                    })));
            break;
        case 2:
            _mouseBtn = ::mbRight;
            _mouseTouchPoint =
                (_mouseTouchPoint +
                 GameNode->convertToNodeSpace(touch->getLocation())) /
                2;
            break;
        default:
            break;
    }
    return true;
}

void TVPMainScene::onTouchMoved(cocos2d::Touch *touch,
                                cocos2d::Event *event) const {
    if(!TVPWindowLayer::_currentWindowLayer)
        return;
    if(!TVPWindowLayer::_virutalMouseMode)
        return TVPWindowLayer::_currentWindowLayer->onTouchMoved(touch, event);
    if(_mouseTouches.size()) {
        Vec2 pt, newpt;
        if(_mouseTouches.size() == 1) {
            pt = touch->getLocation();
        } else if(_mouseTouches.size() == 2) {
            auto it = _mouseTouches.begin();
            pt = (*it)->getLocation();
            pt = (pt + (*++it)->getLocation()) / 2;
        }
        Vec2 moveDistance, newPoint;
        newPoint = GameNode->convertToNodeSpace(pt);
        moveDistance = newPoint - _mouseTouchPoint;
        pt = _mouseBeginPoint + moveDistance;
        cocos2d::Size size = GameNode->getContentSize();
        newpt = pt;
        if(pt.x < 0)
            newpt.x = 0;
        else if(pt.x > size.width)
            newpt.x = size.width;
        if(pt.y < 0)
            newpt.y = 0;
        else if(pt.y > size.height)
            newpt.y = size.height;
        _mouseBeginPoint += newpt - pt;
        TVPWindowLayer::_mouseCursor->setPosition(newpt);
        TVPWindowLayer::_currentWindowLayer->onMouseMove(
            GameNode->convertToWorldSpace(newpt));
        if(!_mouseMoved) {
            if(TVPGetRoughTickCount32() - TVPWindowLayer::_touchBeginTick >
               1000) {
                TVPWindowLayer::_currentWindowLayer->onMouseDown(
                    GameNode->convertToWorldSpace(newpt));
                _mouseClickedDown = true;
                _mouseMoved = true;
            } else if(moveDistance.getLengthSq() >
                      TVPWindowLayer::_touchMoveThresholdSq) {
                TVPWindowLayer::_mouseCursor->stopAllActions();
                _mouseMoved = true;
            }
        }
    }
}

void TVPMainScene::onTouchEnded(cocos2d::Touch *touch,
                                cocos2d::Event *event) const {
    if(!TVPWindowLayer::_currentWindowLayer)
        return;
    if(!TVPWindowLayer::_virutalMouseMode)
        return TVPWindowLayer::_currentWindowLayer->onTouchEnded(touch, event);
    if(_mouseTouches.size() == 1) {
        Vec2 pt = TVPWindowLayer::_mouseCursor->getPosition();
        if(!_mouseClickedDown &&
           TVPGetRoughTickCount32() - TVPWindowLayer::_touchBeginTick < 150) {
            TVPWindowLayer::_currentWindowLayer->onMouseClick(
                GameNode->convertToWorldSpace(pt));
        } else if(_mouseClickedDown) {
            TVPWindowLayer::_currentWindowLayer->onMouseUp(
                GameNode->convertToWorldSpace(pt));
        }
    }
    _mouseTouches.erase(touch);
    if(_mouseTouches.size() == 0) {
        _mouseMoved = false;
        _mouseClickedDown = false;
        TVPWindowLayer::_refadeMouseCursor();
        TVPWindowLayer::_mouseCursor->setScale(_mouseCursorScale);
        TVPWindowLayer::_mouseCursor->stopAllActions();
    }
}

void TVPMainScene::onTouchCancelled(cocos2d::Touch *touch,
                                    cocos2d::Event *event) {
    if(!TVPWindowLayer::_currentWindowLayer)
        return;
    if(!TVPWindowLayer::_virutalMouseMode)
        return TVPWindowLayer::_currentWindowLayer->onTouchCancelled(touch,
                                                                     event);
    _mouseTouches.erase(touch);
    _mouseMoved = false;
    TVPWindowLayer::_refadeMouseCursor();
}

bool TVPMainScene::attachWithIME() {
    bool ret = IMEDelegate::attachWithIME();
    if(ret) {
        // open keyboard
        auto pGlView = Director::getInstance()->getOpenGLView();
        if(pGlView) {
#if (CC_TARGET_PLATFORM != CC_PLATFORM_WP8 &&                                  \
     CC_TARGET_PLATFORM != CC_PLATFORM_WINRT)
            pGlView->setIMEKeyboardState(true);
#else
            pGlView->setIMEKeyboardState(true, "");
#endif
        }
    }
    return ret;
}

bool TVPMainScene::detachWithIME() {
    bool ret = IMEDelegate::detachWithIME();
    if(ret) {
        // close keyboard
        auto glView = Director::getInstance()->getOpenGLView();
        if(glView) {
#if (CC_TARGET_PLATFORM != CC_PLATFORM_WP8 &&                                  \
     CC_TARGET_PLATFORM != CC_PLATFORM_WINRT)
            glView->setIMEKeyboardState(false);
#else
            glView->setIMEKeyboardState(false, "");
#endif
        }
    }
    return ret;
}

bool TVPMainScene::canAttachWithIME() { return true; }

bool TVPMainScene::canDetachWithIME() { return true; }

void TVPMainScene::deleteBackward() {
#ifndef _WIN32
    if(TVPWindowLayer::_currentWindowLayer) {
        TVPWindowLayer::_currentWindowLayer->InternalKeyDown(
            VK_BACK, TVPGetCurrentShiftKeyState());
        TVPWindowLayer::_currentWindowLayer->OnKeyUp(
            VK_BACK, TVPGetCurrentShiftKeyState());
    }
#endif
}

void TVPMainScene::insertText(const char *text, size_t len) {
    std::string utf8(text, len);
    onTextInput(utf8);
}

void TVPMainScene::onCharInput(int keyCode) {
    TVPWindowLayer::_currentWindowLayer->OnKeyPress((tjs_char)keyCode, 0, false,
                                                    false);
}

void TVPMainScene::onTextInput(const std::string &text) {
    std::u16string buf;
    if(StringUtils::UTF8ToUTF16(text, buf)) {
        for(int i = 0; i < buf.size(); ++i) {
            TVPWindowLayer::_currentWindowLayer->OnKeyPress(buf[i], 0, false,
                                                            false);
        }
    }
}

void TVPMainScene::onAxisEvent(cocos2d::Controller *ctrl, int keyCode,
                               cocos2d::Event *e) {
    if(!TVPWindowLayer::_currentWindowLayer ||
       !TVPWindowLayer::_currentWindowLayer->PrimaryLayerArea)
        return;
    if(!TVPWindowLayer::_virutalMouseMode)
        return;
    const float threashold = 0.1f;
    const cocos2d::Controller::KeyStatus &keyStatus =
        ctrl->getKeyStatus(keyCode);
    //	CCLOG("Axis KeyCode:%d Axis Value:%f", keyCode,
    // keyStatus.value);
    if(std::abs(keyStatus.value) < threashold) {
        return;
    }
    float offv = keyStatus.value;
    if(offv > 0)
        offv = (offv - threashold) / (1 - threashold);
    else
        offv = (offv + threashold) / (1 - threashold);
    Vec2 pt = Vec2(TVPWindowLayer::_currentWindowLayer->_LastMouseX,
                   TVPWindowLayer::_currentWindowLayer->_LastMouseY);
    float *pValue = nullptr;
    switch(keyCode) {
        case cocos2d::Controller::JOYSTICK_LEFT_X:
            pValue = &pt.x;
            break;
        case cocos2d::Controller::JOYSTICK_LEFT_Y:
            pValue = &pt.y;
            break;
        default:
            return;
    }
    *pValue += offv * 16;
    pt = TVPWindowLayer::_currentWindowLayer->PrimaryLayerArea
             ->convertToWorldSpace(pt);
    pt = GameNode->convertToNodeSpace(pt);
    Vec2 newpt = pt;
    cocos2d::Size size = GameNode->getContentSize();
    if(pt.x < 0)
        newpt.x = 0;
    else if(pt.x > size.width)
        newpt.x = size.width;
    if(pt.y < 0)
        newpt.y = 0;
    else if(pt.y > size.height)
        newpt.y = size.height;
    TVPWindowLayer::_mouseCursor->setPosition(newpt);
    TVPWindowLayer::_currentWindowLayer->onMouseMove(
        GameNode->convertToWorldSpace(newpt));
}

void TVPMainScene::onPadKeyDown(cocos2d::Controller *ctrl, int keyCode,
                                cocos2d::Event *e) {
    unsigned int code = TVPConvertPadKeyCodeToVKCode(keyCode);
    if(!code || code >= 0x200)
        return;
    code = _keymap[code];
    TVPWindowLayer::_scancode[code] = 0x11;
    if(TVPWindowLayer::_currentWindowLayer) {
        TVPWindowLayer::_currentWindowLayer->InternalKeyDown(
            code, TVPGetCurrentShiftKeyState());
    }
}

void TVPMainScene::onPadKeyUp(cocos2d::Controller *ctrl, int keyCode,
                              cocos2d::Event *e) {
    unsigned int code = TVPConvertPadKeyCodeToVKCode(keyCode);
    if(!code || code >= 0x200)
        return;
    code = _keymap[code];
    bool isPressed = TVPWindowLayer::_scancode[code] & 1;
    TVPWindowLayer::_scancode[code] &= 0x10;
    if(isPressed && TVPWindowLayer::_currentWindowLayer) {
        TVPWindowLayer::_currentWindowLayer->OnKeyUp(
            code, TVPGetCurrentShiftKeyState());
    }
}

void TVPMainScene::onPadKeyRepeat(cocos2d::Controller *ctrl, int code,
                                  cocos2d::Event *e) {}

float TVPMainScene::convertCursorScale(float val /*0 ~ 1*/) {
    if(val <= 0.5f) {
        return 0.25f + (val * 2) * 0.75f;
    } else {
        return 1.f + (val - 0.5f) * 2.f;
    }
}

iWindowLayer *TVPCreateAndAddWindow(tTJSNI_Window *w) {
    TVPWindowLayer *ret = TVPWindowLayer::create(w);
    TVPMainScene::GetInstance()->addLayer(ret);
    if(TVPWindowLayer::TVPWindowLayer::_consoleWin)
        ret->setVisible(false);
    return ret;
}

void TVPRemoveWindowLayer(iWindowLayer *lay) {
    static_cast<TVPWindowLayer *>(lay)->removeFromParent();
}

void TVPConsoleLog(const ttstr &l, bool important) {
    static bool TVPLoggingToConsole =
        IndividualConfigManager::GetInstance()->GetValue<bool>("outputlog",
                                                               true);
    if(!TVPLoggingToConsole)
        return;
    if(TVPWindowLayer::TVPWindowLayer::_consoleWin) {
        TVPWindowLayer::TVPWindowLayer::_consoleWin->addLine(
            l, important ? Color3B::YELLOW : Color3B::GRAY);
        TVPDrawSceneOnce(100); // force update in 10fps
    }
    spdlog::get("tjs2")->info("{}", l.AsStdString());
}

namespace TJS {
    void TVPConsoleLog(const ttstr &str) {
        spdlog::get("tjs2")->info("{}", str.AsStdString());
    }

    template <typename... Args>
    void TVPConsoleLog(spdlog::format_string_t<Args...> fmt, Args &&...args) {
        spdlog::get("tjs2")->info(fmt, std::forward<Args>(args)...);
    }
} // namespace TJS

bool TVPGetScreenSize(tjs_int idx, tjs_int &w, tjs_int &h) {
    if(idx != 0)
        return false;
    const cocos2d::Size &size =
        cocos2d::Director::getInstance()->getOpenGLView()->getFrameSize();
    // w = size.height; h = size.width;
    w = 2048;
    h = w * (size.height / size.width);
    return true;
}

ttstr TVPGetDataPath() {
    std::string path = cocos2d::FileUtils::getInstance()->getWritablePath();
    return path;
}

#include "StorageImpl.h"

static std::string _TVPGetInternalPreferencePath() {
    std::string path = cocos2d::FileUtils::getInstance()->getWritablePath();
    path += ".preference";
    if(!TVPCheckExistentLocalFolder(path)) {
        TVPCreateFolders(path);
    }
    path += "/";
    return path;
}

const std::string &TVPGetInternalPreferencePath() {
    static std::string ret = _TVPGetInternalPreferencePath();
    return ret;
}

tjs_uint32 TVPGetCurrentShiftKeyState() {
    tjs_uint32 f = 0;

    if(TVPWindowLayer::_scancode[VK_SHIFT] & 1)
        f |= ssShift;
    if(TVPWindowLayer::_scancode[VK_MENU] & 1)
        f |= ssAlt;
    if(TVPWindowLayer::_scancode[VK_CONTROL] & 1)
        f |= ssCtrl;
    if(TVPWindowLayer::_scancode[VK_LBUTTON] & 1)
        f |= ssLeft;
    if(TVPWindowLayer::_scancode[VK_RBUTTON] & 1)
        f |= ssRight;
    // if (_scancode[VK_MBUTTON] & 1) f |= TVP_SS_MIDDLE;

    return f;
}

ttstr TVPGetPlatformName() {
    switch(cocos2d::Application::getInstance()->getTargetPlatform()) {
        case ApplicationProtocol::Platform::OS_WINDOWS:
            return "Win32";
        case ApplicationProtocol::Platform::OS_LINUX:
            return "Linux";
        case ApplicationProtocol::Platform::OS_MAC:
            return "MacOS";
        case ApplicationProtocol::Platform::OS_ANDROID:
            return "Android";
        case ApplicationProtocol::Platform::OS_IPHONE:
            return "iPhone";
        case ApplicationProtocol::Platform::OS_IPAD:
            return "iPad";
        case ApplicationProtocol::Platform::OS_BLACKBERRY:
            return "BlackBerry";
        case ApplicationProtocol::Platform::OS_NACL:
            return "Nacl";
        case ApplicationProtocol::Platform::OS_TIZEN:
            return "Tizen";
        case ApplicationProtocol::Platform::OS_WINRT:
            return "WinRT";
        case ApplicationProtocol::Platform::OS_WP8:
            return "WinPhone8";
        default:
            return "Unknown";
    }
}

ttstr TVPGetOSName() { return TVPGetPlatformName(); }
