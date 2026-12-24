//
// Created by LiDon on 2025/9/15.
// Reverse-engineered from libkrkr2.so MMotionPlayer API surface
//
#pragma once

#include <array>
#include <cstdint>
#include <deque>
#include <list>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include <spdlog/spdlog.h>
#include "tjs.h"
#include "PlayerPlayback.h"
#include "../motion/MotionPhysics.h"
#include "../psb/ResourceManager.h"
#include "../motion/RuntimeSupport.h"

namespace motion::render {
    class RenderGraphBuilder;
}

namespace motion {
    class D3DAdaptor;
    class Player;
    class SeparateLayerAdaptor;
} // namespace motion

namespace motion {
    namespace detail {
        class CompiledMotion;
        struct ClipRecord;
        struct MotionNode;
        struct MotionParameterEntry;
        class MotionRandom;
        struct MotionSnapshot;
        struct PlayerRuntime;
        struct SelectorRecord;
        struct TimelineFrameRecord;
        struct TimelineState;
        struct VariableFrameRecord;
        struct VariableRecord;

        void buildNodeTree(PlayerRuntime &runtime,
                           const CompiledMotion &motion,
                           const ClipRecord &clip,
                           motion::ResourceManager *resourceManager,
                           motion::Player *ownerPlayer,
                           int parentCompletionType);
        PlayerRuntime *findMaskRuntimeInChildren(PlayerRuntime &runtime,
                                                 std::string_view label);
        PlayerRuntime *findMaskRuntimeInAncestors(
            const motion::Player *ownerPlayer, std::string_view label);
    } // namespace detail

    // Motion class enums
    enum LayerType {
        LayerTypeObj = 0,
        LayerTypeShape = 1,
        LayerTypeLayout = 2,
        LayerTypeMotion = 3,
        LayerTypeParticle = 4,
        LayerTypeCamera = 5
    };

    enum ShapeType {
        ShapeTypePoint = 0,
        ShapeTypeCircle = 1,
        ShapeTypeRect = 2,
        ShapeTypeQuad = 3
    };

    enum PlayFlag {
        PlayFlagForce = 1,
        PlayFlagChain = 2,
        PlayFlagAsCan = 4,
        PlayFlagJoin = 8,
        PlayFlagStealth = 16
    };

    enum TimelinePlayFlag {
        TimelinePlayFlagParallel = 1,
        TimelinePlayFlagDifference = 2,
        // Compatibility alias retained for the port's former public name.
        TimelinePlayFlagSequential = TimelinePlayFlagDifference
    };

    enum TransformOrder {
        TransformOrderFlip = 0,
        TransformOrderAngle = 1,
        TransformOrderZoom = 2,
        TransformOrderSlant = 3
    };

    enum CoordinateType {
        CoordinateRecutangularXY = 0,
        CoordinateRecutangularXZ = 1
    };

    class Player {
    public:
        explicit Player(ResourceManager rm = ResourceManager{},
                        Player *parentPlayer = nullptr);
        ~Player();

        // --- Properties (getter/setter) ---
        void setCompletionType(int v) { _completionType = v; }
        int getCompletionType() const { return _completionType; }

        void setMetadata(tTJSVariant v) { _metadata = v; }
        tTJSVariant getMetadata() const { return _metadata; }

        void setChara(ttstr v) { _chara = v; }
        ttstr getChara() const { return _chara; }

        void setMotion(ttstr v);
        ttstr getMotion() const { return _motionKey; }

        void setMotionKey(ttstr v) { setMotion(v); }
        ttstr getMotionKey() const { return _motionKey; }

        // Aligned to libkrkr2.so +1032: ttstr, not bool
        void setOutline(ttstr v) { _outline = v; }
        ttstr getOutline() const { return _outline; }

        // Aligned to libkrkr2.so +1160: double, not int
        void setPriorDraw(double v) { _priorDraw = v; }
        double getPriorDraw() const { return _priorDraw; }

        void setFrameLastTime(double v) { _frameLastTime = v; }
        double getFrameLastTime() const { return _frameLastTime; }

        void setProgressCompat(double v);
        double getProgressCompat() const;

