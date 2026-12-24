#include "Validate.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <utility>
#include <vector>

namespace motion::detail {

    namespace {

        ImageVerifyError fail(ImageVerifyError code, const char *detail,
                              std::string *errorOut) noexcept {
            if(errorOut) {
                try {
                    *errorOut = detail ? detail : imageVerifyErrorName(code);
                } catch(...) {
                }
            }
            return code;
        }

        bool isValidString(std::span<const std::uint8_t> pool,
                           StringRef ref) noexcept {
            if(pool.empty()) {
                return false;
            }
            if(ref.offset >= pool.size()) {
                return false;
            }
            if(ref.length >= pool.size() - ref.offset) {
                return false;
            }
            if(ref.length > 0 &&
               std::memchr(pool.data() + ref.offset, 0, ref.length) != nullptr) {
                return false;
            }
            return pool[ref.offset + ref.length] == '\0';
        }

        template <class Range>
        bool isValidRange(Range range, std::size_t limit) noexcept {
            return range.first <= range.end && range.end <= limit;
        }

        bool isRangeWithin(Range32 inner, Range32 outer) noexcept {
            return outer.first <= inner.first && inner.first <= inner.end &&
                inner.end <= outer.end;
        }

        bool isBoolByte(std::uint8_t value) noexcept { return value <= 1u; }

        template <std::size_t N>
        bool isZeroPad(const std::uint8_t (&pad)[N]) noexcept {
            for(std::size_t i = 0; i < N; ++i) {
                if(pad[i] != 0) {
                    return false;
                }
            }
            return true;
        }

        bool fingerprintsEqual(const std::uint8_t *lhs,
                               const ImageFingerprint &rhs) noexcept {
            std::uint8_t diff = 0;
            for(std::size_t i = 0; i < rhs.size(); ++i) {
                diff |= static_cast<std::uint8_t>(lhs[i] ^ rhs[i]);
            }
            return diff == 0;
        }

        ImageVerifyError
        verifySortedIndex(std::span<const std::uint8_t> pool,
                          std::span<const LabelIndexEntry> entries,
                          std::size_t targetLimit,
                          std::string *errorOut) noexcept {
            std::string_view prev;
            for(std::size_t i = 0; i < entries.size(); ++i) {
                const auto &entry = entries[i];
                if(entry.reserved != 0) {
                    return fail(ImageVerifyError::BadRecordReserved,
                                "label index reserved field is non-zero",
                                errorOut);
                }
                if(!isValidString(pool, entry.label)) {
                    return fail(ImageVerifyError::BadStringRef,
                                "label index has invalid string ref", errorOut);
                }
                if(entry.targetIndex >= targetLimit) {
                    return fail(ImageVerifyError::BadIndex,
                                "label index target out of range", errorOut);
                }
                const std::string_view current = stringAt(pool, entry.label);
                if(i > 0 && !(prev < current)) {
                    return fail(ImageVerifyError::BadSortedIndex,
                                "label index is not strictly sorted", errorOut);
                }
                prev = current;
            }
            return ImageVerifyError::Ok;
        }

