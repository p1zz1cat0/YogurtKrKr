#include "Stages.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "psbfile/PSBDocument.h"

namespace motion::detail {

    namespace {

        using PSB::PSBView;

        struct ClipSource {
            std::string_view owner;
            PSBView motion;
        };

        template <typename Visit>
        void forEachDictionary(PSBView list, Visit &&visit,
                               std::int32_t *skippedItems = nullptr) {
            for(const auto item : list.items()) {
                if(item.isDictionary()) {
                    visit(item);
                } else if(skippedItems) {
                    ++(*skippedItems);
                }
            }
        }

        // Shared clip enumeration rule for both compilation and lazy
        // getLayerMotion collection.
        template <typename Visit>
        void forEachClipSource(PSBView root, Visit &&visit) {
            const auto objects = root["object"];
            if(!objects.isDictionary()) {
                return;
            }
            for(const auto [owner, object] : objects.members()) {
                for(const auto [label, value] : object["motion"].members()) {
                    if(value.isDictionary()) {
                        visit(label, ClipSource{ owner, value });
                    }
                }
            }
        }

        // Typed access to one dictionary. A different value has no members.
        class Fields {
        public:
            explicit Fields(PSBView value) :
                _dictionary(value.isDictionary() ? value : PSBView{}) {}

            explicit operator bool() const {
                return static_cast<bool>(_dictionary);
            }

            [[nodiscard]] PSBView get(std::string_view key) const {
                return _dictionary[key];
            }
            [[nodiscard]] PSBView list(std::string_view key) const {
                const auto value = get(key);
                return value.isList() ? value : PSBView{};
            }
            [[nodiscard]] Fields child(std::string_view key) const {
                return Fields(get(key));
            }
            [[nodiscard]] std::string_view text(std::string_view key) const {
                return get(key).string().value_or(std::string_view{});
            }
            [[nodiscard]] std::optional<double>
            number(std::string_view key) const {
                return get(key).number();
            }
            template <typename Field>
            void read(std::string_view key, Field &field) const {
                if(const auto value = number(key)) {
                    field = static_cast<Field>(*value);
                }
            }
            void readBoolByte(std::string_view key, std::uint8_t &field) const {
                if(const auto value = number(key)) {
                    field = (*value != 0.0) ? 1u : 0u;
                }
            }

        private:
            PSBView _dictionary;
        };

        std::vector<double> numbers(PSBView list) {
            std::vector<double> result;
            const auto items = list.items();
            result.reserve(items.size());
            for(const auto item : items) {
                if(const auto value = item.number()) {
                    result.push_back(*value);
                }
            }
            return result;
        }

        Range32 appendDoubles(std::vector<double> &pool, PSBView list) {
            const auto first = static_cast<std::uint32_t>(pool.size());
            for(const auto item : list.items()) {
                if(const auto value = item.number()) {
                    pool.push_back(*value);
                }
            }
            return { first, static_cast<std::uint32_t>(pool.size()) };
        }

        void collectLayerViews(PSBView layer,
                               std::vector<PSBView> &outLayers) {
            outLayers.push_back(layer);
            forEachDictionary(layer["children"], [&](PSBView child) {
                collectLayerViews(child, outLayers);
            });
        }

        class FrameCompiler {
        public:
            FrameCompiler(PSBView root, ImageBuilder &builder) :
                _sources(root["source"]), _objects(root["object"]),
                _builder(builder) {}

            struct PendingTarget {
                std::uint32_t subMotionIndex = kInvalidIndex;
                std::string_view label;
            };
            std::vector<PendingTarget> targets;

            FrameRecord compile(const Fields &authored, const Fields &content,
                                std::int32_t nodeType) {
                FrameRecord frame;
                authored.read("time", frame.time);
                authored.read("type", frame.type);
                if(content) {
                    frame.visible = 1u;
                    compileContent(content, nodeType, frame);
                }
                return frame;
            }

