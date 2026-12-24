#include "VariableState.h"

namespace motion::detail {

    int VariableSpace::slot(const std::string &label) {
        if(label.empty()) {
            return -1;
        }
        const auto [it, inserted] = _slotByLabel.try_emplace(
            label, static_cast<int>(_labels.size()));
        if(inserted) {
            _labels.push_back(label);
            if(label.find('/') != std::string::npos) {
                _pathSlots.push_back(it->second);
            }
        }
        return it->second;
    }

    std::shared_ptr<const VariableLink>
    VariableSpace::link(const std::shared_ptr<const CompiledMotion> &motion) {
        auto &cached = _links[motion.get()];
        // The owner test rejects a link of a deleted file at the same address.
        if(cached && cached->owner.lock() == motion) {
            return cached;
        }
        auto link = std::make_shared<VariableLink>();
        link->owner = motion;
        const auto variables = motion->variables();
        link->slotByVariable.reserve(variables.size());
        for(const auto &variable : variables) {
            link->slotByVariable.push_back(
                slot(std::string(motion->string(variable.label))));
        }
        link->variableBySlot.assign(_labels.size(), -1);
        for(std::size_t id = 0; id < variables.size(); ++id) {
            link->variableBySlot[static_cast<std::size_t>(
                link->slotByVariable[id])] = static_cast<int>(id);
        }
        cached = link;
        return cached;
    }

    void SlotValues::merge(const SlotValues &other) {
        const auto count = other._present.size();
        if(count > _present.size()) {
            resize(count);
        }
        const double *source = other._values.data();
        const std::uint8_t *sourcePresent = other._present.data();
        double *target = _values.data();
        std::uint8_t *present = _present.data();
        for(std::size_t i = 0; i < count; ++i) {
            target[i] = sourcePresent[i] ? source[i] : target[i];
        }
        for(std::size_t i = 0; i < count; ++i) {
            present[i] |= sourcePresent[i];
        }
    }

    void ControllerAnimator::step(double dt) {
        if(!routed) {
            linear.step(dt);
            return;
        }
        routed->advance(static_cast<float>(dt));
        linear.currentValue = routed->value();
    }

    void
    VariableState::bindMotion(std::shared_ptr<const CompiledMotion> compiled) {
        motion = std::move(compiled);
        link = motion ? space->link(motion) : nullptr;
        inherited.clear();
        defaultsPending = true;
    }

    void VariableState::unbindMotion() {
        motion.reset();
        link.reset();
    }

    void VariableState::clear() {
        unbindMotion();
        requested.clear();
        inherited.clear();
        clearEvaluation();
        defaultsPending = true;
    }

    void VariableState::clearEvaluation() {
        evaluated.clear();
        outputs.clear();
        for(auto &map : animators) {
            map.clear();
        }
    }

    void VariableState::forget(int slot) {
        eraseAnimators(slot);
        requested.erase(slot);
        evaluated.erase(slot);
        outputs.erase(slot);
        defaultsPending = true;
    }

    const VariableRecord *VariableState::authored(int slot) const {
        if(!link || static_cast<std::size_t>(slot) >=
               link->variableBySlot.size()) {
            return nullptr;
        }
        const int variable =
            link->variableBySlot[static_cast<std::size_t>(slot)];
        return variable < 0
            ? nullptr
            : &motion->variables()[static_cast<std::size_t>(variable)];
    }

    SlotMap<ControllerAnimator> *VariableState::animatorsOfType(int type) {
        return type < kFirstAnimatedType || type > kLastAnimatedType
            ? nullptr
            : &animators[static_cast<std::size_t>(type - kFirstAnimatedType)];
    }

    ControllerAnimator *VariableState::findAnimator(int slot) {
        for(const int type : kAnimatorStepOrder) {
            if(auto *animator = animatorsOfType(type)->find(slot)) {
                return animator;
            }
        }
        return nullptr;
    }

    void VariableState::eraseAnimators(int slot) {
        for(auto &map : animators) {
            map.erase(slot);
        }
    }

    void VariableState::write(int slot, double value) {
        if(slot < 0) {
            return;
        }
        outputs[slot].value = value;
        evaluated.set(slot, value);
        requested.set(slot, value);
    }

} // namespace motion::detail