        // Checks the bounds and alignment of each section, then binds its
        // table.
        ImageVerifyError bindSections(std::span<const std::uint8_t> bytes,
                                      const ImageHeader &header,
                                      ImageTables &tables,
                                      std::string *errorOut) noexcept {
            std::array<std::pair<std::uint64_t, std::uint64_t>, kSectionCount>
                spans{};
            std::size_t spanCount = 0;
            const char *problem = nullptr;

            ImageTables::forEach(
                tables, [&]<class T>(SectionId id, std::span<const T> &table) {
                    if(problem) {
                        return;
                    }
                    const auto &desc =
                        header.sections[static_cast<std::size_t>(id)];
                    if(desc.reserved != 0) {
                        problem = "section reserved field is non-zero";
                    } else if((desc.offset % kSectionAlignment) != 0) {
                        problem = "section offset is not 8-byte aligned";
                    } else if(desc.count > kMaxElements<T>) {
                        problem = "section element count exceeds limit";
                    } else if(static_cast<std::uint64_t>(desc.count) *
                                  sizeof(T) !=
                              desc.byteSize) {
                        problem = "section byteSize does not match count";
                    } else if(desc.offset < header.headerSize) {
                        problem = "section overlaps header";
                    } else if(desc.byteSize > header.totalSize ||
                              desc.offset > header.totalSize - desc.byteSize) {
                        problem = "section exceeds image bounds";
                    } else if(desc.byteSize > 0) {
                        spans[spanCount++] = {
                            static_cast<std::uint64_t>(desc.offset),
                            static_cast<std::uint64_t>(desc.offset) +
                                desc.byteSize
                        };
                        table = { reinterpret_cast<const T *>(bytes.data() +
                                                              desc.offset),
                                  desc.count };
                    }
                });
            if(problem) {
                return fail(ImageVerifyError::BadSectionDesc, problem,
                            errorOut);
            }

            std::sort(spans.begin(), spans.begin() + spanCount);
            for(std::size_t i = 1; i < spanCount; ++i) {
                if(spans[i].first < spans[i - 1].second) {
                    return fail(ImageVerifyError::SectionOverlap,
                                "sections overlap", errorOut);
                }
            }
            return ImageVerifyError::Ok;
        }

