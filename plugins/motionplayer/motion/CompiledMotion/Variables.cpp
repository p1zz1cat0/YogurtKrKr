#include "Stages.h"

#include <algorithm>
#include <cmath>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#include "../../psb/PsbValueHelpers.h"

namespace motion::detail {

    namespace {

        using Dictionary = PSB::PSBView;

        std::string entryLabel(Dictionary dic) {
            return dictionaryString(dic, { "label", "name", "id" })
                .value_or(std::string{});
        }

        bool isEnabled(Dictionary dic) {
            // Missing "enabled" defaults to false.
            return dictionaryBool(dic, { "enabled" }).value_or(false);
        }

        template <typename Visit>
        void forEachEntry(Dictionary metadata, const char *key,
                          Visit &&visit) {
            int index = 0;
            for(const auto item : metadata[key].items()) {
                if(item.isDictionary()) {
                    visit(item, index);
                }
                ++index;
            }
        }

        double easeWeight(double easing) {
            if(easing > 0.0) {
                return easing + 1.0;
            }
            return easing < 0.0 ? 1.0 / (1.0 - easing) : 1.0;
        }

        class VariableCompiler {
        public:
            VariableCompiler(Dictionary metadata, ImageBuilder &builder) :
                _metadata(std::move(metadata)), _builder(builder) {}

            bool compile() {
                compileVariableList();
                bindControls("bustControl", 0, { "var_lr", "var_ud" });
                bindControls("hairControl", 1,
                             { "var_lr", "var_lrm", "var_ud" });
                bindControls("partsControl", 2,
                             { "var_lr", "var_lrm", "var_ud" });
                bindControls("loopControl", 3, { "var_loop" });
                bindControls("eyeControl", 4, { "label" });
                bindControls("eyebrowControl", 5, { "label" });
                compileRoutedGraphs("eyeControl");
                compileRoutedGraphs("eyebrowControl");
                bindControls("mouthControl", 6, { "label", "talkLabel" });
                bindControls("transitionControl", 7, { "label" });
                compileSelectors();
                compileClamps();
                compileMirrorList();
                compileInstantList();
                compileTimelines();
                orderFixedOutputs();
                flush();
                return _hasTimelineList;
            }

        private:
            struct TempSelector {
                std::uint32_t variable = 0;
                std::vector<SelectorOptionRecord> options;
            };

            struct TempTrack {
                std::uint32_t variable = 0;
                std::uint8_t instantVariable = 0;
                std::vector<TimelineFrameRecord> frames;
            };

            struct TempTimeline {
                StringRef label;
                double loopBegin = -1.0;
                double loopEnd = -1.0;
                double lastTime = -1.0;
                std::vector<TempTrack> tracks;
            };

            std::uint32_t variable(const std::string &label) {
                const auto [it, inserted] = _indexByLabel.try_emplace(
                    label, static_cast<std::uint32_t>(_variables.size()));
                if(inserted) {
                    auto &var = _variables.emplace_back();
                    var.label = _builder.internString(label);
                    _labels.push_back(label);
                    _variableFrames.emplace_back();
                    _controllerIndices.push_back(-1);
                }
                return it->second;
            }

            std::uint32_t listedVariable(const std::string &label) {
                const std::uint32_t id = variable(label);
                if(_variables[id].listed == 0) {
                    _variables[id].listed = 1;
                    _listedLabels.push_back(_variables[id].label);
                }
                return id;
            }

            void compileVariableList() {
                forEachEntry(_metadata, "variableList",
                             [this](Dictionary dic, int) {
                    const auto label = entryLabel(dic);
                    if(label.empty()) {
                        return;
                    }
                    const std::uint32_t id = listedVariable(label);
                    auto frames = compileVariableFrames(dic);
                    if(frames.empty()) {
                        return;
                    }
                    const auto [low, high] = std::minmax_element(
                        frames.begin(), frames.end(),
                        [](const VariableFrameRecord &a,
                           const VariableFrameRecord &b) {
                            return a.value < b.value;
                        });
                    _variables[id].minValue = low->value;
                    _variables[id].maxValue = high->value;
                    _variableFrames[id] = std::move(frames);
                });
            }