        void setFrameLoopTime(double v) { _frameLoopTime = v; }
        double getFrameLoopTime() const { return _frameLoopTime; }

        void setLoopTime(double v) { _loopTime = v; }
        double getLoopTime() const { return _loopTime; }

        void setProcessedMeshVerticesNum(int v) {
            _processedMeshVerticesNum = v;
        }
        int getProcessedMeshVerticesNum() const {
            return _processedMeshVerticesNum;
        }

        void setQueuing(bool v) { _queuing = v; }
        bool getQueuing() const { return _queuing; }

        void setDirectEdit(bool v) { _directEdit = v; }
        bool getDirectEdit() const { return _directEdit; }

        void setSelectorEnabled(bool v);
        bool getSelectorEnabled() const { return _selectorEnabled; }

        void setVariableKeys(tTJSVariant v) { _variableKeys = v; }
        tTJSVariant getVariableKeys();

        void setAllplaying(bool v) { _allplaying = v; }
        bool getPlaying() const;
        bool getAllplaying() const;
        // True while at least one playing timeline can still reach its own
        // end. Endless authored loops (the idle loop) do not count.
        bool getAnimating() const;
        bool hasAnimatingTimeline() const;
        // True when the timeline wraps from its loop point forever and never
        // stops by itself. Matches the control-window rules in
        // advanceControlTimeline.
        static bool timelineLoopsForever(const detail::TimelineState &state);

        void setSyncWaiting(bool v) { _syncWaiting = v; }
        bool getSyncWaiting() const { return _syncWaiting; }

        void setSyncActive(bool v) { _syncActive = v; }
        bool getSyncActive() const { return _syncActive; }

        void setHasCamera(bool v) { _hasCamera = v; }
        bool getHasCamera() const { return _hasCamera; }

        void setCameraActive(bool v) { _cameraActive = v; }
        bool getCameraActive() const { return _cameraActive; }

        void setStereovisionActive(bool v) { _stereovisionActive = v; }
        bool getStereovisionActive() const { return _stereovisionActive; }

        // Aligned to libkrkr2.so: tickCount uses ms↔frame conversion (60fps
        // internal) Getter: frameTickCount * 1000/60; Setter: value * 60/1000
        void setTickCount(double v) { _frameTickCount = v * 60.0 / 1000.0; }
        double getTickCount() const {
            return _frameTickCount > 0 ? _frameTickCount * 1000.0 / 60.0 : 0.0;
        }

        // Aligned to libkrkr2.so +1093: bool flag (defaultSyncActive), not
        // double
        void setSpeed(bool v) { _speed = v; }
        bool getSpeed() const { return _speed; }

        void setFrameTickCount(double v) { _frameTickCount = v; }
        double getFrameTickCount() const { return _frameTickCount; }

        void setColorWeight(tjs_int v);
        tjs_int getColorWeight() const;

        void setMaskMode(tjs_int v);
        tjs_int getMaskMode() const;

        void setIndependentLayerInherit(bool v);
        bool getIndependentLayerInherit() const {
            return _independentLayerInherit;
        }

        void setZFactor(double v) { _zFactor = v; }
        double getZFactor() const { return _zFactor; }

        void setCameraTarget(tTJSVariant v) { _cameraTarget = v; }
        tTJSVariant getCameraTarget() const { return _cameraTarget; }

        void setCameraPosition(tTJSVariant v) { _cameraPosition = v; }
        tTJSVariant getCameraPosition() const { return _cameraPosition; }

        void setCameraFOV(double v) { _cameraFOV = v; }
        double getCameraFOV() const { return _cameraFOV; }

        void setCameraAlive(bool v) { _cameraAlive = v; }
        bool getCameraAlive() const { return _cameraAlive; }

        void setCanvasCaptureEnabled(bool v) { _canvasCaptureEnabled = v; }
        bool getCanvasCaptureEnabled() const { return _canvasCaptureEnabled; }

        void setClearEnabled(bool v) { _clearEnabled = v; }
        bool getClearEnabled() const { return _clearEnabled; }

