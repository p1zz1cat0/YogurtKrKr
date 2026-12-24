//
// Variable values of one Player, addressed by slot number.
//
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "../motion/CompiledMotion.h"
#include "../motion/QueuedAnimator.h"

namespace motion::detail {

    // Maps the variables of one compiled file to the slots of one Player tree.
    struct VariableLink {
        std::weak_ptr<const CompiledMotion> owner;
        std::vector<int> slotByVariable;
        std::vector<int> variableBySlot;
    };

    // Slot numbers for the variable labels of one Player tree. The root Player
    // creates the space and all descendants share it. A value then moves
    // between Players with no label lookup. A slot is permanent.
    class VariableSpace {
    public:
        // Slot -1 stands for the empty label. Reads and writes ignore it.
        int slot(const std::string &label);
        [[nodiscard]] const std::string &label(int slot) const {
            return _labels[static_cast<std::size_t>(slot)];
        }
        // Slots of labels that contain a '/'. Their first segment can name a
        // child motion.
        [[nodiscard]] const std::vector<int> &pathSlots() const {
            return _pathSlots;
        }
        std::shared_ptr<const VariableLink>
        link(const std::shared_ptr<const CompiledMotion> &motion);

    private:
        std::unordered_map<std::string, int> _slotByLabel;
        // A deque keeps label references valid when a slot is added.
        std::deque<std::string> _labels;
        std::vector<int> _pathSlots;
        std::unordered_map<const CompiledMotion *,
                           std::shared_ptr<const VariableLink>>
            _links;

    public:
        // Lip-sync input label that scripts write.
        const int talkSlot = slot("face_talk");
    };

    // An optional number for each slot.
    class SlotValues {
    public:
        [[nodiscard]] const double *find(int slot) const {
            const auto index = static_cast<std::size_t>(slot);
            return index < _present.size() && _present[index]
                ? &_values[index]
                : nullptr;
        }
        void set(int slot, double value) {
            if(slot < 0) {
                return;
            }
            const auto index = static_cast<std::size_t>(slot);
            if(index >= _present.size()) {
                resize(index + 1);
            }
            _values[index] = value;
            _present[index] = 1;
        }
        void erase(int slot) {
            if(find(slot)) {
                _present[static_cast<std::size_t>(slot)] = 0;
            }
        }
        void clear() { std::fill(_present.begin(), _present.end(), 0); }
        // Values that are present in `other` replace the local values.
        void merge(const SlotValues &other);
        [[nodiscard]] int slotCount() const {
            return static_cast<int>(_present.size());
        }

    private:
        void resize(std::size_t count) {
            _values.resize(count);
            _present.resize(count);
        }

        std::vector<double> _values;
        std::vector<std::uint8_t> _present;
    };

    // Items for some slots, in insertion order.
    template <typename Item>
    class SlotMap {
    public:
        struct Entry {
            int slot;
            Item item;
        };

        Item *find(int slot) {
            const auto position = positionOf(slot);
            return position < 0
                ? nullptr
                : &_entries[static_cast<std::size_t>(position)].item;
        }
        const Item *find(int slot) const {
            return const_cast<SlotMap *>(this)->find(slot);
        }
        // `slot` must not be negative. An insertion invalidates references.
        Item &operator[](int slot) {
            if(auto *item = find(slot)) {
                return *item;
            }
            const auto index = static_cast<std::size_t>(slot);
            if(index >= _positions.size()) {
                _positions.resize(index + 1, -1);
            }
            _positions[index] = static_cast<int>(_entries.size());
            return _entries.emplace_back(Entry{ slot, Item{} }).item;
        }
        void erase(int slot) {
            const auto position = positionOf(slot);
            if(position < 0) {
                return;
            }
            _entries.erase(_entries.begin() + position);
            _positions[static_cast<std::size_t>(slot)] = -1;
            for(auto i = static_cast<std::size_t>(position);
                i < _entries.size(); ++i) {
                _positions[static_cast<std::size_t>(_entries[i].slot)] =
                    static_cast<int>(i);
            }
        }
        void clear() {
            _entries.clear();
            _positions.clear();
        }
        auto begin() { return _entries.begin(); }
        auto end() { return _entries.end(); }
        auto begin() const { return _entries.begin(); }
        auto end() const { return _entries.end(); }

    private:
        [[nodiscard]] int positionOf(int slot) const {
            const auto index = static_cast<std::size_t>(slot);
            return index < _positions.size() ? _positions[index] : -1;
        }

        std::vector<Entry> _entries;
        std::vector<int> _positions; // by slot, -1 when absent
    };

    struct ControllerAnimator {
        QueuedAnimator linear;
        // Set for eyebrowControl labels with an edge/node graph. It replaces
        // the linear queue; linear.currentValue mirrors it.
        std::optional<routed::Transition> routed;

        void step(double dt);
    };

    struct EvaluatedOutput {
        // Unmirrored base plus diff-timeline contribution, as published by the
        // last post-process.
        double value = 0.0;
        // Diff-timeline offset folded into value. The script-space base is
        // value - pendingDiff.
        double pendingDiff = 0.0;
    };

    struct VariableState {
        static constexpr int kFirstAnimatedType = 4;
        static constexpr int kLastAnimatedType = 8;
        static constexpr std::array kAnimatorStepOrder{ 4, 5, 6, 8, 7 };

        std::shared_ptr<VariableSpace> space;
        // Null when no motion is active.
        std::shared_ptr<const CompiledMotion> motion;
        std::shared_ptr<const VariableLink> link;

        // Values that scripts and controllers requested. getVariable reads
        // them. Display-side transforms (diff-timeline contributions, clamp
        // projection, mirror) stay out of them.
        SlotValues requested;
        // Display-side values of this frame.
        SlotValues evaluated;
        // Values from the parent Player. They are separate from the local
        // neutral values, so a nested face Player cannot publish its seed pose
        // over a parent action.
        SlotValues inherited;
        SlotMap<EvaluatedOutput> outputs;
        std::array<SlotMap<ControllerAnimator>,
                   kLastAnimatedType - kFirstAnimatedType + 1>
            animators;
        // Set when a requested value was removed, so an authored default can
        // apply again.
        bool defaultsPending = true;

        void bindMotion(std::shared_ptr<const CompiledMotion> compiled);
        void unbindMotion();
        // Forget all values and the motion.
        void clear();
        void clearEvaluation();
        void forget(int slot);

        [[nodiscard]] int slotOf(int variable) const {
            return variable < 0
                ? -1
                : link->slotByVariable[static_cast<std::size_t>(variable)];
        }
        // Authored data for a slot, or null.
        [[nodiscard]] const VariableRecord *authored(int slot) const;
        SlotMap<ControllerAnimator> *animatorsOfType(int type);
        ControllerAnimator *findAnimator(int slot);
        void eraseAnimators(int slot);
        // Store a controller or script result as request and output.
        void write(int slot, double value);
    };

} // namespace motion::detail