            std::vector<VariableFrameRecord>
            compileVariableFrames(Dictionary variableDic) {
                std::vector<VariableFrameRecord> frames;
                int index = 0;
                for(const auto item : variableDic["frameList"].items()) {
                    const auto fallbackLabel = std::to_string(index++);
                    if(item.isDictionary()) {
                        const auto label =
                            dictionaryString(item, { "label", "name", "id" })
                                .value_or(fallbackLabel);
                        const double value =
                            dictionaryNumber(item, { "frame", "f", "value" })
                                .value_or(0.0);
                        frames.push_back(
                            { _builder.internString(label), value });
                    } else if(const auto value = item.number()) {
                        frames.push_back(
                            { _builder.internString(fallbackLabel), *value });
                    }
                }
                return frames;
            }

            void bind(std::uint32_t id, std::int32_t type, std::int32_t index,
                      ControllerRole role) {
                _variables[id].controllerType = type;
                _variables[id].controllerRole = static_cast<std::uint8_t>(role);
                _controllerIndices[id] = index;
            }

            void bindControls(const char *list, std::int32_t type,
                              PsbKeys labelKeys) {
                forEachEntry(_metadata, list, [&](Dictionary dic, int index) {
                    if(!isEnabled(dic)) {
                        return;
                    }
                    for(const auto key : labelKeys) {
                        const auto label = dictionaryString(dic, { key });
                        if(!label || label->empty()) {
                            continue;
                        }
                        bind(listedVariable(*label), type, index,
                             key == "label" ? ControllerRole::Label
                                 : key == "talkLabel"
                                 ? ControllerRole::TalkLabel
                                 : ControllerRole::Other);
                    }
                });
            }

            // After emotedriver FUN_100118e0 / FUN_10011fb0: each eye/brow
            // entry carries "edge" ([a, b] ranges) and "node" (groups of
            // equal-shape points).
            void compileRoutedGraphs(const char *list) {
                forEachEntry(_metadata, list, [this](Dictionary dic, int) {
                    const auto label = dictionaryString(dic, { "label" });
                    if(!isEnabled(dic) || !label || label->empty()) {
                        return;
                    }
                    const auto edgeFirst = static_cast<std::uint32_t>(
                        _builder.routedEdges.size());
                    for(const auto edge : dic["edge"].items()) {
                        const auto pair = psbNumberList(edge);
                        if(pair && pair->size() == 2) {
                            _builder.routedEdges.push_back(
                                { (*pair)[0], (*pair)[1] });
                        }
                    }
                    const auto edgeEnd = static_cast<std::uint32_t>(
                        _builder.routedEdges.size());

                    const auto groupFirst = static_cast<std::uint32_t>(
                        _builder.routedNodeGroups.size());
                    for(const auto node : dic["node"].items()) {
                        if(auto group = psbNumberList(node)) {
                            const auto valFirst = static_cast<std::uint32_t>(
                                _builder.routedNodeValues.size());
                            _builder.routedNodeValues.insert(
                                _builder.routedNodeValues.end(), group->begin(),
                                group->end());
                            const auto valEnd = static_cast<std::uint32_t>(
                                _builder.routedNodeValues.size());
                            _builder.routedNodeGroups.push_back(
                                { valFirst, valEnd });
                        }
                    }
                    const auto groupEnd = static_cast<std::uint32_t>(
                        _builder.routedNodeGroups.size());

                    if(edgeFirst != edgeEnd || groupFirst != groupEnd) {
                        const auto graphIndex = static_cast<std::uint32_t>(
                            _builder.routedGraphs.size());
                        _builder.routedGraphs.push_back(
                            { { edgeFirst, edgeEnd },
                              { groupFirst, groupEnd } });
                        _variables[variable(*label)].routedGraphIndex =
                            graphIndex;
                    }
                });
            }