        void setHitThreshold(double v) { _hitThreshold = v; }
        double getHitThreshold() const { return _hitThreshold; }

        void setPreview(bool v) { _preview = v; }
        bool getPreview() const { return _preview; }

        void setOutsideFactor(double v) { _outsideFactor = v; }
        double getOutsideFactor() const { return _outsideFactor; }

        void setResourceManager(tTJSVariant v) { _resourceManager = v; }
        tTJSVariant getResourceManager() const { return _resourceManager; }

        void setStealthChara(ttstr v) { _stealthChara = v; }
        ttstr getStealthChara() const { return _stealthChara; }

        void setStealthMotion(ttstr v) { _stealthMotion = v; }
        ttstr getStealthMotion() const { return _stealthMotion; }

        void setTags(tTJSVariant v) { _tags = v; }
        tTJSVariant getTags() const { return _tags; }

        void setProject(tTJSVariant v) { _project = v; }
        tTJSVariant getProject() const { return _project; }

        // Select D3D rendering mode. draw(D3DAdaptor) also sets this flag.
        void setUseD3D(bool v) { _d3dDrawMode = v; }
        bool getUseD3D() const { return _d3dDrawMode; }
        // Renders the current frame into a native adaptor owned by the caller
        // (DrawDeviceD3D's D3DEmotePlayer). The affine maps layer coordinates
        // to this target for one draw. Script draw() uses the player affine.
        bool renderToD3DAdaptor(D3DAdaptor *adaptor,
                                const std::array<double, 6> *targetAffine = nullptr);

        // Aligned to libkrkr2.so +1052: ttstr, not bool
        void setMeshline(ttstr v) { _meshline = v; }
        ttstr getMeshline() const { return _meshline; }

        bool getBusy() const { return _busy; }

        // --- Methods ---
        void initPhysics(tTJSVariant metadata);
        // Copy the physics controller state of `source` to this player. Use
        // after a clone: the swing and blink phases continue from the source.
        void copyPhysicsFrom(const Player &source);
        [[nodiscard]] detail::PlaybackState capturePlayback() const;
        // Load the same motion and select its clip before restoring.
        void restorePlayback(const detail::PlaybackState &state);
        tTJSVariant serialize();
        void unserialize(tTJSVariant data);
        void setEmoteCoord(double x, double y, double transition = 0.0,
                           double ease = 0.0);
        void setEmoteScale(double scale, double transition = 0.0,
                           double ease = 0.0);
        void setRotate(double rot, double transition = 0.0, double ease = 0.0);
        void setEmoteColor(tjs_uint32 color, double transition = 0.0,
                           double ease = 0.0);
        void setMirror(bool mirror);
        void setEmoteMeshDivisionRatio(double v);
        void setHairScale(double s);
        void setPartsScale(double s);
        void setBustScale(double s);
        void startWind(double start, double goal, double speed,
                       double powerMin, double powerMax);
        void stopWind();
        void setOuterForce(ttstr label, double x, double y,
                           double transition = 0.0, double ease = 0.0);
        tTJSVariant getOuterForce(ttstr label);
        void setDrawAffineTranslateMatrix(tTJSVariant m);
        tTJSVariant getCameraOffset();
        void setCameraOffset(tTJSVariant offset);
        void modifyRoot(tTJSVariant data);
        void debugPrint();

        double random();
        // Share the parent Player's random generator with this child Player.
        void inheritRandomFrom(const Player &parent);
        [[nodiscard]] const std::shared_ptr<detail::MotionRandom> &
        sharedRandom() const {
            return _random;
        }

        // Load from a pre-loaded snapshot without file I/O (used by
        // EmotePlayer.setModule).
        void loadFromSnapshot(std::shared_ptr<detail::MotionSnapshot> snapshot);
        // For a fresh native clone: share the source's owned snapshot and
        // build its selected clip before restoring playback state.
        // Returns false if the source has no active motion. Does not start an
        // unselected source or depend on the loader's snapshot registration.
        bool loadCloneMotion(const Player &source);
        // 参考 sdl3 emotefile::addEmoteFile（不编译）：MultiCache 复合链接
        void addEmoteFile(std::shared_ptr<detail::MotionSnapshot> snapshot);
        // 参考 sdl3 set_motionKey（不编译）：仅绑定已缓存 PSB 模块
        void bindMotionModuleKey(ttstr storageKey);
        [[nodiscard]] bool hasActiveMotion() const {
            return _runtime && _runtime->activeMotion != nullptr;
        }