        // Checks the data of the bound tables and the references between them.
        ImageVerifyError verifyReferences(const ImageTables &t,
                                          std::string *errorOut) noexcept {
            if(t.stringPool.empty() || t.stringPool[0] != '\0') {
                return fail(ImageVerifyError::BadStringPool,
                            "string pool missing leading NUL", errorOut);
            }

            if(t.sources.empty() ||
               !isValidString(t.stringPool, t.sources[0]) ||
               t.sources[0].length != 0) {
                return fail(ImageVerifyError::BadSources,
                            "sources[0] must be the empty string", errorOut);
            }
            for(const auto ref : t.sources) {
                if(!isValidString(t.stringPool, ref)) {
                    return fail(ImageVerifyError::BadStringRef,
                                "invalid source string ref", errorOut);
                }
            }

            for(const auto &ev : t.events) {
                if(ev.type > 1u) {
                    return fail(ImageVerifyError::BadEnumValue,
                                "invalid event type", errorOut);
                }
                if(!isZeroPad(ev.pad)) {
                    return fail(ImageVerifyError::BadRecordReserved,
                                "event padding is non-zero", errorOut);
                }
                if(!isValidString(t.stringPool, ev.action) ||
                   !isValidString(t.stringPool, ev.layer)) {
                    return fail(ImageVerifyError::BadStringRef,
                                "event has invalid string ref", errorOut);
                }
            }

            for(const auto &vf : t.variableFrames) {
                if(!isValidString(t.stringPool, vf.label)) {
                    return fail(ImageVerifyError::BadStringRef,
                                "variable frame has invalid label", errorOut);
                }
            }
            for(const auto &var : t.variables) {
                if(!isValidString(t.stringPool, var.label)) {
                    return fail(ImageVerifyError::BadStringRef,
                                "variable has invalid label", errorOut);
                }
                if(!isValidRange(var.frames, t.variableFrames.size())) {
                    return fail(ImageVerifyError::BadRange,
                                "variable frames range out of bounds",
                                errorOut);
                }
                if(var.controllerType < -1 || var.controllerType > 8) {
                    return fail(ImageVerifyError::BadEnumValue,
                                "variable controllerType out of range",
                                errorOut);
                }
                if(var.controllerRole > 2u) {
                    return fail(ImageVerifyError::BadEnumValue,
                                "variable controllerRole out of range",
                                errorOut);
                }
                if(!isBoolByte(var.mirrored) || !isBoolByte(var.listed)) {
                    return fail(ImageVerifyError::BadBoolByte,
                                "variable boolean byte invalid", errorOut);
                }
                if(var.pad0 != 0 || var.reserved0 != 0 || var.reserved1 != 0) {
                    return fail(ImageVerifyError::BadRecordReserved,
                                "variable reserved/padding non-zero", errorOut);
                }
                if(var.selectorIndex != kInvalidIndex &&
                   var.selectorIndex >= t.selectors.size()) {
                    return fail(ImageVerifyError::BadIndex,
                                "variable selectorIndex out of range",
                                errorOut);
                }
                if(var.routedGraphIndex != kInvalidIndex &&
                   var.routedGraphIndex >= t.routedGraphs.size()) {
                    return fail(ImageVerifyError::BadIndex,
                                "variable routedGraphIndex out of range",
                                errorOut);
                }
            }

            if(const auto err = verifySortedIndex(t.stringPool, t.variableIndex,
                                                  t.variables.size(), errorOut);
               err != ImageVerifyError::Ok) {
                return err;
            }
            for(const auto ref : t.listedLabels) {
                if(!isValidString(t.stringPool, ref)) {
                    return fail(ImageVerifyError::BadStringRef,
                                "listed label invalid", errorOut);
                }
            }
            for(const auto id : t.fixedOutputs) {
                if(id >= t.variables.size()) {
                    return fail(ImageVerifyError::BadIndex,
                                "fixedOutputs index out of range", errorOut);
                }
            }
            for(const auto id : t.talkInputs) {
                if(id >= t.variables.size()) {
                    return fail(ImageVerifyError::BadIndex,
                                "talkInputs index out of range", errorOut);
                }
            }
            for(const auto &sel : t.selectors) {
                if(sel.reserved != 0) {
                    return fail(ImageVerifyError::BadRecordReserved,
                                "selector reserved non-zero", errorOut);
                }
                if(sel.variable >= t.variables.size()) {
                    return fail(ImageVerifyError::BadIndex,
                                "selector variable index out of range",
                                errorOut);
                }
                if(!isValidRange(sel.options, t.selectorOptions.size())) {
                    return fail(ImageVerifyError::BadRange,
                                "selector options range out of bounds",
                                errorOut);
                }
            }
            for(const auto &opt : t.selectorOptions) {
                if(opt.reserved != 0) {
                    return fail(ImageVerifyError::BadRecordReserved,
                                "selector option reserved non-zero", errorOut);
                }
                if(opt.variable >= t.variables.size()) {
                    return fail(ImageVerifyError::BadIndex,
                                "selector option variable index out of range",
                                errorOut);
                }
            }
            for(const auto &clamp : t.clamps) {
                if(clamp.reserved != 0) {
                    return fail(ImageVerifyError::BadRecordReserved,
                                "clamp reserved non-zero", errorOut);
                }
                if(clamp.variableLr >= t.variables.size() ||
                   clamp.variableUd >= t.variables.size()) {
                    return fail(ImageVerifyError::BadIndex,
                                "clamp variable index out of range", errorOut);
                }
            }

            for(const auto &tf : t.timelineFrames) {
                if(!isBoolByte(tf.isTypeZero)) {
                    return fail(ImageVerifyError::BadBoolByte,
                                "timeline frame bool invalid", errorOut);
                }
                if(!isZeroPad(tf.pad)) {
                    return fail(ImageVerifyError::BadRecordReserved,
                                "timeline frame pad non-zero", errorOut);
                }
            }
            for(const auto &track : t.timelineTracks) {
                if(track.variable >= t.variables.size()) {
                    return fail(ImageVerifyError::BadIndex,
                                "timeline track variable index out of range",
                                errorOut);
                }
                if(!isBoolByte(track.instantVariable)) {
                    return fail(ImageVerifyError::BadBoolByte,
                                "timeline track bool invalid", errorOut);
                }
                if(!isZeroPad(track.pad)) {
                    return fail(ImageVerifyError::BadRecordReserved,
                                "timeline track pad non-zero", errorOut);
                }
                if(!isValidRange(track.frames, t.timelineFrames.size()) ||
                   track.frames.first == track.frames.end) {
                    return fail(
                        ImageVerifyError::BadTimelineTrack,
                        "timeline track frames range empty or out of bounds",
                        errorOut);
                }
            }
            for(const auto &tl : t.timelines) {
                if(!isValidRange(tl.tracks, t.timelineTracks.size())) {
                    return fail(ImageVerifyError::BadRange,
                                "timeline tracks range out of bounds",
                                errorOut);
                }
            }
            if(const auto err = verifySortedIndex(t.stringPool, t.timelineIndex,
                                                  t.timelines.size(), errorOut);
               err != ImageVerifyError::Ok) {
                return err;
            }
            for(const auto ref : t.mainTimelineLabels) {
                if(!isValidString(t.stringPool, ref)) {
                    return fail(ImageVerifyError::BadStringRef,
                                "main timeline label invalid", errorOut);
                }
            }
            for(const auto ref : t.diffTimelineLabels) {
                if(!isValidString(t.stringPool, ref)) {
                    return fail(ImageVerifyError::BadStringRef,
                                "diff timeline label invalid", errorOut);
                }
            }

            for(const auto &edge : t.routedEdges) {
                if(!std::isfinite(edge.from) || !std::isfinite(edge.to)) {
                    return fail(ImageVerifyError::BadEnumValue,
                                "routed edge contains non-finite value",
                                errorOut);
                }
            }
            for(const float value : t.routedNodeValues) {
                if(!std::isfinite(value)) {
                    return fail(ImageVerifyError::BadEnumValue,
                                "routed node value is non-finite", errorOut);
                }
            }
            for(const auto &group : t.routedNodeGroups) {
                if(!isValidRange(group, t.routedNodeValues.size())) {
                    return fail(ImageVerifyError::BadRange,
                                "routed node group range out of bounds",
                                errorOut);
                }
            }
            for(const auto &graph : t.routedGraphs) {
                if(!isValidRange(graph.edges, t.routedEdges.size()) ||
                   !isValidRange(graph.nodeGroups, t.routedNodeGroups.size())) {
                    return fail(ImageVerifyError::BadRange,
                                "routed graph range out of bounds", errorOut);
                }
            }

            for(const auto &param : t.parameters) {
                if(!isValidString(t.stringPool, param.id)) {
                    return fail(ImageVerifyError::BadStringRef,
                                "parameter axis has invalid id", errorOut);
                }
                if(!isBoolByte(param.discretization)) {
                    return fail(ImageVerifyError::BadBoolByte,
                                "parameter discretization invalid", errorOut);
                }
                if(!isZeroPad(param.pad)) {
                    return fail(ImageVerifyError::BadRecordReserved,
                                "parameter pad non-zero", errorOut);
                }
            }
            for(const auto &ps : t.particleSettings) {
                if(!isBoolByte(ps.particleInheritAngle) ||
                   !isBoolByte(ps.particleDeleteOutside) ||
                   !isBoolByte(ps.particleTriVolume)) {
                    return fail(ImageVerifyError::BadBoolByte,
                                "particle settings bool invalid", errorOut);
                }
                if(ps.pad0 != 0) {
                    return fail(ImageVerifyError::BadRecordReserved,
                                "particle settings pad non-zero", errorOut);
                }
            }
            for(const auto srcIdx : t.clipSources) {
                if(srcIdx >= t.sources.size()) {
                    return fail(ImageVerifyError::BadIndex,
                                "clip source index out of range", errorOut);
                }
            }
            for(const auto srcIdx : t.particleMotions) {
                if(srcIdx >= t.sources.size()) {
                    return fail(ImageVerifyError::BadIndex,
                                "particle motion source index out of range",
                                errorOut);
                }
            }
            for(const auto &seg : t.splineSegments) {
                if(!isValidRange(seg.x, t.curveValues.size()) ||
                   !isValidRange(seg.y, t.curveValues.size()) ||
                   !isValidRange(seg.p, t.curveValues.size())) {
                    return fail(ImageVerifyError::BadRange,
                                "spline segment range out of bounds", errorOut);
                }
            }
            for(const auto &curve : t.curves) {
                if(!isValidRange(curve.cccX, t.curveValues.size()) ||
                   !isValidRange(curve.cccY, t.curveValues.size()) ||
                   !isValidRange(curve.accX, t.curveValues.size()) ||
                   !isValidRange(curve.accY, t.curveValues.size()) ||
                   !isValidRange(curve.zccX, t.curveValues.size()) ||
                   !isValidRange(curve.zccY, t.curveValues.size()) ||
                   !isValidRange(curve.sccX, t.curveValues.size()) ||
                   !isValidRange(curve.sccY, t.curveValues.size()) ||
                   !isValidRange(curve.cpX, t.curveValues.size()) ||
                   !isValidRange(curve.cpY, t.curveValues.size()) ||
                   !isValidRange(curve.cpT, t.curveValues.size()) ||
                   !isValidRange(curve.cpSegments, t.splineSegments.size())) {
                    return fail(ImageVerifyError::BadRange,
                                "easing curve range out of bounds", errorOut);
                }
            }
            for(const auto &sm : t.subMotions) {
                if(!isBoolByte(sm.motionDocmpl)) {
                    return fail(ImageVerifyError::BadBoolByte,
                                "sub-motion docmpl invalid", errorOut);
                }
                if(!isZeroPad(sm.pad)) {
                    return fail(ImageVerifyError::BadRecordReserved,
                                "sub-motion pad non-zero", errorOut);
                }
                if(sm.motionTarget < -1) {
                    return fail(ImageVerifyError::BadSubMotionTarget,
                                "sub-motion target negative (< -1)", errorOut);
                }
            }
            for(const auto &prt : t.particles) {
                if(prt.reserved != 0) {
                    return fail(ImageVerifyError::BadRecordReserved,
                                "particle payload reserved non-zero", errorOut);
                }
                if(!isValidRange(prt.motions, t.particleMotions.size())) {
                    return fail(ImageVerifyError::BadRange,
                                "particle motions range out of bounds",
                                errorOut);
                }
            }
            for(const auto &frame : t.frames) {
                if(frame.source < 0 ||
                   static_cast<std::size_t>(frame.source) >= t.sources.size()) {
                    return fail(ImageVerifyError::BadIndex,
                                "frame source index out of range", errorOut);
                }
                if(frame.meshIndex != kInvalidIndex &&
                   frame.meshIndex >= t.meshes.size()) {
                    return fail(ImageVerifyError::BadIndex,
                                "frame meshIndex out of range", errorOut);
                }
                if(frame.curvesIndex != kInvalidIndex &&
                   frame.curvesIndex >= t.curves.size()) {
                    return fail(ImageVerifyError::BadIndex,
                                "frame curvesIndex out of range", errorOut);
                }
                if(frame.subMotionIndex != kInvalidIndex &&
                   frame.subMotionIndex >= t.subMotions.size()) {
                    return fail(ImageVerifyError::BadIndex,
                                "frame subMotionIndex out of range", errorOut);
                }
                if(frame.particleIndex != kInvalidIndex &&
                   frame.particleIndex >= t.particles.size()) {
                    return fail(ImageVerifyError::BadIndex,
                                "frame particleIndex out of range", errorOut);
                }
                if(!isBoolByte(frame.visible) || !isBoolByte(frame.hasSync) ||
                   !isBoolByte(frame.flipX) || !isBoolByte(frame.flipY)) {
                    return fail(ImageVerifyError::BadBoolByte,
                                "frame boolean byte invalid", errorOut);
                }
            }

            if(const auto err = verifySortedIndex(t.stringPool, t.clipIndex,
                                                  t.clips.size(), errorOut);
               err != ImageVerifyError::Ok) {
                return err;
            }

            std::vector<std::uint8_t> seen; // Reused for each draw order.
            for(const auto &clip : t.clips) {
                if(clip.reserved != 0) {
                    return fail(ImageVerifyError::BadRecordReserved,
                                "clip reserved non-zero", errorOut);
                }
                if(!isValidString(t.stringPool, clip.owner) ||
                   !isValidString(t.stringPool, clip.label)) {
                    return fail(ImageVerifyError::BadStringRef,
                                "clip has invalid string ref", errorOut);
                }
                if(!isValidRange(clip.nodes, t.nodes.size()) ||
                   !isValidRange(clip.nodeIndex, t.nodeIndex.size()) ||
                   !isValidRange(clip.drawOrder, t.drawOrder.size()) ||
                   !isValidRange(clip.parameters, t.parameters.size()) ||
                   !isValidRange(clip.sourceCandidates, t.clipSources.size()) ||
                   !isValidRange(clip.frames, t.frames.size()) ||
                   !isValidRange(clip.masks, t.masks.size()) ||
                   !isValidRange(clip.particleSettings,
                                 t.particleSettings.size())) {
                    return fail(ImageVerifyError::BadRange,
                                "clip section range out of bounds", errorOut);
                }
                const std::size_t clipNodeCount =
                    clip.nodes.end - clip.nodes.first;
                if(clipNodeCount == 0 || clipNodeCount > kMaxClipNodes) {
                    return fail(ImageVerifyError::BadClipStructure,
                                "clip node count out of valid range", errorOut);
                }
                if(clip.defaultAxis < -1) {
                    return fail(ImageVerifyError::BadClipStructure,
                                "clip defaultAxis < -1", errorOut);
                }
                if(const auto err = verifySortedIndex(
                       t.stringPool,
                       t.nodeIndex.subspan(clip.nodeIndex.first,
                                           clip.nodeIndex.end -
                                               clip.nodeIndex.first),
                       clipNodeCount, errorOut);
                   err != ImageVerifyError::Ok) {
                    return err;
                }
                const std::size_t drawCount =
                    clip.drawOrder.end - clip.drawOrder.first;
                if(drawCount != 0) {
                    if(drawCount != clipNodeCount) {
                        return fail(
                            ImageVerifyError::BadDrawOrder,
                            "drawOrder length does not match clip nodes",
                            errorOut);
                    }
                    const auto order =
                        t.drawOrder.subspan(clip.drawOrder.first, drawCount);
                    if(order[0] != 0) {
                        return fail(ImageVerifyError::BadDrawOrder,
                                    "drawOrder[0] must be synthetic root 0",
                                    errorOut);
                    }
                    try {
                        seen.assign(clipNodeCount, 0u);
                    } catch(...) {
                        return fail(ImageVerifyError::BadDrawOrder,
                                    "drawOrder validation out of memory",
                                    errorOut);
                    }
                    for(const auto idx : order) {
                        if(idx >= clipNodeCount) {
                            return fail(
                                ImageVerifyError::BadDrawOrder,
                                "drawOrder entry out of clip node range",
                                errorOut);
                        }
                        if(seen[idx] != 0) {
                            return fail(
                                ImageVerifyError::BadDrawOrder,
                                "drawOrder contains duplicate node index",
                                errorOut);
                        }
                        seen[idx] = 1u;
                    }
                }
                const std::size_t clipParticleSettingsCount =
                    clip.particleSettings.end - clip.particleSettings.first;
                for(std::size_t localIdx = 0; localIdx < clipNodeCount;
                    ++localIdx) {
                    const auto &node = t.nodes[clip.nodes.first + localIdx];
                    if(!isValidString(t.stringPool, node.layerName)) {
                        return fail(ImageVerifyError::BadStringRef,
                                    "node layerName invalid", errorOut);
                    }
                    if(localIdx == 0) {
                        if(node.parentIndex != -1) {
                            return fail(ImageVerifyError::BadNodeHierarchy,
                                        "synthetic root parentIndex must be -1",
                                        errorOut);
                        }
                    } else {
                        if(node.parentIndex < 0 ||
                           static_cast<std::size_t>(node.parentIndex) >=
                               localIdx) {
                            return fail(ImageVerifyError::BadNodeHierarchy,
                                        "node parentIndex must precede child",
                                        errorOut);
                        }
                    }
                    for(const int op : node.transformOrder) {
                        if(op < 0 || op > 3) {
                            return fail(ImageVerifyError::BadEnumValue,
                                        "node transformOrder op out of range",
                                        errorOut);
                        }
                    }
                    if(node.particleSettingsIndex < -1 ||
                       (node.particleSettingsIndex >= 0 &&
                        static_cast<std::size_t>(node.particleSettingsIndex) >=
                            clipParticleSettingsCount)) {
                        return fail(ImageVerifyError::BadIndex,
                                    "node particleSettingsIndex out of range",
                                    errorOut);
                    }
                    if(!isRangeWithin(node.frames, clip.frames) ||
                       !isRangeWithin(node.masks, clip.masks)) {
                        return fail(ImageVerifyError::BadRange,
                                    "node range escapes parent clip", errorOut);
                    }
                    if(!isBoolByte(node.groundCorrection) ||
                       !isBoolByte(node.hasSource) ||
                       !isBoolByte(node.isStructuralGroup) ||
                       !isBoolByte(node.holdsFirstFrame)) {
                        return fail(ImageVerifyError::BadBoolByte,
                                    "node boolean byte invalid", errorOut);
                    }
                    if(!isZeroPad(node.pad)) {
                        return fail(ImageVerifyError::BadRecordReserved,
                                    "node pad non-zero", errorOut);
                    }
                }
                for(std::size_t i = clip.masks.first; i < clip.masks.end; ++i) {
                    const auto &mask = t.masks[i];
                    if(mask.reserved != 0) {
                        return fail(ImageVerifyError::BadRecordReserved,
                                    "mask reserved non-zero", errorOut);
                    }
                    if(!isValidString(t.stringPool, mask.label)) {
                        return fail(ImageVerifyError::BadStringRef,
                                    "mask label invalid", errorOut);
                    }
                    if(mask.node < -1 ||
                       (mask.node >= 0 &&
                        static_cast<std::size_t>(mask.node) >= clipNodeCount)) {
                        return fail(ImageVerifyError::BadIndex,
                                    "mask target node out of clip range",
                                    errorOut);
                    }
                }
                for(std::size_t i = clip.frames.first; i < clip.frames.end;
                    ++i) {
                    const auto &frame = t.frames[i];
                    if(frame.subMotionIndex != kInvalidIndex) {
                        const int target =
                            t.subMotions[frame.subMotionIndex].motionTarget;
                        if(target >= 0 &&
                           static_cast<std::size_t>(target) >= clipNodeCount) {
                            return fail(
                                ImageVerifyError::BadSubMotionTarget,
                                "sub-motion target node out of clip range",
                                errorOut);
                        }
                    }
                }
            }

            return ImageVerifyError::Ok;
        }

    } // namespace