        private:
            void compileContent(const Fields &content, std::int32_t nodeType,
                                FrameRecord &frame) {
                int mask = 0;
                content.read("mask", mask);
                const auto channel = [&](int bits, std::string_view key,
                                         auto &field) {
                    if(mask & bits) {
                        content.read(key, field);
                    }
                };
                compileSource(content, nodeType, frame);
                channel(0x1, "ox", frame.ox);
                channel(0x1, "oy", frame.oy);
                if(mask & 0x2) {
                    compilePosition(content, frame);
                }
                if(mask & 0x400) {
                    if(const auto opacity = content.number("opa")) {
                        frame.opacity = std::clamp(*opacity / 255.0, 0.0, 1.0);
                    }
                }
                if(mask & 0x4) {
                    content.readBoolByte("fx", frame.flipX);
                }
                if(mask & 0x8) {
                    content.readBoolByte("fy", frame.flipY);
                }
                channel(0x10, "angle", frame.angle);
                // Either zoom bit enables both axes.
                channel(0x60, "zx", frame.scaleX);
                channel(0x60, "zy", frame.scaleY);
                channel(0x80, "sx", frame.slantX);
                channel(0x100, "sy", frame.slantY);
                channel(0x20000, "bm", frame.blendMode);
                compileCurves(content, mask, frame);
                if(mask & 0x200) {
                    compileColors(content, frame);
                }
                if(mask & 0x2000000) {
                    compileMesh(content, frame);
                }
                if(mask & 0x80000) {
                    compileSubMotion(content, frame);
                }
                if(mask & 0x100000) {
                    compileParticle(content, frame);
                }
                frame.hasSync =
                    content.number("sync").value_or(0.0) != 0.0 ? 1u : 0u;
            }

            // dx_ PSBs address a frame source as a (bank, item) pair: `src`
            // names the bank and `icon` names the item. Join them into the
            // slash-separated reference of the plain family. Locate the item
            // to choose the prefix, because a bank name can also name an
            // object group.
            std::string sourceName(std::string_view src,
                                   std::string_view icon) const {
                std::string name(src);
                if(src.empty() || icon.empty() ||
                   src.find('/') != std::string_view::npos) {
                    return name;
                }
                name.append("/").append(icon);
                if(_sources[src]["icon"][icon]) {
                    return "src/" + name;
                }
                if(_objects[src]["motion"][icon]) {
                    return "motion/" + name;
                }
                return name;
            }

            std::int32_t sourceIndex(std::string_view src,
                                     std::string_view icon = {}) {
                const auto [known, isNew] =
                    _knownSources.try_emplace({ src, icon }, 0);
                if(isNew) {
                    const auto [it, added] = _sourceIndices.try_emplace(
                        sourceName(src, icon),
                        static_cast<std::int32_t>(_builder.sources.size()));
                    if(added) {
                        _builder.sources.push_back(
                            _builder.internString(it->first));
                    }
                    known->second = it->second;
                }
                return known->second;
            }

            void compileSource(const Fields &content, std::int32_t nodeType,
                               FrameRecord &frame) {
                constexpr std::uint64_t kSourceTypes = 0x1849;
                if(nodeType < 0 || nodeType >= 64 ||
                   !((kSourceTypes >> nodeType) & 1)) {
                    return;
                }
                const auto source = content.get("src");
                if(const auto name = source.string(); name && !name->empty()) {
                    frame.source = sourceIndex(*name, content.text("icon"));
                    return;
                }
                const auto motionFirst = static_cast<std::uint32_t>(
                    _builder.particleMotions.size());
                for(const auto item : source.items()) {
                    if(const auto name = item.string()) {
                        _builder.particleMotions.push_back(
                            static_cast<std::uint32_t>(sourceIndex(*name)));
                    }
                }
                const auto motionEnd = static_cast<std::uint32_t>(
                    _builder.particleMotions.size());
                if(motionFirst != motionEnd) {
                    frame.source = static_cast<std::int32_t>(
                        _builder.particleMotions[motionFirst]);
                    frame.particleIndex =
                        static_cast<std::uint32_t>(_builder.particles.size());
                    auto &payload = _builder.particles.emplace_back();
                    payload.motions = { motionFirst, motionEnd };
                }
            }

