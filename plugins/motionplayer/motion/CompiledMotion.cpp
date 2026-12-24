#include "CompiledMotion.h"

#include <algorithm>
#include <cstring>
#include <stdexcept>

#include "CompiledMotion/Builder.h"
#include "CompiledMotion/Stages.h"
#include "CompiledMotion/Validate.h"

namespace motion::detail {

    namespace {

        constexpr std::uint8_t kEmptyStringByte = 0;
        constexpr StringRef kEmptySourceRef{ 0, 0 };

        std::uint32_t lookupIndex(std::span<const std::uint8_t> pool,
                                  std::span<const LabelIndexEntry> index,
                                  std::string_view label) noexcept {
            const auto it = std::lower_bound(
                index.begin(), index.end(), label,
                [pool](const LabelIndexEntry &entry, std::string_view key) {
                    return stringAt(pool, entry.label) < key;
                });
            if(it == index.end() || stringAt(pool, it->label) != label) {
                return kInvalidIndex;
            }
            return it->targetIndex;
        }

        motion::internal::BezierCurveView
        bezierView(std::span<const double> values, Range32 xRange,
                   Range32 yRange) noexcept {
            return {
                values.subspan(xRange.first, xRange.end - xRange.first),
                values.subspan(yRange.first, yRange.end - yRange.first),
            };
        }

    } // namespace

    CompiledMotion::CompiledMotion() noexcept {
        _tables.stringPool = { &kEmptyStringByte, 1 };
        _tables.sources = { &kEmptySourceRef, 1 };
    }

    std::shared_ptr<const CompiledMotion>
    CompiledMotion::fromStorage(std::shared_ptr<const ImageStorage> storage,
                                const ImageFingerprint *expectedFingerprint,
                                std::string *errorOut) {
        if(!storage) {
            if(errorOut) {
                *errorOut = "null image storage";
            }
            return nullptr;
        }
        const auto data = storage->bytes();
        ImageTables tables;
        if(verifyMotionImage(data, expectedFingerprint, errorOut, &tables) !=
           ImageVerifyError::Ok) {
            return nullptr;
        }
        ImageHeader header{};
        std::memcpy(&header, data.data(), sizeof(header));
        auto motion = std::make_shared<CompiledMotion>();
        motion->_rootType = header.rootType;
        motion->_skippedItems = header.skippedItems;
        motion->_flags = header.flags;
        motion->_screenSize = header.screenSize;
        std::memcpy(motion->_fingerprint.data(), header.sourceFingerprint,
                    motion->_fingerprint.size());
        motion->_tables = tables;
        motion->_storage = std::move(storage);
        return motion;
    }

    std::shared_ptr<const CompiledMotion>
    CompiledMotion::fromBytes(std::vector<std::uint8_t> bytes,
                              const ImageFingerprint *expectedFingerprint,
                              std::string *errorOut) {
        return fromStorage(ImageStorage::fromMemory(std::move(bytes)),
                           expectedFingerprint, errorOut);
    }

    std::span<const std::uint8_t> CompiledMotion::bytes() const noexcept {
        return _storage ? _storage->bytes() : std::span<const std::uint8_t>{};
    }

    bool CompiledMotion::isMapped() const noexcept {
        return _storage && _storage->isMapped();
    }

    std::int32_t
    CompiledMotion::findVariableIndex(std::string_view label) const noexcept {
        const auto index =
            lookupIndex(_tables.stringPool, _tables.variableIndex, label);
        return index == kInvalidIndex ? -1 : static_cast<std::int32_t>(index);
    }

    const VariableRecord *
    CompiledMotion::findVariable(std::string_view label) const noexcept {
        const auto index =
            lookupIndex(_tables.stringPool, _tables.variableIndex, label);
        return index == kInvalidIndex ? nullptr : &_tables.variables[index];
    }

    const TimelineControlRecord *
    CompiledMotion::findTimeline(std::string_view label) const noexcept {
        const auto index =
            lookupIndex(_tables.stringPool, _tables.timelineIndex, label);
        return index == kInvalidIndex ? nullptr : &_tables.timelines[index];
    }

    routed::RoutedGraphRef
    CompiledMotion::routedGraph(std::uint32_t index) const noexcept {
        if(index == kInvalidIndex || index >= _tables.routedGraphs.size()) {
            return {};
        }
        const auto &record = _tables.routedGraphs[index];
        return {
            _storage,
            routed::GraphView{
                _tables.routedEdges.subspan(
                    record.edges.first, record.edges.end - record.edges.first),
                _tables.routedNodeGroups.subspan(record.nodeGroups.first,
                                                 record.nodeGroups.end -
                                                     record.nodeGroups.first),
                _tables.routedNodeValues,
            },
        };
    }

    std::uint32_t
    CompiledMotion::findClipIndex(std::string_view label) const noexcept {
        return lookupIndex(_tables.stringPool, _tables.clipIndex, label);
    }

    const ClipRecord *
    CompiledMotion::findClip(std::string_view label) const noexcept {
        const auto index = findClipIndex(label);
        return index == kInvalidIndex ? nullptr : &_tables.clips[index];
    }