    const char *imageVerifyErrorName(ImageVerifyError err) noexcept {
        switch(err) {
        case ImageVerifyError::Ok:
            return "ok";
        case ImageVerifyError::TooSmall:
            return "too small";
        case ImageVerifyError::TooLarge:
            return "too large";
        case ImageVerifyError::UnalignedBase:
            return "unaligned base pointer";
        case ImageVerifyError::BadMagic:
            return "bad magic";
        case ImageVerifyError::BadVersion:
            return "unsupported format version";
        case ImageVerifyError::BadByteOrder:
            return "unsupported byte order";
        case ImageVerifyError::BadHeaderSize:
            return "bad header size";
        case ImageVerifyError::BadTotalSize:
            return "bad total size";
        case ImageVerifyError::BadFlags:
            return "unknown flags";
        case ImageVerifyError::BadHeaderReserved:
            return "non-zero header reserved field";
        case ImageVerifyError::BadSectionCount:
            return "unexpected section count";
        case ImageVerifyError::FingerprintMismatch:
            return "source fingerprint mismatch";
        case ImageVerifyError::BadSectionDesc:
            return "invalid section descriptor";
        case ImageVerifyError::SectionOverlap:
            return "overlapping sections";
        case ImageVerifyError::BadChecksum:
            return "payload CRC-32C mismatch";
        case ImageVerifyError::BadStringPool:
            return "invalid string pool";
        case ImageVerifyError::BadStringRef:
            return "invalid string reference";
        case ImageVerifyError::BadSources:
            return "invalid sources table";
        case ImageVerifyError::BadSortedIndex:
            return "index section not strictly sorted";
        case ImageVerifyError::BadRange:
            return "range out of bounds";
        case ImageVerifyError::BadIndex:
            return "cross-table index out of bounds";
        case ImageVerifyError::BadBoolByte:
            return "invalid boolean byte";
        case ImageVerifyError::BadRecordReserved:
            return "non-zero record reserved or padding field";
        case ImageVerifyError::BadEnumValue:
            return "invalid enum value";
        case ImageVerifyError::BadClipStructure:
            return "invalid clip structure";
        case ImageVerifyError::BadNodeHierarchy:
            return "invalid node hierarchy";
        case ImageVerifyError::BadDrawOrder:
            return "invalid clip draw order";
        case ImageVerifyError::BadTimelineTrack:
            return "invalid timeline track";
        case ImageVerifyError::BadSubMotionTarget:
            return "sub-motion target node out of clip range";
        }
        return "unknown error";
    }

