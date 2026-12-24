// PlayerVariable.cpp — variable/eval-result/parameter bindings
#include "PlayerInternal.h"
#include "ncbind.hpp"

using namespace motion::internal;

namespace {
    float variableEaseWeight(double ease) {
        if(ease > 0.0) {
            return static_cast<float>(ease + 1.0);
        }
        if(ease < 0.0) {
            return static_cast<float>(1.0 / (1.0 - ease));
        }
        return 1.0f;
    }

    // The part after the last "::", else after the last '/', else empty.
    std::string lastScopeSegment(std::string_view label) {
        if(const auto scope = label.rfind("::");
           scope != std::string_view::npos) {
            return std::string(label.substr(scope + 2));
        }
        const auto slash = label.rfind('/');
        return slash == std::string_view::npos
            ? std::string{}
            : std::string(label.substr(slash + 1));
    }

    double normalizeParameterValue(
        const motion::detail::ParameterAxisRecord &axis, double rawValue) {
        const double range = axis.rangeEnd - axis.rangeBegin;
        if(range == 0.0 || axis.rangeScale == 0.0) {
            return 0.0;
        }
        double value = axis.discretization
            ? static_cast<double>(static_cast<int>(rawValue))
            : rawValue;
        const double lo = std::min(axis.rangeBegin, axis.rangeEnd);
        const double hi = std::max(axis.rangeBegin, axis.rangeEnd);
        value = std::clamp(value, lo, hi);
        return (value - axis.rangeBegin) * axis.rangeScale;
    }

} // anonymous namespace

namespace motion {
    void Player::bindParameterAxes(const detail::CompiledMotion &motion,
                                   const detail::ClipRecord &clip,
                                   bool emoteLike) {
        auto &space = *_runtime->variables.space;
        auto &entries = _runtime->parameterEntries;
        const auto parameters = motion.clipParameters(clip);
        entries.clear();
        entries.reserve(parameters.size());
        for(const auto &axis : parameters) {
            const auto id = motion.string(axis.id);
            entries.push_back(
                { &axis, space.slot(std::string(id)),
                  space.slot(lastScopeSegment(id)),
                  normalizeParameterValue(axis, 0.0) });
        }
        // E-mote clips use the first axis when no axis is authored, and ignore
        // an axis outside of the table. Other clips keep it: it hides the
        // nodes.
        int axis = clip.defaultAxis;
        const int count = static_cast<int>(entries.size());
        if(emoteLike) {
            axis = count == 0 || axis >= count ? -1 : std::max(axis, 0);
        }
        _runtime->defaultParameterAxis = axis;
    }

    // The raw input of one parameter axis. Each step tests the id, then its
    // last scope segment.
    double Player::parameterInput(
        const detail::MotionParameterEntry &entry) const {
        const auto lookup = [&entry](const detail::SlotValues &values) {
            const auto *value = values.find(entry.slot);
            return value ? value : values.find(entry.suffixSlot);
        };

        // The root Player owns the file-level variable table. The evaluated
        // value wins over the requested value: the LR/UD clamp projection
        // changes only the evaluated value, and the node axes must follow it.
        const auto &root = rootPlayer();
        const auto &rootVariables = root._runtime->variables;
        if(const auto *value = lookup(rootVariables.evaluated)) {
            return *value;
        }
        if(const auto *value = lookup(rootVariables.requested)) {
            return *value;
        }

        const bool emoteLike = detail::isEmoteLikeMotion(*root._runtime);
        if(emoteLike) {
            // Prefer values that a parent passed down, so a seeded zero of a
            // nested Player cannot hide them.
            for(const auto *player = this; player;
                player = player->_parentPlayer) {
                if(const auto *value =
                       lookup(player->_runtime->variables.inherited)) {
                    return *value;
                }
            }
        }
        for(const auto *player = this; player != &root;
            player = player->_parentPlayer) {
            const auto &variables = player->_runtime->variables;
            const auto &first =
                emoteLike ? variables.evaluated : variables.requested;
            const auto &second =
                emoteLike ? variables.requested : variables.evaluated;
            if(const auto *value = lookup(first)) {
                return *value;
            }
            if(const auto *value = lookup(second)) {
                return *value;
            }
        }
        return 0.0;
    }

    void Player::syncParameterEntriesFromVariables() {
        for(auto &entry : _runtime->parameterEntries) {
            if(entry.slot >= 0) {
                entry.value =
                    normalizeParameterValue(*entry.axis, parameterInput(entry));
            }
        }
    }

    const Player &Player::rootPlayer() const {
        const auto *player = this;
        while(player->_parentPlayer) {
            player = player->_parentPlayer;
        }
        return *player;
    }

    void Player::setVariable(ttstr label, double value, double transition,
                             double ease) {
        requestVariable(_runtime->variables.space->slot(detail::narrow(label)),
                        value, transition, variableEaseWeight(ease));
    }

    // Talk inputs read as 0. NEKOPARA lip sync (custom.tjs EmoteTalkPlugin ->
    // Action.tjs CopyValueAction) captures initValue = getVariable at voice
    // start and restores it at the end; a click-skip runs stopAction, which
    // writes the read-back value again. Returning the live talk level froze
    // the mouth open on skip and poisoned the next line's initValue.
    double Player::getVariable(ttstr label) {
        ensureMotionLoaded();
        const int slot =
            _runtime->variables.space->slot(detail::narrow(label));
        return slot < 0 || isTalkInput(slot) ? 0.0 : requestedValue(slot);
    }