            static void compilePosition(const Fields &content,
                                        FrameRecord &frame) {
                const auto coord = content.get("coord");
                if(coord.isList()) {
                    double *const axes[] = { &frame.x, &frame.y, &frame.z };
                    const auto items = coord.items();
                    for(std::uint32_t i = 0; i < 3 && i < items.size(); ++i) {
                        if(const auto value = items[i].number()) {
                            *axes[i] = *value;
                        }
                    }
                } else if(const auto keyed = Fields(coord)) {
                    keyed.read("0", frame.x);
                    keyed.read("1", frame.y);
                    keyed.read("2", frame.z);
                }
            }

            static void compileColors(const Fields &content,
                                      FrameRecord &frame) {
                const auto packed = [](double value) {
                    return static_cast<std::uint32_t>(
                        static_cast<std::int64_t>(value));
                };
                const auto color = content.get("color");
                if(const auto corners = Fields(color)) {
                    static constexpr const char *kKeys[] = { "0", "1", "2",
                                                             "3" };
                    for(std::size_t i = 0; i < 4; ++i) {
                        if(const auto value = corners.number(kKeys[i])) {
                            frame.packedColors[i] = packed(*value);
                        }
                    }
                } else if(const auto value = color.number()) {
                    const auto fill = packed(*value);
                    for(std::size_t i = 0; i < 4; ++i) {
                        frame.packedColors[i] = fill;
                    }
                }
            }

            void compileBezier(const Fields &curve, Range32 &outX,
                               Range32 &outY) {
                const auto x = curve.list("x");
                const auto y = curve.list("y");
                if(!x || !y) {
                    return;
                }
                outX = appendDoubles(_builder.curveValues, x);
                outY = appendDoubles(_builder.curveValues, y);
            }

            void compileControlPoints(const Fields &curve,
                                      EasingCurvesRecord &rec) {
                const auto x = curve.list("x");
                const auto y = curve.list("y");
                const auto t = curve.list("t");
                if(!x || !y || !t) {
                    return;
                }
                rec.cpX = appendDoubles(_builder.curveValues, x);
                rec.cpY = appendDoubles(_builder.curveValues, y);
                rec.cpT = appendDoubles(_builder.curveValues, t);
                const auto segFirst = static_cast<std::uint32_t>(
                    _builder.splineSegments.size());
                for(const auto item : curve.get("s").items()) {
                    const Fields segment(item);
                    const auto sx =
                        appendDoubles(_builder.curveValues, segment.get("x"));
                    const auto sy =
                        appendDoubles(_builder.curveValues, segment.get("y"));
                    const auto sp =
                        appendDoubles(_builder.curveValues, segment.get("p"));
                    _builder.splineSegments.push_back(
                        { { sx.first, sx.end },
                          { sy.first, sy.end },
                          { sp.first, sp.end } });
                }
                rec.cpSegments = {
                    segFirst,
                    static_cast<std::uint32_t>(_builder.splineSegments.size()),
                };
            }

            void compileCurves(const Fields &content, int mask,
                               FrameRecord &frame) {
                const auto valuesMark = _builder.curveValues.size();
                const auto segsMark = _builder.splineSegments.size();
                EasingCurvesRecord rec;
                if(mask & 0x800) {
                    compileBezier(content.child("ccc"), rec.cccX, rec.cccY);
                }
                if(mask & 0x1000) {
                    compileBezier(content.child("acc"), rec.accX, rec.accY);
                }
                if(mask & 0x2000) {
                    compileBezier(content.child("zcc"), rec.zccX, rec.zccY);
                }
                if(mask & 0x4000) {
                    compileBezier(content.child("scc"), rec.sccX, rec.sccY);
                }
                compileControlPoints(content.child("cp"), rec);

                const bool empty = rec.cccX.first == rec.cccX.end &&
                    rec.accX.first == rec.accX.end &&
                    rec.zccX.first == rec.zccX.end &&
                    rec.sccX.first == rec.sccX.end &&
                    rec.cpT.first == rec.cpT.end;
                if(empty) {
                    // Roll back unused trailing entries so the image stays
                    // compact and deterministic.
                    _builder.curveValues.resize(valuesMark);
                    _builder.splineSegments.resize(segsMark);
                    return;
                }
                frame.curvesIndex =
                    static_cast<std::uint32_t>(_builder.curves.size());
                _builder.curves.push_back(rec);
            }