        // Resource management
        void unload(ttstr name);
        void unloadAll();
        bool isExistMotion(ttstr name);
        tTJSVariant findMotion(ttstr name);
        tjs_int requireLayerId(ttstr name);
        void releaseLayerId(tjs_int id);

        // Drawing/rendering
        void setClearColor(tjs_int color);
        void setResizable(bool v);
        void removeAllTextures();
        void removeAllBg();
        void removeAllCaption();
        void registerBg(tTJSVariant bg);
        void registerCaption(tTJSVariant caption);
        void unloadUnusedTextures();
        tjs_int alphaOpAdd();
        tTJSVariant captureCanvas();
        tTJSVariant findSource(ttstr name);
        void loadSource(ttstr name);
        void clearCache();
        void setSize(tjs_int w, tjs_int h);
        void copyRect(tTJSVariant args);
        void adjustGamma(tTJSVariant args);
        void draw(tTJSVariant target);
        void draw();
        void frameProgress(double dt);

        // Viewport/display
        void setFlip(bool v);
        void setOpacity(double v);
        void setVisible(bool v);
        void setSlant(double v);
        void setZoom(double v);
        tTJSVariant getLayerNames();
        void releaseSyncWait();
        void calcViewParam();
        tTJSVariant getLayerMotion(ttstr name);
        tTJSVariant getLayerGetter(ttstr name);
        tTJSVariant getLayerGetterList();
        void skipToSync();
        void setStereovisionCameraPosition(double x, double y, double z);

        // Timeline/variable queries
        void setVariable(ttstr label, double value, double transition = 0.0,
                         double ease = 0.0);
        double getVariable(ttstr label);
        tjs_int countVariables();
        ttstr getVariableLabelAt(tjs_int idx);
        tjs_int countVariableFrameAt(tjs_int idx);
        ttstr getVariableFrameLabelAt(tjs_int idx, tjs_int frameIdx);
        double getVariableFrameValueAt(tjs_int idx, tjs_int frameIdx);
        bool getTimelinePlaying(ttstr label);
        tTJSVariant getVariableRange(ttstr label);
        tTJSVariant getVariableFrameList(ttstr label);
        tjs_int countMainTimelines();
        ttstr getMainTimelineLabelAt(tjs_int idx);
        tTJSVariant getMainTimelineLabelList();
        tjs_int countDiffTimelines();
        ttstr getDiffTimelineLabelAt(tjs_int idx);
        tTJSVariant getDiffTimelineLabelList();
        bool getLoopTimeline(ttstr label);
        tjs_int countPlayingTimelines();
        ttstr getPlayingTimelineLabelAt(tjs_int idx);
        tjs_int getPlayingTimelineFlagsAt(tjs_int idx);
        tjs_int getTimelineTotalFrameCount(ttstr label);
        void playTimeline(ttstr label, tjs_int flags);
        void stopTimeline(ttstr label);
        // Explicit timeline loop overrides affect frame wrapping and serialized
        // timeline state. Unknown labels are ignored here; playTimeline logs its
        // own lookup failure.
        void setTimelineLoop(ttstr label, bool loop);
        void setTimelineBlendRatio(ttstr label, double ratio);
        // Full-arity form matching the M2 contract:
        // (name, ratio, time, easing, stopWhenBlendDone). time is in frames
        // (the game multiplies ms by 60/1000); easing maps through
        // timelineBlendEaseWeightLike. Instant when time <= 0.
        void setTimelineBlendRatioEx(ttstr label, double ratio,
                                     double transition, double easing,
                                     bool stopWhenBlendDone);
        double getTimelineBlendRatio(ttstr label);
        void fadeInTimeline(ttstr label, double duration, tjs_int flags);
        void fadeOutTimeline(ttstr label, double duration, tjs_int flags);
        tTJSVariant getPlayingTimelineInfoList();