            void compileSelectors() {
                forEachEntry(_metadata, "selectorControl",
                             [this](Dictionary dic, int index) {
                    const auto label = entryLabel(dic);
                    if(label.empty()) {
                        return;
                    }
                    if(!isEnabled(dic)) {
                        if(const auto it = _indexByLabel.find(label);
                           it != _indexByLabel.end()) {
                            bind(it->second, -1, -1, ControllerRole::Other);
                        }
                        return;
                    }
                    const std::uint32_t id = listedVariable(label);
                    bind(id, 8, index, ControllerRole::Label);
                    TempSelector selector;
                    selector.variable = id;
                    forEachEntry(dic, "optionList",
                                 [&](Dictionary option, int) {
                        const auto optionLabel = entryLabel(option);
                        if(optionLabel.empty()) {
                            return;
                        }
                        SelectorOptionRecord rec;
                        rec.variable = variable(optionLabel);
                        rec.offValue =
                            dictionaryNumber(option, { "offValue" })
                                .value_or(0.0);
                        rec.onValue =
                            dictionaryNumber(option, { "onValue" })
                                .value_or(0.0);
                        selector.options.push_back(rec);
                    });
                    // The last entry of a repeated label wins.
                    std::uint32_t &slot = _variables[id].selectorIndex;
                    if(slot == kInvalidIndex) {
                        slot = static_cast<std::uint32_t>(_selectors.size());
                        _selectors.emplace_back();
                    }
                    _selectors[slot] = std::move(selector);
                });
            }

            void compileClamps() {
                forEachEntry(_metadata, "clampControl",
                             [this](Dictionary dic, int) {
                    if(!isEnabled(dic)) {
                        return;
                    }
                    const auto lrLabel =
                        dictionaryString(dic, { "var_lr" }).value_or("");
                    const auto udLabel =
                        dictionaryString(dic, { "var_ud" }).value_or("");
                    const bool hasLr = !lrLabel.empty();
                    const bool hasUd = !udLabel.empty();
                    const std::uint32_t lrId = hasLr ? variable(lrLabel) : 0u;
                    const std::uint32_t udId = hasUd ? variable(udLabel) : 0u;
                    const double minValue =
                        dictionaryNumber(dic, { "min" }).value_or(0.0);
                    const double maxValue =
                        dictionaryNumber(dic, { "max" }).value_or(0.0);
                    if(!hasLr || !hasUd ||
                       std::abs(maxValue - minValue) <= 0.0000001) {
                        return;
                    }
                    ClampRecord clamp;
                    clamp.type = static_cast<std::int32_t>(
                        dictionaryNumber(dic, { "type" }).value_or(0.0));
                    clamp.variableLr = lrId;
                    clamp.variableUd = udId;
                    clamp.minValue = minValue;
                    clamp.maxValue = maxValue;
                    _clamps.push_back(clamp);
                });
            }

            void compileMirrorList() {
                const auto list =
                    _metadata["mirrorControl"]["variableMatchList"];
                for(const auto item : list.items()) {
                    if(const auto label = psbString(item);
                       label && !label->empty()) {
                        _variables[variable(*label)].mirrored = 1;
                    }
                }
            }

            void compileInstantList() {
                for(const auto item :
                    _metadata["instantVariableList"].items()) {
                    const auto text = psbString(item);
                    const auto label = text ? *text : entryLabel(item);
                    if(!label.empty()) {
                        _instant.insert(listedVariable(label));
                    }
                }
            }