            // E-mote 3 uses "bp", older and compact files use "b". A mask bit
            // without points means the rest pose, not an absent channel.
            void compileMesh(const Fields &content, FrameRecord &frame) {
                const auto mesh = content.child("mesh");
                const auto list = mesh.list("bp");
                const auto points = numbers(list ? list : mesh.get("b"));
                auto patch = kRestMeshPatch;
                if(points.size() == patch.size()) {
                    std::copy(points.begin(), points.end(), patch.begin());
                }
                // All rest poses of the image share one patch.
                const bool rest =
                    std::memcmp(patch.data(), kRestMeshPatch.data(),
                                sizeof(patch)) == 0;
                if(rest && _restMesh != kInvalidIndex) {
                    frame.meshIndex = _restMesh;
                    return;
                }
                frame.meshIndex =
                    static_cast<std::uint32_t>(_builder.meshes.size());
                _builder.meshes.push_back(patch);
                if(rest) {
                    _restMesh = frame.meshIndex;
                }
            }

            void compileSubMotion(const Fields &content, FrameRecord &frame) {
                const auto authored = content.child("motion");
                if(!authored) {
                    return;
                }
                const auto index =
                    static_cast<std::uint32_t>(_builder.subMotions.size());
                auto &payload = _builder.subMotions.emplace_back();
                frame.subMotionIndex = index;
                payload.motionDt = 1;
                int mask = 0;
                authored.read("mask", mask);
                if(mask & 1)
                    authored.read("flags", payload.motionFlags);
                if(mask & 2)
                    authored.read("dt", payload.motionDt);
                if(mask & 4)
                    authored.readBoolByte("docmpl", payload.motionDocmpl);
                if(mask & 8)
                    authored.read("dofst", payload.motionDofst);
                if(mask & 16) {
                    targets.push_back({ index, authored.text("dtgt") });
                }
                authored.read("timeOffset", payload.motionTimeOffset);
            }

            void compileParticle(const Fields &content, FrameRecord &frame) {
                const auto authored = content.child("prt");
                if(!authored) {
                    return;
                }
                if(frame.particleIndex == kInvalidIndex) {
                    frame.particleIndex =
                        static_cast<std::uint32_t>(_builder.particles.size());
                    _builder.particles.emplace_back();
                }
                auto &payload = _builder.particles[frame.particleIndex];
                int mask = 0;
                authored.read("mask", mask);
                const auto range = [&](int bit, std::string_view low,
                                       std::string_view high, double &minimum,
                                       double &maximum) {
                    if(mask & bit) {
                        authored.read(low, minimum);
                        authored.read(high, maximum);
                    }
                };
                if(mask & 1)
                    authored.read("trigger", payload.prtTrigger);
                range(2, "fmin", "f", payload.prtFmin, payload.prtF);
                range(4, "vmin", "v", payload.prtVmin, payload.prtV);
                range(8, "amin", "a", payload.prtAmin, payload.prtA);
                range(16, "zmin", "z", payload.prtZmin, payload.prtZ);
                if(mask & 32)
                    authored.read("range", payload.prtRange);
            }

            PSBView _sources;
            PSBView _objects;
            ImageBuilder &_builder;
            std::uint32_t _restMesh = kInvalidIndex;
            std::unordered_map<std::string, std::int32_t> _sourceIndices{
                { "", 0 }
            };
            std::map<std::pair<std::string_view, std::string_view>,
                     std::int32_t>
                _knownSources;
        };

        class ClipCompiler {
        public:
            ClipCompiler(PSBView root, ImageBuilder &builder,
                         std::int32_t &skippedItems) :
                _builder(builder), _skippedItems(skippedItems),
                _frames(root, builder) {}