        // Selector
        bool isSelectorTarget(ttstr name);
        void deactivateSelectorTarget(ttstr name);

        // Misc
        tTJSVariant getCommandList();
        bool getD3DAvailable();
        void doAlphaMaskOperation();
        void onFindMotion(ttstr name, int flags = 0);
        bool playMotion(ttstr label, tjs_int flags);
        void progressMs(double deltaMs);
        void recordSlaProgressStats(
            std::chrono::steady_clock::time_point progressStart);
        void progressEmote(double deltaMs, iTJSDispatch2 *objthis);
        void updateLayersEmote();
        void dispatchPendingMotionEvents(iTJSDispatch2 *objthis);
        void beginProgressTransaction(double dt);
        void finishProgressTransaction();
        void frameProgressPhases(double dt);
        void progressFrameTransaction(double dt);
        // Read-only parent chain access needed by node-tree label resolution
        // (mask leaves authored in an ancestor wrapper).
        const Player *parentPlayer() const { return _parentPlayer; }
        // Motion property raw callback so objthis is available for onFindMotion.
        static tjs_error setMotionCompat(tTJSVariant *result, tjs_int numparams,
                                         tTJSVariant **param,
                                         iTJSDispatch2 *objthis);
        static tjs_error getMotionCompat(tTJSVariant *result, tjs_int numparams,
                                         tTJSVariant **param,
                                         iTJSDispatch2 *objthis);
        static tjs_error setDrawAffineTranslateMatrixCompat(
            tTJSVariant *result, tjs_int numparams, tTJSVariant **param,
            Player *nativeInstance);
        static tjs_error captureCanvasCompat(tTJSVariant *result,
                                             tjs_int numparams,
                                             tTJSVariant **param,
                                             Player *nativeInstance);
        void drawCompat(tTJSVariant *target);
        static tjs_error playCompat(tTJSVariant *result, tjs_int numparams,
                                    tTJSVariant **param,
                                    iTJSDispatch2 *objthis);
        static tjs_error progressCompatMethod(tTJSVariant *result,
                                              tjs_int numparams,
                                              tTJSVariant **param,
                                              iTJSDispatch2 *objthis);
        static tjs_error setVariableCompatMethod(tTJSVariant *result,
                                                 tjs_int numparams,
                                                 tTJSVariant **param,
                                                 iTJSDispatch2 *objthis);
        static tjs_error setTimelineBlendRatioCompat(tTJSVariant *result,
                                                     tjs_int numparams,
                                                     tTJSVariant **param,
                                                     iTJSDispatch2 *objthis);
        static tjs_error isPlayingCompat(tTJSVariant *result, tjs_int numparams,
                                         tTJSVariant **param,
                                         iTJSDispatch2 *objthis);
        static tjs_error stopCompat(tTJSVariant *result, tjs_int numparams,
                                    tTJSVariant **param,
                                    iTJSDispatch2 *objthis);
        tTJSVariant motionList();
        void emoteEdit(tTJSVariant args);

        // EmotePlayer play 模式分发用
        ResourceManager &getResourceManagerNative() {
            return _resourceManagerNative;
        }
        const ResourceManager &getResourceManagerNative() const {
            return _resourceManagerNative;
        }

        // Public accessor for EmotePlayer delegation
        double getActiveMotionWidth() const;
        double getActiveMotionHeight() const;
        bool hitTestLayer(ttstr name, double x, double y);
        bool hitTestBounds(double x, double y);
        // Draw space -> local space. Rendered geometry is
        // drawAffineMatrix(local) + cameraOffset, while node bounds/vertices
        // and the emote coord/scale box all stay local, so every hit test
        // against them must invert both steps first.
        bool screenPointToLocal(double x, double y, double &localX,
                                double &localY) const;
        bool getValidBounds(double &minX, double &minY, double &maxX,
                            double &maxY) const;

        // Root node position (x, y, left, top). Writes root delta and marks
        // the root dirty.
        double getX() const;
        double getY() const;
        void setX(double v);
        void setY(double v);
        double getLeft() const { return getX(); }
        double getTop() const { return getY(); }
        void setLeft(double v) { setX(v); }
        void setTop(double v) { setY(v); }