            void compileTimelines() {
                _hasTimelineList = _metadata["timelineControl"].isList();
                forEachEntry(_metadata, "timelineControl",
                             [this](Dictionary dic, int) {
                    const auto label = entryLabel(dic);
                    if(label.empty()) {
                        return;
                    }
                    const auto labelRef = _builder.internString(label);
                    const bool isDiff =
                        dictionaryBool(dic, { "diff" }).value_or(false);
                    if(isDiff) {
                        _builder.appendUniqueDiffTimelineLabel(labelRef);
                    } else {
                        _builder.appendUniqueMainTimelineLabel(labelRef);
                    }
                    TempTimeline timeline;
                    timeline.label = labelRef;
                    timeline.loopBegin =
                        dictionaryNumber(dic, { "loopBegin" }).value_or(-1.0);
                    timeline.loopEnd =
                        dictionaryNumber(dic, { "loopEnd" }).value_or(-1.0);
                    timeline.lastTime =
                        dictionaryNumber(dic, { "lastTime" }).value_or(-1.0);
                    forEachEntry(dic, "variableList",
                                 [&](Dictionary trackDic, int) {
                        const auto trackLabel = entryLabel(trackDic);
                        const bool hasVar = !trackLabel.empty();
                        const std::uint32_t varId =
                            hasVar ? variable(trackLabel) : 0u;
                        auto frames = compileTimelineFrames(trackDic);
                        if(!hasVar || frames.empty()) {
                            return;
                        }
                        TempTrack track;
                        track.variable = varId;
                        track.instantVariable =
                            _instant.count(track.variable) != 0 ? 1u : 0u;
                        timeline.lastTime =
                            std::max(timeline.lastTime, frames.back().time);
                        track.frames = std::move(frames);
                        timeline.tracks.push_back(std::move(track));
                    });
                    const auto [it, inserted] =
                        _timelineByLabel.try_emplace(label, _timelines.size());
                    if(inserted) {
                        _timelines.push_back(std::move(timeline));
                    } else {
                        _timelines[it->second] = std::move(timeline);
                    }
                });
            }

            static std::vector<TimelineFrameRecord>
            compileTimelineFrames(Dictionary track) {
                std::vector<TimelineFrameRecord> frames;
                forEachEntry(track, "frameList", [&](Dictionary dic, int) {
                    TimelineFrameRecord frame;
                    frame.time =
                        dictionaryNumber(dic, { "time" }).value_or(0.0);
                    const bool isTypeZero =
                        static_cast<int>(dictionaryNumber(dic, { "type" })
                                             .value_or(0.0)) == 0;
                    frame.isTypeZero = isTypeZero ? 1u : 0u;
                    const auto content = dic["content"];
                    if(!isTypeZero) {
                        frame.value = static_cast<float>(
                            dictionaryNumber(content, { "value" })
                                .value_or(0.0));
                        frame.easingWeight = easeWeight(
                            dictionaryNumber(content, { "easing" })
                                .value_or(0.0));
                    }
                    frames.push_back(frame);
                });
                return frames;
            }

            void orderFixedOutputs() {
                constexpr int kTypeOrder[] = { 0, 1, 2, 4, 3 }; // types 4 to 8
                constexpr int kRoleOrder[] = { 2, 0, 1 }; // ControllerRole
                std::vector<std::uint32_t> outputs;
                for(std::uint32_t id = 0;
                    id < static_cast<std::uint32_t>(_variables.size()); ++id) {
                    if(_variables[id].controllerType >= 4) {
                        outputs.push_back(id);
                    }
                }
                const auto rank = [&](std::uint32_t id) {
                    const auto &var = _variables[id];
                    return std::tuple{ kTypeOrder[var.controllerType - 4],
                                       _controllerIndices[id],
                                       kRoleOrder[var.controllerRole] };
                };
                std::sort(outputs.begin(), outputs.end(),
                          [&](std::uint32_t lhs, std::uint32_t rhs) {
                              const auto left = rank(lhs);
                              const auto right = rank(rhs);
                              return left != right
                                  ? left < right
                                  : _labels[lhs] < _labels[rhs];
                          });
                for(const auto id : outputs) {
                    if(_variables[id].controllerType == 6 &&
                       _variables[id].controllerRole ==
                           static_cast<std::uint8_t>(
                               ControllerRole::TalkLabel)) {
                        _talkInputs.push_back(id);
                    }
                }
                _fixedOutputs = std::move(outputs);
            }