            void compile(std::string_view label,
                         const std::vector<ClipSource> &sources,
                         ScriptLayers *scriptLayers) {
                const auto clipIndex =
                    static_cast<std::uint32_t>(_builder.clips.size());
                ClipRecord clip;
                clip.label = _builder.internString(label);
                clip.owner = _builder.internString(sources.back().owner);
                _builder.clipIndex.push_back({ clip.label, clipIndex, 0u });

                _seenSources.clear();
                _nodeLabelMap.clear();
                _localNodeIndex.clear();
                _frames.targets.clear();

                if(scriptLayers) {
                    _layers = &scriptLayers->clips[std::string(label)];
                    _layers->emplace_back(); // Synthetic root.
                } else {
                    _layers = nullptr;
                }

                const Fields fields(sources.back().motion);
                fields.read("lastTime", clip.totalFrames);
                fields.read("loopTime", clip.loopTime);

                clip.parameters.first =
                    static_cast<std::uint32_t>(_builder.parameters.size());
                compileParameters(fields, clip.defaultAxis);
                clip.parameters.end =
                    static_cast<std::uint32_t>(_builder.parameters.size());

                clip.nodes.first =
                    static_cast<std::uint32_t>(_builder.nodes.size());
                clip.frames.first =
                    static_cast<std::uint32_t>(_builder.frames.size());
                clip.masks.first =
                    static_cast<std::uint32_t>(_builder.masks.size());
                clip.particleSettings.first = static_cast<std::uint32_t>(
                    _builder.particleSettings.size());
                clip.sourceCandidates.first =
                    static_cast<std::uint32_t>(_builder.clipSources.size());

                // Index 0 is a placeholder for the Player root node.
                NodeRecord syntheticRoot;
                syntheticRoot.frames = { clip.frames.first, clip.frames.first };
                syntheticRoot.masks = { clip.masks.first, clip.masks.first };
                _builder.nodes.push_back(syntheticRoot);
                _clipNodesFirst = clip.nodes.first;
                _clipParticleSettingsFirst = clip.particleSettings.first;

                for(const auto &source : sources) {
                    forEachDictionary(
                        source.motion["layer"],
                        [this](PSBView layer) { addNode(layer, 0); },
                        &_skippedItems);
                }

                clip.nodes.end =
                    static_cast<std::uint32_t>(_builder.nodes.size());
                clip.frames.end =
                    static_cast<std::uint32_t>(_builder.frames.size());
                clip.masks.end =
                    static_cast<std::uint32_t>(_builder.masks.size());
                clip.particleSettings.end = static_cast<std::uint32_t>(
                    _builder.particleSettings.size());
                clip.sourceCandidates.end =
                    static_cast<std::uint32_t>(_builder.clipSources.size());

                _builder.sortAndDedupeIndex(_localNodeIndex);
                clip.nodeIndex.first =
                    static_cast<std::uint32_t>(_builder.nodeIndex.size());
                _builder.nodeIndex.insert(_builder.nodeIndex.end(),
                                          _localNodeIndex.begin(),
                                          _localNodeIndex.end());
                clip.nodeIndex.end =
                    static_cast<std::uint32_t>(_builder.nodeIndex.size());

                resolveReferences(clip.masks);

                clip.drawOrder.first =
                    static_cast<std::uint32_t>(_builder.drawOrder.size());
                compileDrawOrder(fields, clip.nodes.end - clip.nodes.first);
                clip.drawOrder.end =
                    static_cast<std::uint32_t>(_builder.drawOrder.size());

                _builder.clips.push_back(clip);
            }

            void finish() {
                _builder.sortAndDedupeIndex(_builder.clipIndex);
                _builder.events = std::move(_events);
                _builder.events.insert(
                    _builder.events.end(),
                    std::make_move_iterator(_topLevelEvents.begin()),
                    std::make_move_iterator(_topLevelEvents.end()));
            }