        // Internal node-construction hook used by detail::buildNodeTree() to
        // initialize a child motion Player from its parent node.
        void inheritChildPlayerState(detail::MotionNode &node);

    private:
        bool ensureMotionLoaded();
        void initNonEmoteMotion(std::uint32_t playFlags);
        void initEmoteMotion(std::uint32_t playFlags);
        void seedEmoteVariableDefaults();
        void syncParameterEntriesFromVariables();
        void logEmoteInitDiagnosticsOnce();
        void logEmoteFirstEvalDiagnosticsOnce();
        // Select the clip and make its parameter table, nodes and variables.
        void startClip(bool emoteLike);
        void bindParameterAxes(const detail::CompiledMotion &motion,
                               const detail::ClipRecord &clip,
                               bool emoteLike);
        void buildNodeTree();
        void resetNodeTreeForBuild();
        // The render graph builder reads evaluated node state directly.
        friend class motion::render::RenderGraphBuilder;
        friend void
        detail::buildNodeTree(detail::PlayerRuntime &runtime,
                              const detail::CompiledMotion &motion,
                              const detail::ClipRecord &clip,
                              motion::ResourceManager *resourceManager,
                              motion::Player *ownerPlayer,
                              int parentCompletionType);
        // Mask-label search helpers in NodeTree.cpp read the child and
        // ancestor Player runtimes during detail::buildNodeTree.
        friend detail::PlayerRuntime *detail::findMaskRuntimeInChildren(
            detail::PlayerRuntime &runtime, std::string_view label);
        friend detail::PlayerRuntime *detail::findMaskRuntimeInAncestors(
            const Player *ownerPlayer, std::string_view label);
        void syncVariableKeysFromActiveMotion();
        void syncSelectorControls();
        const detail::TimelineState *primaryTimelineState() const;
        // Timeline playback (PlayerTimelineControl.cpp).
        struct TimelineStep {
            const detail::TimelineState *state;
            double previousTime;
        };
        std::vector<TimelineStep> advanceTimelines(double dt);
        bool advanceControlTimeline(detail::TimelineState &state, double dt);
        bool advanceLoopInterval(detail::TimelineState &state, double dt);
        void seekTimeline(detail::TimelineState &state, double time);
        void runTimelineTo(detail::TimelineState &state, double time,
                           bool inclusive);
        void applyTimelineFrame(detail::TimelineState &state, size_t track,
                                const detail::TimelineFrameRecord &frame,
                                double transition);
        void setTimelineBlend(const std::string &label, bool autoStop,
                              double value, double transition, double ease);

        // Controllers (PlayerControllers.cpp). An `owned` list marks the slots
        // that a playing difference timeline adds to.
        void restoreVariables(const detail::PlaybackState::Variables &values);
        void requestVariable(int slot, double value, double transition,
                             double easeWeight);
        void animateController(int type, int slot, double current,
                               double target, double transition,
                               double easeWeight);
        bool requestEye(int slot, double value, double transition,
                        double easeWeight);
        void requestRoutedEyebrow(int slot,
                                  const detail::VariableRecord &authored,
                                  double value, double transition,
                                  double easeWeight);
        void requestSelection(const detail::SelectorRecord &selector,
                              int selected, double transition,
                              double easeWeight);
        std::vector<std::uint8_t> differenceOwnedSlots() const;
        void stepControllers(double dt, const std::vector<std::uint8_t> &owned);
        void publishFixedControllers(const std::vector<std::uint8_t> &owned);
        void applyEvalResultPostProcess(
            const std::vector<std::uint8_t> &owned);
        void addDifferenceContributions();
        void applyClampControls(const std::vector<std::uint8_t> &owned);
        void publishTalkInput();
        [[nodiscard]] bool isMirrored(int slot) const;
        void resetControllerState();
        void stepEyeControllers(float dt);
        // True when the physics controllers belong to the active motion.
        [[nodiscard]] bool hasLiveControllerState() const;
        void bindPhysicsVariables();

