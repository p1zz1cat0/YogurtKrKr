#pragma once

#include "2d/CCScene.h"
#include "base/CCIMEDelegate.h"

namespace cocos2d {
    class Controller;
}

class TVPWindowLayer;
class TVPMainScene : public cocos2d::Scene, public cocos2d::IMEDelegate {
    TVPMainScene() = default;
    static TVPMainScene *create();
    void update(float delta) override;
    void initialize();
    friend class TVPAppDelegate;

public:
    static TVPMainScene *GetInstance();
    static TVPMainScene *CreateInstance();

    void addLayer(TVPWindowLayer *lay);

    // Re-runs initialize()'s design-size math after the window is resized.
    void relayoutForWindowSize();
    cocos2d::Size getGameNodeSize() const { return GameNode->getContentSize(); }

    bool startupFrom(const std::string &path);

    void toggleVirtualMouseCursor();
    void showVirtualMouseCursor(bool bVisible);
    bool isVirtualMouseMode() const;

    bool attachWithIME() override;
    bool detachWithIME() override;

    static void onCharInput(int keyCode);
    static void onTextInput(const std::string &text);

    static float convertCursorScale(float val /*0 ~ 1*/);

private:
    void onKeyPressed(cocos2d::EventKeyboard::KeyCode keyCode,
                      cocos2d::Event *event);
    void onKeyReleased(cocos2d::EventKeyboard::KeyCode keyCode,
                       cocos2d::Event *event);

    bool onTouchBegan(cocos2d::Touch *touch, cocos2d::Event *event);
    void onTouchMoved(cocos2d::Touch *touch, cocos2d::Event *event) const;
    void onTouchEnded(cocos2d::Touch *touch, cocos2d::Event *event) const;
    void onTouchCancelled(cocos2d::Touch *touch, cocos2d::Event *event);

    void onAxisEvent(cocos2d::Controller *ctrl, int code, cocos2d::Event *e);
    void onPadKeyDown(cocos2d::Controller *ctrl, int code, cocos2d::Event *e);
    void onPadKeyUp(cocos2d::Controller *ctrl, int code, cocos2d::Event *e);
    void onPadKeyRepeat(cocos2d::Controller *ctrl, int code, cocos2d::Event *e);

    bool canAttachWithIME() override;
    bool canDetachWithIME() override;
    void deleteBackward() override;
    void insertText(const char *text, size_t len) override;

    void doStartup(float dt, std::string path);

    cocos2d::Node *GameNode;
};