    bool Player::isTalkInput(int slot) const {
        const auto *authored = _runtime->variables.authored(slot);
        return authored && authored->controllerType == 6 &&
            authored->controllerRole ==
                static_cast<std::uint8_t>(detail::ControllerRole::TalkLabel);
    }

    double Player::requestedValue(int slot) const {
        const auto &variables = _runtime->variables;
        if(const auto *value = variables.requested.find(slot)) {
            return *value;
        }
        const auto *authored = variables.authored(slot);
        if(!authored || isTalkInput(slot) || !variables.motion) {
            return 0.0;
        }
        const auto frames = variables.motion->variableFrames(*authored);
        return !frames.empty() ? frames.front().value : 0.0;
    }

    tjs_int Player::countVariables() {
        ensureMotionLoaded();
        return _runtime->activeMotion
            ? static_cast<tjs_int>(
                  _runtime->activeMotion->compiled->listedLabels().size())
            : 0;
    }

    ttstr Player::getVariableLabelAt(tjs_int idx) {
        ensureMotionLoaded();
        if(!_runtime->activeMotion) {
            return {};
        }
        const auto &compiled = *_runtime->activeMotion->compiled;
        const auto labels = compiled.listedLabels();
        if(idx < 0 || static_cast<size_t>(idx) >= labels.size()) {
            return {};
        }
        return detail::widen(compiled.string(labels[static_cast<size_t>(idx)]));
    }

    tjs_int Player::countVariableFrameAt(tjs_int idx) {
        const auto label = getVariableLabelAt(idx);
        if(label.IsEmpty()) {
            return 0;
        }
        const auto frames = getVariableFrameList(label);
        return getObjectCount(frames);
    }

    const detail::VariableFrameRecord *
    Player::variableFrameAt(tjs_int idx, tjs_int frameIdx) {
        const auto label = getVariableLabelAt(idx);
        const auto *variable = authoredVariable(label);
        if(!variable || frameIdx < 0 || !_runtime->activeMotion) {
            return nullptr;
        }
        const auto frames =
            _runtime->activeMotion->compiled->variableFrames(*variable);
        return static_cast<size_t>(frameIdx) < frames.size()
            ? &frames[static_cast<size_t>(frameIdx)]
            : nullptr;
    }

    const detail::VariableRecord *
    Player::authoredVariable(const ttstr &label) {
        ensureMotionLoaded();
        return _runtime->activeMotion
            ? _runtime->activeMotion->compiled->findVariable(
                  detail::narrow(label))
            : nullptr;
    }

    ttstr Player::getVariableFrameLabelAt(tjs_int idx, tjs_int frameIdx) {
        const auto *frame = variableFrameAt(idx, frameIdx);
        return frame && _runtime->activeMotion
            ? detail::widen(
                  _runtime->activeMotion->compiled->string(frame->label))
            : ttstr{};
    }

    double Player::getVariableFrameValueAt(tjs_int idx, tjs_int frameIdx) {
        const auto *frame = variableFrameAt(idx, frameIdx);
        return frame ? frame->value : 0.0;
    }

    tTJSVariant Player::getVariableRange(ttstr label) {
        const auto *variable = authoredVariable(label);
        if(!variable || !_runtime->activeMotion ||
           _runtime->activeMotion->compiled->variableFrames(*variable)
               .empty()) {
            return {};
        }
        return detail::makeArray({ tTJSVariant(variable->minValue),
                                   tTJSVariant(variable->maxValue) });
    }

    tTJSVariant Player::getVariableFrameList(ttstr label) {
        std::vector<tTJSVariant> frames;
        if(const auto *variable = authoredVariable(label);
           variable && _runtime->activeMotion) {
            const auto &compiled = *_runtime->activeMotion->compiled;
            for(const auto &frame : compiled.variableFrames(*variable)) {
                frames.push_back(detail::makeDictionary({
                    { "label", detail::widen(compiled.string(frame.label)) },
                    { "frame", frame.value },
                    { "value", frame.value },
                }));
            }
        }
        return detail::makeArray(frames);
    }

    tjs_error Player::setVariableCompatMethod(tTJSVariant *, tjs_int numparams,
                                              tTJSVariant **param,
                                              iTJSDispatch2 *objthis) {
        auto *self =
            ncbInstanceAdaptor<Player>::GetNativeInstance(objthis, true);
        if(!self) {
            return TJS_E_INVALIDOBJECT;
        }
        if(numparams < 2 || !param[0] || !param[1]) {
            return TJS_E_INVALIDPARAM;
        }

        // Raw callback form: setVariable(label, value, mode = 0). Unlike the
        // C++ overload, it bypasses the controllers. The mode has no effect.
        auto &variables = self->_runtime->variables;
        variables.write(variables.space->slot(detail::narrow(ttstr(*param[0]))),
                        param[1]->AsReal());
        return TJS_S_OK;
    }

} // namespace motion
