// PlayerControllers.cpp — E-mote controller inputs, stepping, and publication
#include "PlayerInternal.h"

using namespace motion::internal;

namespace {

    void projectClampPair(int type, double &lrNorm, double &udNorm) {
        if(lrNorm == 0.0 || udNorm == 0.0) {
            return;
        }
        if(type == 1) {
            const double radius = std::sqrt(lrNorm * lrNorm + udNorm * udNorm);
            if(radius > 1.0) {
                const double angle = std::atan2(udNorm, lrNorm);
                lrNorm = std::cos(angle);
                udNorm = std::sin(angle);
            }
            return;
        }
        double ratio = std::abs(lrNorm / udNorm);
        if(ratio > 1.0) {
            ratio = 1.0 / ratio;
        }
        const double invLen = 1.0 / std::sqrt(ratio * ratio + 1.0);
        const double projX = lrNorm * invLen;
        const double projY = udNorm * invLen;
        const double projLen = std::sqrt(projX * projX + projY * projY);
        if(projLen > 0.0) {
            const double scale = (1.0 - std::cos(ratio * 1.57079633)) *
                    ((std::sin(projLen * 1.57079633) / projLen) - 1.0) +
                1.0;
            lrNorm = projX * scale;
            udNorm = projY * scale;
        }
    }

    bool isOwned(const std::vector<std::uint8_t> &owned, int slot) {
        return static_cast<std::size_t>(slot) < owned.size() &&
            owned[static_cast<std::size_t>(slot)];
    }

} // namespace

namespace motion {

    // --- Controller input ---

    void Player::requestVariable(int slot, double value, double transition,
                                 double easeWeight) {
        if(slot < 0) {
            return;
        }
        auto &variables = _runtime->variables;
        const auto *authored = variables.authored(slot);
        const int type = authored ? authored->controllerType : -1;
        if(type < 0) {
            // Labels without a controller have no animator queue.
            variables.write(slot, value);
            return;
        }
        if(type < detail::VariableState::kFirstAnimatedType) {
            return; // the physics step owns these labels
        }
        if(type == 4 && requestEye(slot, value, transition, easeWeight)) {
            return;
        }
        if(type == 5 &&
           authored->routedGraphIndex != detail::kInvalidIndex) {
            requestRoutedEyebrow(slot, *authored, value, transition,
                                 easeWeight);
            return;
        }
        if(type == 6 &&
           authored->controllerRole ==
               static_cast<std::uint8_t>(detail::ControllerRole::Label)) {
            variables.eraseAnimators(slot);
            variables.write(slot, static_cast<int>(value));
            return;
        }
        if(type == 8 && authored->selectorIndex != detail::kInvalidIndex &&
           variables.motion) {
            requestSelection(
                variables.motion->selectors()[authored->selectorIndex],
                static_cast<int>(value), transition, easeWeight);
            return;
        }
        animateController(type, slot, requestedValue(slot), value, transition,
                          easeWeight);
    }

    void Player::animateController(int type, int slot, double current,
                                   double target, double transition,
                                   double easeWeight) {
        auto &variables = _runtime->variables;
        auto &animator = (*variables.animatorsOfType(type))[slot].linear;
        // A new request replaces the queue.
        animator.hold(static_cast<float>(current));
        animator.move(static_cast<float>(target), transition, easeWeight);
        variables.write(slot,
                        transition > 0.0 ? animator.currentValue : target);
    }

    bool Player::requestEye(int slot, double value, double transition,
                            double easeWeight) {
        if(!hasLiveControllerState()) {
            return false;
        }
        const auto &slots = _controllerState->eyeSlots;
        const auto it = std::find(slots.begin(), slots.end(), slot);
        if(it == slots.end()) {
            return false;
        }
        _controllerState->eyes[static_cast<size_t>(it - slots.begin())].set(
            static_cast<float>(value), static_cast<float>(transition),
            static_cast<float>(easeWeight), false);
        // The next eye step publishes the value.
        (void)_runtime->variables.outputs[slot];
        return true;
    }

    // An eyebrow with an edge/node graph walks the graph from its own value.
    void Player::requestRoutedEyebrow(int slot,
                                      const detail::VariableRecord &authored,
                                      double value, double transition,
                                      double easeWeight) {
        auto &variables = _runtime->variables;
        auto &animator = (*variables.animatorsOfType(5))[slot];
        if(!animator.routed) {
            animator.routed.emplace(
                variables.motion->routedGraph(authored.routedGraphIndex),
                static_cast<float>(requestedValue(slot)));
        }
        animator.routed->set(static_cast<float>(value),
                             static_cast<float>(transition),
                             static_cast<float>(easeWeight), false);
        animator.linear.hold(animator.routed->value());
        variables.write(slot, transition <= 0.0
                                  ? value
                                  : static_cast<double>(
                                        animator.linear.currentValue));
    }