    ImageVerifyError
    verifyMotionImage(std::span<const std::uint8_t> bytes,
                      const ImageFingerprint *expectedFingerprint,
                      std::string *errorOut, ImageTables *tables) noexcept {
        if(bytes.size() < sizeof(ImageHeader)) {
            return fail(ImageVerifyError::TooSmall,
                        "image smaller than header", errorOut);
        }
        if(bytes.size() > kMaxImageBytes) {
            return fail(ImageVerifyError::TooLarge,
                        "image exceeds maximum size", errorOut);
        }
        if((reinterpret_cast<std::uintptr_t>(bytes.data()) %
            kSectionAlignment) != 0) {
            return fail(ImageVerifyError::UnalignedBase,
                        "image base address is not 8-byte aligned", errorOut);
        }

        ImageHeader header{};
        std::memcpy(&header, bytes.data(), sizeof(header));
        if(std::memcmp(header.magic, kImageMagic.data(), kImageMagic.size()) !=
           0) {
            return fail(ImageVerifyError::BadMagic, "bad image magic",
                        errorOut);
        }
        if(header.formatVersion != kImageFormatVersion) {
            return fail(ImageVerifyError::BadVersion,
                        "unsupported image format version", errorOut);
        }
        if(header.byteOrderTag != kImageByteOrderTag) {
            return fail(ImageVerifyError::BadByteOrder,
                        "unsupported byte order tag", errorOut);
        }
        if(header.headerSize != sizeof(ImageHeader)) {
            return fail(ImageVerifyError::BadHeaderSize,
                        "unexpected header size", errorOut);
        }
        if(header.totalSize != bytes.size()) {
            return fail(ImageVerifyError::BadTotalSize,
                        "totalSize does not match buffer size", errorOut);
        }
        if((header.flags & ~kImageKnownFlagsMask) != 0) {
            return fail(ImageVerifyError::BadFlags, "unknown header flags",
                        errorOut);
        }
        if(header.reserved0 != 0 || header.reserved1 != 0) {
            return fail(ImageVerifyError::BadHeaderReserved,
                        "header reserved fields must be zero", errorOut);
        }
        if(header.sectionCount != kSectionCount) {
            return fail(ImageVerifyError::BadSectionCount,
                        "unexpected section count", errorOut);
        }
        if(expectedFingerprint &&
           !fingerprintsEqual(header.sourceFingerprint, *expectedFingerprint)) {
            return fail(ImageVerifyError::FingerprintMismatch,
                        "source fingerprint mismatch", errorOut);
        }

        ImageTables bound;
        if(const auto err = bindSections(bytes, header, bound, errorOut);
           err != ImageVerifyError::Ok) {
            return err;
        }
        const auto payload = bytes.subspan(header.headerSize);
        if(computePayloadCrc32c(payload) != header.payloadCrc32) {
            return fail(ImageVerifyError::BadChecksum,
                        "payload CRC-32C mismatch", errorOut);
        }
        const auto err = verifyReferences(bound, errorOut);
        if(err == ImageVerifyError::Ok && tables) {
            *tables = bound;
        }
        return err;
    }

} // namespace motion::detail