        // Variables and parameter axes (PlayerVariable.cpp).
        [[nodiscard]] const Player &rootPlayer() const;
        [[nodiscard]] bool isTalkInput(int slot) const;
        // The requested value, or the authored default.
        [[nodiscard]] double requestedValue(int slot) const;
        const detail::VariableRecord *authoredVariable(const ttstr &label);
        const detail::VariableFrameRecord *variableFrameAt(tjs_int idx,
                                                           tjs_int frameIdx);
        [[nodiscard]] double
        parameterInput(const detail::MotionParameterEntry &entry) const;
        void bindFrameVariables();
        void applyVariableDefaults();
        void passVariablesToChildren();
        void logUpdateLayersTrace(const std::string &motionPath,
                                  double currentTime);
        void logUpdateLayersNodeTrace(
            const std::string &motionPath, double currentTime,
            const detail::MotionNode &node,
            const std::deque<detail::MotionNode> &nodes);
        void updateParticleEmitterNode(detail::MotionNode &en);
        void updateParticleEmitterOffset(
            detail::MotionNode &en, detail::ParticleNodePayload &emitter,
            const detail::MotionNode::ClipSlot &slot);
        bool renderToLayer(iTJSDispatch2 *layerObject, bool skipUpdate = false);
        bool renderToSeparateLayerAdaptor(iTJSDispatch2 *slaObject);
        bool renderViaSharedD3DAdaptor(iTJSDispatch2 *targetLayerObject);
        const detail::ClipRecord *selectActiveClip() const;
        std::vector<std::string> activeSourceCandidates() const;
        void calcBounds();
        void updateLayers();
        // updateLayers sub-phases.
        void updateLayersPhase1_PreLoop(double currentTime);
        void updateLayersPhase2_MainLoop(double currentTime);
        void updateLayersPhase3_CameraConstraint();
        void updateLayersPhase3_VertexComputation();
        void updateLayersPhase3_Visibility();
        void updateLayersPhase3_CameraNode();
        void updateLayersPhase3_ShapeAABB();
        void updateLayersPhase3_ShapeGeometry();
        struct ChildMotionUpdate;
        struct ParticleUpdate;
        void updateLayersPhase3_MotionSubNode(double currentTime);
        void updateLayersPhase3_ParticleEmitter();
        void updateLayersPhase3_ParticleSystem(double currentTime);
        void updateLayersPhase3_AnchorNode();

    public:
        // Non-owning read access to the internal runtime for offline tooling.
        // Not part of the engine's public contract — do not call from
        // production code.
        const detail::PlayerRuntime *runtime() const { return _runtime.get(); }

    private:
        std::shared_ptr<detail::PlayerRuntime> _runtime;
        ResourceManager _resourceManagerNative;
        Player *_parentPlayer = nullptr; // non-owning parent Player link
        // Valid only during the parent's synchronous child frameProgress().
        // Maps native cross-Player meshCombine without storing a local index
        // from a foreign node deque.
        std::vector<const detail::MotionNode *> _externalMeshParents;
        int _completionType = 0;
        tTJSVariant _metadata;
        ttstr _chara;
        ttstr _motionKey;
        ttstr _outline;
        double _priorDraw = 0.0;
        double _frameLastTime = 0.0;
        double _frameLoopTime = 0.0;
        double _clampedEvalTime = 0.0; // min(_frameLoopTime, totalFrames)
        double _loopTime = 0.0;
        double _cachedTotalFrames = 0.0; // cached max totalFrames across timelines
        int _processedMeshVerticesNum = 0;
        bool _queuing = false;
        bool _directEdit = false;
        bool _selectorEnabled = false;
        tTJSVariant _variableKeys;
        bool _allplaying = false;
        bool _syncWaiting = false;
        bool _syncActive = false;
        bool _hasCamera = false;
        bool _cameraActive = false;
        bool _stereovisionActive = false;
        // Camera angle for stereovision.
        double _cameraAngle = 0.0;
        double _cameraPosX = 0, _cameraPosY = 0, _cameraPosZ = 0;
        double _cameraTargetX = 0, _cameraTargetY = 0, _cameraTargetZ = 0;
        bool _speed = true;
        double _frameTickCount = 0.0;
        tjs_int _maskMode = 0;
        std::uint32_t _colorWeightPacked = 0xFF808080u;
        bool _independentLayerInherit = false;
        // The legacy default is opt-in via KRKR_EMOTE_CUTE_MODE=1. With 1, the
        // authored z of a face part (19 to 34) moves the part down.
        double _zFactor = 0.0;
        tTJSVariant _cameraTarget;
        tTJSVariant _cameraPosition;
        double _cameraFOV = 60.0;
        bool _cameraAlive = false;
        bool _canvasCaptureEnabled = true;
        bool _clearEnabled = false;
        bool _d3dDrawMode = false;
        double _hitThreshold = 0.0;
        bool _preview = false;
        double _outsideFactor = 0.0;
        tTJSVariant _resourceManager;
        ttstr _stealthChara;
        ttstr _stealthMotion;
        tTJSVariant _tags;
        tTJSVariant _project;
        ttstr _meshline;
        bool _busy = false;