        private:
            void compileParameters(const Fields &fields,
                                   std::int32_t &defaultAxis) {
                const auto add = [this](const Fields &authored) {
                    ParameterAxisRecord axis;
                    axis.id = _builder.internString(authored.text("id"));
                    axis.discretization =
                        authored.number("discretization").value_or(0.0) != 0.0
                        ? 1u
                        : 0u;
                    authored.read("rangeBegin", axis.rangeBegin);
                    authored.read("rangeEnd", axis.rangeEnd);
                    const double range = axis.rangeEnd - axis.rangeBegin;
                    const double division =
                        authored.number("division")
                            .value_or(range > 0.0 ? range : 1.0);
                    axis.rangeScale =
                        range != 0.0 && division > 0.0 ? division / range : 0.0;
                    _builder.parameters.push_back(axis);
                };
                if(const auto own = fields.child("parameterize")) {
                    add(own);
                    defaultAxis = 0;
                    return;
                }
                const auto start = _builder.parameters.size();
                forEachDictionary(
                    fields.get("parameter"),
                    [&](PSBView item) { add(Fields(item)); }, &_skippedItems);
                if(const auto axis = fields.number("parameterize")) {
                    // A negative axis is also outside of the table.
                    defaultAxis = *axis >= 0.0
                        ? static_cast<std::int32_t>(*axis)
                        : static_cast<std::int32_t>(_builder.parameters.size() -
                                                     start);
                }
            }

            void addNode(PSBView layer, std::int32_t parentIndex) {
                const auto globalIndex = _builder.nodes.size();
                const auto localIndex =
                    static_cast<std::uint32_t>(globalIndex - _clipNodesFirst);
                const Fields fields(layer);

                NodeRecord node;
                node.parentIndex = parentIndex;
                node.frames = {
                    static_cast<std::uint32_t>(_builder.frames.size()),
                    static_cast<std::uint32_t>(_builder.frames.size())
                };
                node.masks = {
                    static_cast<std::uint32_t>(_builder.masks.size()),
                    static_cast<std::uint32_t>(_builder.masks.size())
                };
                compileSettings(fields, node);

                if(_layers) {
                    _layers->push_back(layer);
                }
                const auto layerName = fields.text("label");
                if(!layerName.empty()) {
                    _nodeLabelMap[std::string(layerName)] =
                        static_cast<std::int32_t>(localIndex);
                    _localNodeIndex.push_back(
                        { node.layerName, localIndex, 0u });
                }

                const bool onlyEmptyFrames = compileFrames(fields, node);
                const auto children = fields.get("children");
                node.isStructuralGroup = (node.nodeType == 2 &&
                                          children.items().size() > 0 &&
                                          onlyEmptyFrames)
                    ? 1u
                    : 0u;
                _builder.nodes.push_back(node);

                forEachDictionary(
                    children,
                    [&](PSBView child) {
                        addNode(child, static_cast<std::int32_t>(localIndex));
                    },
                    &_skippedItems);
            }

            void compileSettings(const Fields &fields, NodeRecord &node) {
                node.layerName = _builder.internString(fields.text("label"));
                fields.read("type", node.nodeType);
                fields.read("coordinate", node.coordinateMode);
                fields.read("parameterize", node.parameterizeIndex);
                if(node.nodeType == 0) {
                    fields.read("objTriPriority", node.objTriPriority);
                }
                fields.read("inheritMask", node.inheritFlags);
                fields.readBoolByte("groundCorrection", node.groundCorrection);
                const auto order = numbers(fields.get("transformOrder"));
                for(std::size_t i = 0; i < 4 && i < order.size(); ++i) {
                    node.transformOrder[i] = static_cast<std::int32_t>(order[i]);
                }
                fields.read("meshTransform", node.meshType);
                fields.read("meshSyncChildMask", node.meshFlags);
                fields.read("meshDivision", node.meshDivision);
                fields.read("stencilType", node.stencilTypeBase);
                fields.read("shape", node.shapeType);
                fields.read("anchor", node.anchorType);
                fields.child("emoteEdit")
                    .read("priorDraw", node.forcedPriorDraw);
                if(node.nodeType == 4 || node.nodeType == 6) {
                    compileParticleSettings(fields, node);
                }
                if(node.nodeType == 12) {
                    node.masks.first =
                        static_cast<std::uint32_t>(_builder.masks.size());
                    const auto masks =
                        fields.get("stencilCompositeMaskLayerList");
                    for(const auto item : masks.items()) {
                        const auto label = item.string();
                        if(label && !label->empty()) {
                            _builder.masks.push_back(
                                { _builder.internString(*label), -1, 0u });
                        }
                    }
                    node.masks.end =
                        static_cast<std::uint32_t>(_builder.masks.size());
                }
            }

