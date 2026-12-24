#include "../player/PlayerInternal.h"

namespace motion {

    // Pass the variables down one level and read the parameter axes. Each
    // child does the same in its own update, so a value reaches all
    // descendants in the same frame.
    void Player::bindFrameVariables() {
        if(!_runtime->activeMotion) {
            return;
        }
        applyVariableDefaults();
        if(_parentPlayer) {
            // Nested Players mirror the file-level table of the root.
            _runtime->variables.requested.merge(
                rootPlayer()._runtime->variables.requested);
        }
        passVariablesToChildren();
        syncParameterEntriesFromVariables();
    }

    // Give each variable that has no value its first authored frame.
    void Player::applyVariableDefaults() {
        auto &variables = _runtime->variables;
        if(!variables.defaultsPending) {
            return;
        }
        const auto entries = variables.motion->variables();
        for(size_t id = 0; id < entries.size(); ++id) {
            const int slot = variables.slotOf(static_cast<int>(id));
            if(!variables.motion->variableFrames(entries[id]).empty() &&
               !variables.requested.find(slot)) {
                variables.write(
                    slot,
                    variables.motion->variableFrames(entries[id]).front().value);
            }
        }
        variables.defaultsPending = false;
    }

    void Player::passVariablesToChildren() {
        const auto isChildMotion = [](const detail::MotionNode &node) {
            return node.nodeType == 3 && node.getChildPlayer();
        };
        const auto &nodes = _runtime->nodes;
        if(std::none_of(nodes.begin(), nodes.end(),
                        [&](const detail::MotionNode &node) {
                            return isChildMotion(node) || node.nodeType == 4;
                        })) {
            return;
        }

        auto &variables = _runtime->variables;
        auto &space = *variables.space;
        // Requested values go to each child without a change. Inherited values
        // win over local evaluated values, because those can be neutral seeds.
        detail::SlotValues outgoing = variables.evaluated;
        outgoing.merge(variables.inherited);
        outgoing.merge(variables.requested);

        // A label "node/rest" goes to the child motion "node" as "rest".
        struct PathValue {
            int slot;
            double value;
            bool routed; // the first segment names a child motion here
        };
        std::vector<PathValue> paths;
        for(const int slot : space.pathSlots()) {
            const auto *value = variables.inherited.find(slot);
            if(!value) {
                value = variables.evaluated.find(slot);
            }
            if(!value) {
                value = variables.requested.find(slot);
            }
            if(!value) {
                continue;
            }
            const auto &label = space.label(slot);
            const auto target = label.substr(0, label.find('/'));
            paths.push_back({ slot, *value,
                              std::any_of(nodes.begin(), nodes.end(),
                                          [&](const auto &node) {
                                              return node.nodeType == 3 &&
                                                  node.layerName == target;
                                          }) });
            if(!variables.requested.find(slot)) {
                outgoing.erase(slot);
            }
        }

        // A requested value has priority over a routed value.
        const auto give = [&](Player &child, int slot, double value) {
            if(!variables.requested.find(slot)) {
                child._runtime->variables.inherited.set(slot, value);
            }
        };
        for(auto &node : _runtime->nodes) {
            if(isChildMotion(node)) {
                auto &child = *node.getChildPlayer();
                child._runtime->variables.inherited.merge(outgoing);
                const auto prefix = std::string(node.layerName) + '/';
                for(const auto &path : paths) {
                    const auto &label = space.label(path.slot);
                    if(!node.layerName.empty() &&
                       label.size() > prefix.size() &&
                       label.compare(0, prefix.size(), prefix) == 0) {
                        give(child, space.slot(label.substr(prefix.size())),
                             path.value);
                    } else if(!path.routed) {
                        give(child, path.slot, path.value);
                    }
                }
            } else if(node.nodeType == 4) {
                for(int i = 0; i < node.getParticleCount(); ++i) {
                    if(auto *child = node.getParticleChild(i)) {
                        child->_runtime->variables.inherited.merge(outgoing);
                        for(const auto &path : paths) {
                            give(*child, path.slot, path.value);
                        }
                    }
                }
            }
        }
    }

} // namespace motion