    std::uint32_t
    CompiledMotion::findRequestedClipIndex(
        std::string_view owner, std::string_view label) const noexcept {
        if(const auto exact = findClipIndex(label);
           exact != kInvalidIndex || owner.empty() || label.empty()) {
            return exact;
        }
        for(std::size_t i = 0; i < _tables.clips.size(); ++i) {
            const auto &clip = _tables.clips[i];
            if(string(clip.owner) != owner) {
                continue;
            }
            const auto candidate = string(clip.label);
            if(candidate.size() > label.size() &&
               candidate.starts_with(label) && candidate[label.size()] == '(') {
                return static_cast<std::uint32_t>(i);
            }
        }
        return kInvalidIndex;
    }

    const ClipRecord *
    CompiledMotion::findRequestedClip(std::string_view owner,
                                      std::string_view label) const noexcept {
        const auto index = findRequestedClipIndex(owner, label);
        return index == kInvalidIndex ? nullptr : &_tables.clips[index];
    }

    std::int32_t
    CompiledMotion::findNodeInClip(const ClipRecord &clip,
                                   std::string_view label) const noexcept {
        const auto index =
            lookupIndex(_tables.stringPool, clipNodeIndex(clip), label);
        return index == kInvalidIndex ? -1 : static_cast<std::int32_t>(index);
    }

    const ParticleSettingsRecord *
    CompiledMotion::nodeParticleSettings(const ClipRecord &clip,
                                         const NodeRecord &node) const noexcept {
        if(node.particleSettingsIndex < 0) {
            return nullptr;
        }
        const auto settings = clipParticleSettings(clip);
        const auto idx = static_cast<std::size_t>(node.particleSettingsIndex);
        return idx < settings.size() ? &settings[idx] : nullptr;
    }

    const MeshPatch *
    CompiledMotion::meshPatch(std::uint32_t meshIndex) const noexcept {
        return meshIndex < _tables.meshes.size() ? &_tables.meshes[meshIndex]
                                                 : nullptr;
    }

    motion::internal::EasingCurvesView
    CompiledMotion::easingCurves(std::uint32_t curvesIndex) const noexcept {
        if(curvesIndex == kInvalidIndex ||
           curvesIndex >= _tables.curves.size()) {
            return {};
        }
        const auto &c = _tables.curves[curvesIndex];
        return {
            bezierView(_tables.curveValues, c.cccX, c.cccY),
            bezierView(_tables.curveValues, c.accX, c.accY),
            bezierView(_tables.curveValues, c.zccX, c.zccY),
            bezierView(_tables.curveValues, c.sccX, c.sccY),
            {
                _tables.curveValues.subspan(c.cpX.first,
                                            c.cpX.end - c.cpX.first),
                _tables.curveValues.subspan(c.cpY.first,
                                            c.cpY.end - c.cpY.first),
                _tables.curveValues.subspan(c.cpT.first,
                                            c.cpT.end - c.cpT.first),
                _tables.splineSegments.subspan(
                    c.cpSegments.first, c.cpSegments.end - c.cpSegments.first),
                _tables.curveValues,
            },
        };
    }

    const SubMotionPayloadRecord &
    CompiledMotion::subMotion(std::uint32_t subMotionIndex) const noexcept {
        if(subMotionIndex == kInvalidIndex ||
           subMotionIndex >= _tables.subMotions.size()) {
            return kNoSubMotionRecord;
        }
        return _tables.subMotions[subMotionIndex];
    }

    const ParticlePayloadRecord &
    CompiledMotion::particle(std::uint32_t particleIndex) const noexcept {
        if(particleIndex == kInvalidIndex ||
           particleIndex >= _tables.particles.size()) {
            return kNoParticleRecord;
        }
        return _tables.particles[particleIndex];
    }

    std::shared_ptr<const CompiledMotion>
    compileMotion(PSB::PSBView root, ScriptLayers *scriptLayers,
                  const ImageFingerprint *fingerprint) {
        ImageBuilder builder;

        std::int32_t rootType = -1;
        if(const auto type = root["type"].number()) {
            rootType = static_cast<std::int32_t>(*type);
        }
        ScreenSizeRecord screenSize;
        if(const auto screen = root["screenSize"]; screen.isDictionary()) {
            screenSize.originX = screen["originX"].number().value_or(0.0);
            screenSize.originY = screen["originY"].number().value_or(0.0);
            screenSize.width = screen["width"].number().value_or(0.0);
            screenSize.height = screen["height"].number().value_or(0.0);
        }

        const bool hasTimelineList = compileVariablesToBuilder(root, builder);
        std::int32_t skippedItems = 0;
        compileClipsToBuilder(root, builder, scriptLayers, skippedItems);

        // Plain Motion/MTN files omit metadata.timelineControl. Keep an
        // explicit empty timelineControl list empty.
        if(!hasTimelineList) {
            for(const auto &clip : builder.clips) {
                builder.appendUniqueMainTimelineLabel(clip.label);
            }
        }

        const std::uint32_t flags =
            hasTimelineList ? kImageFlagHasTimelineList : 0u;
        const ImageFingerprint fp =
            fingerprint ? *fingerprint : ImageFingerprint{};
        builder.setHeader(rootType, screenSize, skippedItems, flags, fp);

        std::string error;
        auto motion =
            CompiledMotion::fromBytes(builder.finish(), fingerprint, &error);
        if(!motion) {
            throw std::runtime_error("Compiled Motion Image failed validation: " +
                                     error);
        }
        return motion;
    }

} // namespace motion::detail