            void compileParticleSettings(const Fields &fields,
                                         NodeRecord &node) {
                node.particleSettingsIndex = static_cast<std::int32_t>(
                    _builder.particleSettings.size() -
                    _clipParticleSettingsFirst);
                ParticleSettingsRecord particle;
                fields.read("particle", particle.particleType);
                fields.read("particleMaxNum", particle.particleMaxNum);
                fields.read("particleAccelRatio", particle.particleAccelRatio);
                fields.readBoolByte("particleInheritAngle",
                                    particle.particleInheritAngle);
                fields.read("particleInheritVelocity",
                            particle.particleInheritVelocity);
                fields.read("particleFlyDirection",
                            particle.particleFlyDirection);
                fields.read("particleApplyZoomToVelocity",
                            particle.particleApplyZoomToVelocity);
                fields.readBoolByte("particleDeleteOutsideScreen",
                                    particle.particleDeleteOutside);
                fields.readBoolByte("particleTriVolume",
                                    particle.particleTriVolume);
                fields.read("particleCameraDamping",
                            particle.particleAccelRatio);
                _builder.particleSettings.push_back(particle);
            }

            bool compileFrames(const Fields &fields, NodeRecord &node) {
                const auto first =
                    static_cast<std::uint32_t>(_builder.frames.size());
                bool onlyEmpty = true;
                forEachDictionary(
                    fields.get("frameList"),
                    [&](PSBView item) {
                        const Fields authored(item);
                        const auto rawContent = authored.get("content");
                        const Fields content(rawContent);
                        const auto frame =
                            _frames.compile(authored, content, node.nodeType);
                        recordClipSource(frame.source);
                        if(frame.particleIndex != kInvalidIndex) {
                            const auto &prt =
                                _builder.particles[frame.particleIndex];
                            for(std::uint32_t i = prt.motions.first;
                                i < prt.motions.end; ++i) {
                                recordClipSource(static_cast<std::int32_t>(
                                    _builder.particleMotions[i]));
                            }
                        }
                        _builder.frames.push_back(frame);
                        if(!content.text("src").empty()) {
                            node.hasSource = 1u;
                        }
                        onlyEmpty &= !rawContent;
                        addEvents(content, frame, node);
                    },
                    &_skippedItems);
                const auto end =
                    static_cast<std::uint32_t>(_builder.frames.size());
                node.frames = { first, end };
                const std::uint32_t count = end - first;
                node.holdsFirstFrame =
                    (count == 2 && _builder.frames[first].type == 2 &&
                     _builder.frames[first + 1].type == 0)
                    ? 1u
                    : 0u;
                return onlyEmpty && count > 0;
            }

            void addEvents(const Fields &content, const FrameRecord &frame,
                           const NodeRecord &node) {
                const auto add = [&](EventRecord event) {
                    if(node.parentIndex == 0) {
                        _topLevelEvents.push_back(event);
                    }
                    _events.push_back(event);
                };
                if(const auto action = content.text("action");
                   !action.empty()) {
                    EventRecord ev;
                    ev.type = static_cast<std::uint8_t>(
                        CompiledEventType::Action);
                    ev.time = frame.time;
                    ev.action = _builder.internString(action);
                    ev.layer = node.layerName;
                    add(ev);
                }
                if(frame.hasSync != 0) {
                    EventRecord ev;
                    ev.type =
                        static_cast<std::uint8_t>(CompiledEventType::Sync);
                    ev.time = frame.time;
                    ev.layer = node.layerName;
                    add(ev);
                }
            }

