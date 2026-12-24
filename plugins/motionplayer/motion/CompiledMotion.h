//
// Relocatable read-only Motion Image (CompiledMotion). The compiler emits the
// same fixed-width little-endian image layout that disk cache mmap loads.
// Players read directly through zero-allocation spans without patching pointers
// or rebuilding static object graphs.
//
#pragma once

#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "CompiledMotion/Format.h"
#include "CompiledMotion/Storage.h"
#include "MotionChannels.h"
#include "RoutedTransition.h"
#include "psbfile/PSBDocument.h"

namespace motion::detail {

    // Values match wire encoding in VariableRecord::controllerRole.
    enum class ControllerRole : std::uint8_t {
        Other = 0,
        Label = 1,
        TalkLabel = 2,
    };

    // Values match wire encoding in EventRecord::type.
    enum class CompiledEventType : std::uint8_t {
        Action = 0,
        Sync = 1,
    };

    // Logical world boundary independent of the render target.
    using ScreenSize = ScreenSizeRecord;

    inline constexpr FrameRecord kNoFrameRecord{};
    inline constexpr ClipRecord kNoClipRecord{};
    inline constexpr SubMotionPayloadRecord kNoSubMotionRecord{};
    inline constexpr ParticlePayloadRecord kNoParticleRecord{};

    // Read-only Motion Image backed by either memory or POSIX read-only mmap.
    class CompiledMotion final {
    public:
        static constexpr std::uint32_t kFormatVersion = kImageFormatVersion;
        static constexpr std::uint32_t kCompilerSemanticVersion =
            kImageCompilerSemanticVersion;

        // Default instance is empty and safe (rootType == -1, sources[0] == "").
        CompiledMotion() noexcept;
        CompiledMotion(const CompiledMotion &) = delete;
        CompiledMotion &operator=(const CompiledMotion &) = delete;

        // Validates the image before exposing any view. Returns nullptr and
        // writes errorOut on structural, checksum, or fingerprint failure.
        static std::shared_ptr<const CompiledMotion>
        fromStorage(std::shared_ptr<const ImageStorage> storage,
                    const ImageFingerprint *expectedFingerprint = nullptr,
                    std::string *errorOut = nullptr);

        static std::shared_ptr<const CompiledMotion>
        fromBytes(std::vector<std::uint8_t> bytes,
                  const ImageFingerprint *expectedFingerprint = nullptr,
                  std::string *errorOut = nullptr);

        [[nodiscard]] std::span<const std::uint8_t> bytes() const noexcept;
        [[nodiscard]] bool isMapped() const noexcept;
        [[nodiscard]] ImageFingerprint fingerprint() const noexcept {
            return _fingerprint;
        }
        [[nodiscard]] const std::shared_ptr<const ImageStorage> &
        storage() const noexcept {
            return _storage;
        }

        // Header scalars. Missing/unknown root types are neither motion (0) nor
        // E-mote (1).
        [[nodiscard]] std::int32_t rootType() const noexcept {
            return _rootType;
        }
        [[nodiscard]] std::int32_t skippedItems() const noexcept {
            return _skippedItems;
        }
        [[nodiscard]] ScreenSize screenSize() const noexcept {
            return _screenSize;
        }
        [[nodiscard]] bool hasTimelineList() const noexcept {
            return (_flags & kImageFlagHasTimelineList) != 0;
        }

        // String pool & source names. Index 0 is the empty string.
        [[nodiscard]] std::string_view string(StringRef ref) const noexcept {
            return stringAt(_tables.stringPool, ref);
        }
        [[nodiscard]] std::span<const StringRef> sources() const noexcept {
            return _tables.sources;
        }
        [[nodiscard]] std::string_view
        source(std::uint32_t index) const noexcept {
            return index < _tables.sources.size()
                ? string(_tables.sources[index])
                : std::string_view{};
        }

        // Events in dispatch order. Top-level layer events appear twice.
        [[nodiscard]] std::span<const EventRecord> events() const noexcept {
            return _tables.events;
        }