    // Snap the selector, then move each option to its on or off value.
    void Player::requestSelection(const detail::SelectorRecord &selector,
                                  int selected, double transition,
                                  double easeWeight) {
        auto &variables = _runtime->variables;
        const int selectorSlot =
            variables.slotOf(static_cast<int>(selector.variable));
        variables.eraseAnimators(selectorSlot);
        variables.write(selectorSlot, selected);

        const auto owned = differenceOwnedSlots();
        const auto options = variables.motion->selectorOptions(selector);
        for(size_t i = 0; i < options.size(); ++i) {
            const auto &option = options[i];
            const int slot =
                variables.slotOf(static_cast<int>(option.variable));
            if(isOwned(owned, slot)) {
                continue;
            }
            const double target = static_cast<int>(i) == selected
                ? option.onValue
                : option.offValue;
            const auto *published = variables.evaluated.find(slot);
            const double current =
                published ? *published : requestedValue(slot);
            const double range = std::abs(option.onValue - option.offValue);
            const double scaledTransition =
                transition > 0.0 && range > 0.0000001
                ? std::abs(target - current) / range * transition
                : 0.0;
            animateController(8, slot, current, target, scaledTransition,
                              easeWeight);
        }
    }

    // Selector state changes only on explicit events. A sweep in each frame
    // would erase live diff-timeline contributions.
    void Player::syncSelectorControls() {
        auto &variables = _runtime->variables;
        if(!variables.motion) {
            return;
        }
        const auto owned = differenceOwnedSlots();
        for(const auto &selector : variables.motion->selectors()) {
            const int selectorSlot =
                variables.slotOf(static_cast<int>(selector.variable));
            // A diff-timeline track that drives the selector owns its value.
            if(isOwned(owned, selectorSlot)) {
                continue;
            }
            variables.forget(selectorSlot);
            for(const auto &option :
                variables.motion->selectorOptions(selector)) {
                const int slot =
                    variables.slotOf(static_cast<int>(option.variable));
                if(!isOwned(owned, slot)) {
                    variables.forget(slot);
                }
            }
            if(_selectorEnabled) {
                requestVariable(selectorSlot, 0.0, 0.0, 1.0);
            }
        }
    }

    // --- Per-frame stepping and publication ---

    // Slots that a playing difference timeline adds to. Empty when no such
    // timeline plays.
    std::vector<std::uint8_t> Player::differenceOwnedSlots() const {
        std::vector<std::uint8_t> owned;
        if(!_runtime->activeMotion) {
            return owned;
        }
        const auto &compiled = *_runtime->activeMotion->compiled;
        for(const auto &label : _runtime->playingTimelineLabels) {
            const auto it = _runtime->timelines.find(label);
            if(it == _runtime->timelines.end() ||
               !detail::ownsDifferenceTracks(it->second)) {
                continue;
            }
            for(const auto &track :
                compiled.timelineTracks(*it->second.control)) {
                if(track.instantVariable) {
                    continue;
                }
                const auto slot = static_cast<size_t>(
                    _runtime->variables.slotOf(static_cast<int>(track.variable)));
                if(slot >= owned.size()) {
                    owned.resize(slot + 1);
                }
                owned[slot] = 1;
            }
        }
        return owned;
    }

    void Player::stepControllers(double dt,
                                 const std::vector<std::uint8_t> &owned) {
        auto &variables = _runtime->variables;
        float remaining = static_cast<float>(dt);
        do {
            const float step = std::min(remaining, 1.1f);
            stepEyeControllers(step);
            for(const int type : detail::VariableState::kAnimatorStepOrder) {
                for(auto &[slot, animator] : *variables.animatorsOfType(type)) {
                    animator.step(step);
                    variables.write(slot, animator.linear.currentValue);
                }
            }
            publishFixedControllers(owned);
            remaining -= step;
        } while(remaining > 0.0f);
    }

    void Player::publishFixedControllers(
        const std::vector<std::uint8_t> &owned) {
        auto &variables = _runtime->variables;
        if(!variables.motion) {
            return;
        }
        for(const auto id : variables.motion->fixedOutputs()) {
            const int slot = variables.slotOf(static_cast<int>(id));
            // The animator step published the base of a diff-owned label.
            if(isOwned(owned, slot)) {
                continue;
            }
            const int type =
                variables.motion->variables()[id].controllerType;
            const auto *animator = variables.animatorsOfType(type)->find(slot);
            if(!animator) {
                animator = variables.findAnimator(slot);
            }
            variables.write(slot, animator ? animator->linear.currentValue
                                           : requestedValue(slot));
        }
    }