            void flush() {
                _builder.selectors.reserve(_selectors.size());
                for(const auto &sel : _selectors) {
                    const auto first = static_cast<std::uint32_t>(
                        _builder.selectorOptions.size());
                    _builder.selectorOptions.insert(
                        _builder.selectorOptions.end(), sel.options.begin(),
                        sel.options.end());
                    const auto end = static_cast<std::uint32_t>(
                        _builder.selectorOptions.size());
                    _builder.selectors.push_back(
                        { sel.variable, 0u, { first, end } });
                }

                _builder.variables.reserve(_variables.size());
                _builder.variableIndex.reserve(_variables.size());
                for(std::uint32_t id = 0;
                    id < static_cast<std::uint32_t>(_variables.size()); ++id) {
                    const auto first = static_cast<std::uint32_t>(
                        _builder.variableFrames.size());
                    const auto &frames = _variableFrames[id];
                    _builder.variableFrames.insert(
                        _builder.variableFrames.end(), frames.begin(),
                        frames.end());
                    const auto end = static_cast<std::uint32_t>(
                        _builder.variableFrames.size());
                    auto var = _variables[id];
                    var.frames = { first, end };
                    _builder.variables.push_back(var);
                    _builder.variableIndex.push_back({ var.label, id, 0u });
                }
                _builder.sortAndDedupeIndex(_builder.variableIndex);

                _builder.timelines.reserve(_timelines.size());
                _builder.timelineIndex.reserve(_timelines.size());
                for(std::uint32_t id = 0;
                    id < static_cast<std::uint32_t>(_timelines.size()); ++id) {
                    const auto &tl = _timelines[id];
                    const auto trackFirst = static_cast<std::uint32_t>(
                        _builder.timelineTracks.size());
                    for(const auto &track : tl.tracks) {
                        const auto frameFirst = static_cast<std::uint32_t>(
                            _builder.timelineFrames.size());
                        _builder.timelineFrames.insert(
                            _builder.timelineFrames.end(), track.frames.begin(),
                            track.frames.end());
                        const auto frameEnd = static_cast<std::uint32_t>(
                            _builder.timelineFrames.size());
                        TimelineTrackRecord rec;
                        rec.variable = track.variable;
                        rec.instantVariable = track.instantVariable;
                        rec.frames = { frameFirst, frameEnd };
                        _builder.timelineTracks.push_back(rec);
                    }
                    const auto trackEnd = static_cast<std::uint32_t>(
                        _builder.timelineTracks.size());
                    _builder.timelines.push_back(
                        { tl.loopBegin, tl.loopEnd, tl.lastTime,
                          { trackFirst, trackEnd } });
                    _builder.timelineIndex.push_back({ tl.label, id, 0u });
                }
                _builder.sortAndDedupeIndex(_builder.timelineIndex);

                _builder.listedLabels = std::move(_listedLabels);
                _builder.fixedOutputs = std::move(_fixedOutputs);
                _builder.talkInputs = std::move(_talkInputs);
                _builder.clamps = std::move(_clamps);
            }

            Dictionary _metadata;
            ImageBuilder &_builder;
            bool _hasTimelineList = false;

            std::vector<VariableRecord> _variables;
            std::vector<std::string> _labels;
            std::vector<std::vector<VariableFrameRecord>> _variableFrames;
            std::vector<std::int32_t> _controllerIndices;
            std::unordered_map<std::string, std::uint32_t> _indexByLabel;
            std::vector<StringRef> _listedLabels;
            std::vector<std::uint32_t> _fixedOutputs;
            std::vector<std::uint32_t> _talkInputs;
            std::vector<TempSelector> _selectors;
            std::vector<ClampRecord> _clamps;
            std::vector<TempTimeline> _timelines;
            std::unordered_map<std::string, std::size_t> _timelineByLabel;
            std::unordered_set<std::uint32_t> _instant;
        };

    } // namespace

    bool compileVariablesToBuilder(Dictionary root, ImageBuilder &builder) {
        // metadata.base only identifies the default character and motion. The
        // control tables are siblings of base.
        const auto metadata = navigateDictionaryPath(root, "metadata");
        return metadata ? VariableCompiler(metadata, builder).compile()
                        : false;
    }

} // namespace motion::detail