        // Variables, controls, and timelines.
        [[nodiscard]] std::span<const VariableRecord>
        variables() const noexcept {
            return _tables.variables;
        }
        [[nodiscard]] std::span<const LabelIndexEntry>
        variableIndex() const noexcept {
            return _tables.variableIndex;
        }
        [[nodiscard]] std::int32_t
        findVariableIndex(std::string_view label) const noexcept;
        [[nodiscard]] const VariableRecord *
        findVariable(std::string_view label) const noexcept;
        [[nodiscard]] std::span<const VariableFrameRecord>
        variableFrames(const VariableRecord &variable) const noexcept {
            return _tables.variableFrames.subspan(variable.frames.first,
                                                  variable.frames.end -
                                                      variable.frames.first);
        }
        [[nodiscard]] std::span<const StringRef> listedLabels() const noexcept {
            return _tables.listedLabels;
        }
        [[nodiscard]] std::span<const std::uint32_t>
        fixedOutputs() const noexcept {
            return _tables.fixedOutputs;
        }
        [[nodiscard]] std::span<const std::uint32_t>
        talkInputs() const noexcept {
            return _tables.talkInputs;
        }
        [[nodiscard]] std::span<const SelectorRecord>
        selectors() const noexcept {
            return _tables.selectors;
        }
        [[nodiscard]] std::span<const SelectorOptionRecord>
        selectorOptions(const SelectorRecord &selector) const noexcept {
            return _tables.selectorOptions.subspan(selector.options.first,
                                                   selector.options.end -
                                                       selector.options.first);
        }
        [[nodiscard]] std::span<const ClampRecord> clamps() const noexcept {
            return _tables.clamps;
        }
        [[nodiscard]] std::span<const TimelineControlRecord>
        timelines() const noexcept {
            return _tables.timelines;
        }
        [[nodiscard]] std::span<const LabelIndexEntry>
        timelineIndex() const noexcept {
            return _tables.timelineIndex;
        }
        [[nodiscard]] const TimelineControlRecord *
        findTimeline(std::string_view label) const noexcept;
        [[nodiscard]] std::span<const TimelineTrackRecord>
        timelineTracks(const TimelineControlRecord &timeline) const noexcept {
            return _tables.timelineTracks.subspan(timeline.tracks.first,
                                                  timeline.tracks.end -
                                                      timeline.tracks.first);
        }
        [[nodiscard]] std::span<const TimelineFrameRecord>
        timelineFrames(const TimelineTrackRecord &track) const noexcept {
            return _tables.timelineFrames.subspan(
                track.frames.first, track.frames.end - track.frames.first);
        }
        [[nodiscard]] std::span<const StringRef>
        mainTimelineLabels() const noexcept {
            return _tables.mainTimelineLabels;
        }
        [[nodiscard]] std::span<const StringRef>
        diffTimelineLabels() const noexcept {
            return _tables.diffTimelineLabels;
        }
        [[nodiscard]] std::span<const StringRef>
        primaryTimelines() const noexcept {
            return _tables.mainTimelineLabels.empty()
                ? _tables.diffTimelineLabels
                : _tables.mainTimelineLabels;
        }

        // Returns a ref whose owner retains ImageStorage for long-lived
        // Transition / EyeControl instances. Empty when index is invalid.
        [[nodiscard]] routed::RoutedGraphRef
        routedGraph(std::uint32_t index) const noexcept;

        // Clips and clip-local views.
        [[nodiscard]] std::span<const ClipRecord> clips() const noexcept {
            return _tables.clips;
        }
        [[nodiscard]] std::span<const LabelIndexEntry>
        clipIndex() const noexcept {
            return _tables.clipIndex;
        }
        [[nodiscard]] std::uint32_t
        findClipIndex(std::string_view label) const noexcept;
        [[nodiscard]] const ClipRecord *
        findClip(std::string_view label) const noexcept;
        // Same as findClip, but also accepts a label of `owner` with a "(...)"
        // suffix.
        [[nodiscard]] std::uint32_t
        findRequestedClipIndex(std::string_view owner,
                               std::string_view label) const noexcept;
        [[nodiscard]] const ClipRecord *
        findRequestedClip(std::string_view owner,
                          std::string_view label) const noexcept;