        // Camera velocity, damping, and root offset state for updateLayers.
        double _cameraVelocityX = 0.0;
        double _cameraVelocityY = 0.0;
        double _cameraVelocityZ = 0.0;
        double _cameraDamping = 1.0; // 1.0 disables damping
        double _rootOffsetX = 0.0;
        double _rootOffsetY = 0.0;
        // Pending root position from TJS setter (player.x/y).
        // Applied to root node when nodes are built (deferred because
        // setter may be called before node tree exists).
        double _pendingRootX = 0.0;
        double _pendingRootY = 0.0;
        bool _hasPendingRootPos = false;
        double _rootOffsetZ = 0.0;
        float _cameraOffsetX = 0.0f;
        float _cameraOffsetY = 0.0f;

        // Axis-aligned bounding box updated by calcBounds.
        double _boundsMinX = 1e308;
        double _boundsMinY = 1e308;
        double _boundsMaxX = -1e308;
        double _boundsMaxY = -1e308;
        double _lastGoodBoundsMinX = 0.0;
        double _lastGoodBoundsMinY = 0.0;
        double _lastGoodBoundsMaxX = 0.0;
        double _lastGoodBoundsMaxY = 0.0;
        bool _hasLastGoodBounds = false;
        bool _needsInternalAssignImages =
            false; // flag +613 for updateLayerAfterDraw
        bool _rootFlipX = false;
        bool _mirrorEvalEnabled = false;

        // Parent color propagated from the owning motion node, packed as RGBA.
        uint32_t _parentColorPacked = 0xFF808080u;

        // Cleared at the end of updateLayers. While true, child motion and
        // particle emitters use interpolated derivatives instead of deltaPos.
        bool _noUpdateYet = true;

        double _emoteMeshDivisionRatio = 1.0;
        double _hairScale = 1.0;
        double _partsScale = 1.0;
        double _bustScale = 1.0;
        double _rotateAngle = 0.0;
        bool _physicsDisabled = false;
        struct EmoteCoordState {
            double x = 0.0;
            double y = 0.0;
            double transition = 0.0;
            double ease = 0.0;
        } _emoteCoordState;
        struct EmoteScalarAnimatorState {
            double value = 0.0;
            double transition = 0.0;
            double ease = 0.0;
        } _emoteScaleState, _emoteRotState;
        struct EmoteColorState {
            tjs_uint32 packed = 0;
            std::array<float, 4> rgbaBytes{ 0.f, 0.f, 0.f, 0.f };
            double transition = 0.0;
            double ease = 0.0;
        } _emoteColorState;

        std::unique_ptr<physics::ControllerRuntimeState> _controllerState;
        bool _progressTransactionOpen = false;
        double _progressTransactionDt = 0.0;

        // Shared random generator inherited from the root Player by all child
        // motion and particle Players.
        std::shared_ptr<detail::MotionRandom> _random;

        // Motion load context variant propagated to child particle Players and
        // passed back to findMotion when resolving child resources.
        tTJSVariant _findMotionContextVariant;
    };

} // namespace motion