            void resolveReferences(Range32 clipMasks) {
                const auto nodeOf = [this](std::string_view label) {
                    const auto it = _nodeLabelMap.find(std::string(label));
                    return it == _nodeLabelMap.end() ? -1 : it->second;
                };
                for(std::uint32_t i = clipMasks.first; i < clipMasks.end; ++i) {
                    auto &mask = _builder.masks[i];
                    mask.node = nodeOf(_builder.string(mask.label));
                }
                for(const auto &target : _frames.targets) {
                    _builder.subMotions[target.subMotionIndex].motionTarget =
                        nodeOf(target.label);
                }
            }

            void compileDrawOrder(const Fields &fields,
                                  std::uint32_t clipNodeCount) {
                const auto priorities = fields.get("priority").items();
                if(priorities.size() == 0 || clipNodeCount <= 1) {
                    return;
                }
                const auto layers = numbers(priorities[0]["content"]);
                const std::size_t count = clipNodeCount - 1;
                if(layers.size() != count) {
                    return;
                }
                std::vector<bool> seen(count, false);
                std::vector<std::uint32_t> order;
                order.reserve(count + 1);
                order.push_back(0u);
                for(auto it = layers.rbegin(); it != layers.rend(); ++it) {
                    if(!(*it >= 0) || *it >= static_cast<double>(count) ||
                       seen[static_cast<std::size_t>(*it)]) {
                        return;
                    }
                    seen[static_cast<std::size_t>(*it)] = true;
                    order.push_back(static_cast<std::uint32_t>(*it) + 1u);
                }
                _builder.drawOrder.insert(_builder.drawOrder.end(),
                                          order.begin(), order.end());
            }

            void recordClipSource(std::int32_t source) {
                if(source > 0 && _seenSources.insert(source).second) {
                    _builder.clipSources.push_back(
                        static_cast<std::uint32_t>(source));
                }
            }

            ImageBuilder &_builder;
            std::int32_t &_skippedItems;
            FrameCompiler _frames;
            std::uint32_t _clipNodesFirst = 0;
            std::uint32_t _clipParticleSettingsFirst = 0;
            std::unordered_set<std::int32_t> _seenSources;
            std::unordered_map<std::string, std::int32_t> _nodeLabelMap;
            std::vector<LabelIndexEntry> _localNodeIndex;
            std::vector<PSBView> *_layers = nullptr;
            std::vector<EventRecord> _events;
            std::vector<EventRecord> _topLevelEvents;
        };

    } // namespace

    void compileClipsToBuilder(PSBView root, ImageBuilder &builder,
                               ScriptLayers *scriptLayers,
                               std::int32_t &skippedItems) {
        ClipCompiler compiler(root, builder, skippedItems);
        // The labels keep the order of their first motion.
        std::vector<std::pair<std::string_view, std::vector<ClipSource>>> clips;
        std::unordered_map<std::string_view, std::size_t> clipOfLabel;
        forEachClipSource(root, [&](std::string_view label, ClipSource source) {
            const auto [it, added] =
                clipOfLabel.try_emplace(label, clips.size());
            if(added) {
                clips.push_back({ label, {} });
            }
            clips[it->second].second.push_back(source);
        });
        for(const auto &[label, sources] : clips) {
            compiler.compile(label, sources, scriptLayers);
        }
        compiler.finish();
    }

    std::vector<PSBView> collectClipScriptLayers(PSBView root,
                                                 std::string_view clipLabel) {
        std::vector<PSBView> layers;
        if(clipLabel.empty()) {
            return layers;
        }
        bool found = false;
        forEachClipSource(root, [&](std::string_view label, ClipSource source) {
            if(label != clipLabel) {
                return;
            }
            if(!found) {
                layers.emplace_back(); // Synthetic root at index 0.
                found = true;
            }
            forEachDictionary(source.motion["layer"], [&](PSBView layer) {
                collectLayerViews(layer, layers);
            });
        });
        return layers;
    }

} // namespace motion::detail