        [[nodiscard]] std::span<const NodeRecord>
        clipNodes(const ClipRecord &clip) const noexcept {
            return _tables.nodes.subspan(clip.nodes.first,
                                         clip.nodes.end - clip.nodes.first);
        }
        [[nodiscard]] std::span<const LabelIndexEntry>
        clipNodeIndex(const ClipRecord &clip) const noexcept {
            return _tables.nodeIndex.subspan(clip.nodeIndex.first,
                                             clip.nodeIndex.end -
                                                 clip.nodeIndex.first);
        }
        [[nodiscard]] std::int32_t
        findNodeInClip(const ClipRecord &clip,
                       std::string_view label) const noexcept;
        [[nodiscard]] std::span<const std::uint32_t>
        clipDrawOrder(const ClipRecord &clip) const noexcept {
            return _tables.drawOrder.subspan(clip.drawOrder.first,
                                             clip.drawOrder.end -
                                                 clip.drawOrder.first);
        }
        [[nodiscard]] std::span<const ParameterAxisRecord>
        clipParameters(const ClipRecord &clip) const noexcept {
            return _tables.parameters.subspan(clip.parameters.first,
                                              clip.parameters.end -
                                                  clip.parameters.first);
        }
        [[nodiscard]] std::span<const std::uint32_t>
        clipSourceIndices(const ClipRecord &clip) const noexcept {
            return _tables.clipSources.subspan(clip.sourceCandidates.first,
                                               clip.sourceCandidates.end -
                                                   clip.sourceCandidates.first);
        }
        [[nodiscard]] std::span<const FrameRecord>
        clipFrames(const ClipRecord &clip) const noexcept {
            return _tables.frames.subspan(clip.frames.first,
                                          clip.frames.end - clip.frames.first);
        }
        [[nodiscard]] std::span<const MaskRefRecord>
        clipMasks(const ClipRecord &clip) const noexcept {
            return _tables.masks.subspan(clip.masks.first,
                                         clip.masks.end - clip.masks.first);
        }
        [[nodiscard]] std::span<const ParticleSettingsRecord>
        clipParticleSettings(const ClipRecord &clip) const noexcept {
            return _tables.particleSettings.subspan(
                clip.particleSettings.first,
                clip.particleSettings.end - clip.particleSettings.first);
        }
        [[nodiscard]] const ParticleSettingsRecord *
        nodeParticleSettings(const ClipRecord &clip,
                             const NodeRecord &node) const noexcept;
        [[nodiscard]] std::span<const FrameRecord>
        nodeFrames(const NodeRecord &node) const noexcept {
            return _tables.frames.subspan(node.frames.first,
                                          node.frames.end - node.frames.first);
        }
        [[nodiscard]] std::span<const MaskRefRecord>
        nodeMasks(const NodeRecord &node) const noexcept {
            return _tables.masks.subspan(node.masks.first,
                                         node.masks.end - node.masks.first);
        }

        // Frame payload views (zero heap allocation).
        [[nodiscard]] const MeshPatch *
        meshPatch(std::uint32_t meshIndex) const noexcept;
        [[nodiscard]] motion::internal::EasingCurvesView
        easingCurves(std::uint32_t curvesIndex) const noexcept;
        [[nodiscard]] const SubMotionPayloadRecord &
        subMotion(std::uint32_t subMotionIndex) const noexcept;
        [[nodiscard]] const ParticlePayloadRecord &
        particle(std::uint32_t particleIndex) const noexcept;
        [[nodiscard]] std::span<const std::uint32_t>
        particleMotions(const ParticlePayloadRecord &payload) const noexcept {
            return _tables.particleMotions.subspan(payload.motions.first,
                                                   payload.motions.end -
                                                       payload.motions.first);
        }

    private:
        std::shared_ptr<const ImageStorage> _storage;
        std::int32_t _rootType = -1;
        std::int32_t _skippedItems = 0;
        std::uint32_t _flags = 0;
        ScreenSize _screenSize;
        ImageFingerprint _fingerprint{};

        ImageTables _tables;
    };

    // Optional source dictionaries for getLayerMotion. The Motion Image does
    // not own them. Each clip uses the same node indices as the Player.
    struct ScriptLayers {
        std::shared_ptr<const PSB::PSBDocument> document;
        std::unordered_map<std::string, std::vector<PSB::PSBView>> clips;
    };

    // Compiles a motion PSB into a relocatable Motion Image in memory.
    std::shared_ptr<const CompiledMotion>
    compileMotion(PSB::PSBView root, ScriptLayers *scriptLayers = nullptr,
                  const ImageFingerprint *fingerprint = nullptr);

    // Lazily collects layer dictionaries for one clip using the same traversal
    // rules as compileMotion, without recompiling the Motion Image.
    std::vector<PSB::PSBView>
    collectClipScriptLayers(PSB::PSBView root, std::string_view clipLabel);

} // namespace motion::detail