    // Build the display-side values. The requested values do not change, so a
    // script getVariable/setVariable round trip does not fold an offset into
    // the base.
    void Player::applyEvalResultPostProcess(
        const std::vector<std::uint8_t> &owned) {
        auto &variables = _runtime->variables;
        // Until the last loop, pendingDiff holds the base value.
        for(auto &[slot, output] : variables.outputs) {
            const auto *base = variables.requested.find(slot);
            output.pendingDiff =
                base ? *base : output.value - output.pendingDiff;
            output.value = output.pendingDiff;
        }
        addDifferenceContributions();
        for(auto &[slot, output] : variables.outputs) {
            output.pendingDiff = output.value - output.pendingDiff;
            variables.evaluated.set(slot, isMirrored(slot) ? -output.value
                                                           : output.value);
        }

        applyClampControls(owned);
        publishTalkInput();
    }

    void Player::addDifferenceContributions() {
        auto &variables = _runtime->variables;
        if(!_runtime->activeMotion) {
            return;
        }
        const auto &compiled = *_runtime->activeMotion->compiled;
        for(const auto &label : _runtime->playingTimelineLabels) {
            const auto it = _runtime->timelines.find(label);
            if(it == _runtime->timelines.end() || !it->second.control ||
               (it->second.flags & 2) == 0) {
                continue;
            }
            const auto &state = it->second;
            const auto tracks = compiled.timelineTracks(*state.control);
            const size_t count =
                std::min(tracks.size(), state.trackAnimators.size());
            for(size_t i = 0; i < count; ++i) {
                if(tracks[i].instantVariable) {
                    continue;
                }
                if(auto *output = variables.outputs.find(
                       variables.slotOf(static_cast<int>(tracks[i].variable)))) {
                    output->value += static_cast<double>(
                                         state.trackAnimators[i].currentValue) *
                        state.blendRatio;
                }
            }
        }
    }

    bool Player::isMirrored(int slot) const {
        if(!_mirrorEvalEnabled) {
            return false;
        }
        const auto *authored = _runtime->variables.authored(slot);
        return authored && authored->mirrored;
    }

    // The projection changes only the evaluated values. NEKOPARA After reads
    // face_eye_LR/UD and head_LR/UD back with getVariable() and re-issues the
    // pose it asked for, so a clamped read-back made the motion restart one
    // frame after it started.
    void Player::applyClampControls(const std::vector<std::uint8_t> &owned) {
        auto &variables = _runtime->variables;
        if(!variables.motion) {
            return;
        }
        const auto displayValue = [&](int slot) {
            const auto *value = variables.evaluated.find(slot);
            return value ? *value : requestedValue(slot);
        };
        for(const auto &clamp : variables.motion->clamps()) {
            const int slotLr =
                variables.slotOf(static_cast<int>(clamp.variableLr));
            const int slotUd =
                variables.slotOf(static_cast<int>(clamp.variableUd));
            // Diff-owned pairs skip the disc projection: a scenario pose at
            // the range edge plus a ±10 sway sits outside [-30,30], and the
            // projection scaled BOTH components every frame, suppressing the
            // breathing bob whenever the left-right sway ran concurrently.
            if(isOwned(owned, slotLr) || isOwned(owned, slotUd)) {
                continue;
            }
            const double range = clamp.maxValue - clamp.minValue;
            double lrNorm =
                ((displayValue(slotLr) - clamp.minValue) / range) * 2.0 - 1.0;
            double udNorm =
                ((displayValue(slotUd) - clamp.minValue) / range) * 2.0 - 1.0;
            projectClampPair(clamp.type, lrNorm, udNorm);

            const double lr = clamp.minValue + range * (lrNorm + 1.0) * 0.5;
            const double ud = clamp.minValue + range * (udNorm + 1.0) * 0.5;
            variables.evaluated.set(slotLr, isMirrored(slotLr) ? -lr : lr);
            variables.evaluated.set(slotUd, ud);
        }
    }

    // mouthControl talkLabel：face_talk 变化时同步到 talk 变量（口型）
    void Player::publishTalkInput() {
        auto &variables = _runtime->variables;
        if(!variables.motion) {
            return;
        }
        const int talkSlot = variables.space->talkSlot;
        const auto *talk = variables.evaluated.find(talkSlot);
        if(!talk) {
            talk = variables.requested.find(talkSlot);
        }
        if(!talk) {
            return;
        }
        const double value = *talk;
        for(const auto id : variables.motion->talkInputs()) {
            variables.write(variables.slotOf(static_cast<int>(id)), value);
        }
    }

} // namespace motion
