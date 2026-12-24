// Routed variable transition of the After E-mote driver (emotedriver.dll,
// PE 2025-04-28). Eye and eyebrow controls follow an authored graph:
//
//   edge  [a, b]       a range on the variable axis that interpolates.
//   node  {p, q, ...}  equal-shape points; a jump costs 0.
// Internal node exits retain their authored order. Same-edge moves are direct.
//
// Example (face_eyebrow): 怒り 20 -> 笑い 40 goes 20 -> 11, jumps to 31, then
// goes 31 -> 40. A straight line would show 哀しみ (30) on the way.
//
// This layer has no TJS, PSB, or Player dependency, so unit tests can compare
// it with values that the original DLL returned (see feature 0010).
#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <span>
#include <utility>
#include <vector>

namespace motion::routed {

    struct RoutedEdgeRecord {
        float from = 0.0f;
        float to = 0.0f;
    };
    static_assert(sizeof(RoutedEdgeRecord) == 8);

    struct RoutedNodeGroupRange {
        std::uint32_t first = 0;
        std::uint32_t end = 0;
    };
    static_assert(sizeof(RoutedNodeGroupRange) == 8);

    // Zero-allocation read-only view backed by Motion Image storage or an owned
    // Graph copy.
    struct GraphView {
        std::span<const RoutedEdgeRecord> edges;
        std::span<const RoutedNodeGroupRange> nodeGroups;
        std::span<const float> nodeValues;

        [[nodiscard]] bool empty() const noexcept {
            return edges.empty() && nodeGroups.empty();
        }
        [[nodiscard]] std::span<const float>
        nodeGroup(std::size_t index) const noexcept {
            const auto &range = nodeGroups[index];
            return nodeValues.subspan(range.first, range.end - range.first);
        }
    };

    // Keeps the backing storage (ImageStorage or heap snapshot) alive for
    // long-lived Transition and EyeControl instances.
    struct RoutedGraphRef {
        std::shared_ptr<const void> owner;
        GraphView view;

        [[nodiscard]] explicit operator bool() const noexcept {
            return !view.empty();
        }
        [[nodiscard]] bool empty() const noexcept { return view.empty(); }
    };

    struct Graph {
        std::vector<std::pair<float, float>> edges;
        std::vector<std::vector<float>> nodes;

        [[nodiscard]] bool empty() const {
            return edges.empty() && nodes.empty();
        }
    };

    struct Leg {
        float from = 0.0f;
        float to = 0.0f;
    };

    // Planner FUN_10022c70 with search FUN_10022230. Writes the movement legs
    // (jumps are implicit: the next leg starts at the jump target) and
    // returns the route length L. If no route exists, writes {to, to} and
    // returns 0, so the value changes instantly.
    float planRoute(const GraphView &graph, float from, float to,
                    std::vector<Leg> &legs);
    float planRoute(const Graph &graph, float from, float to,
                    std::vector<Leg> &legs);

    // One eye or eyebrow route. Blink state is owned by EyeControl.
    // set() is FUN_100200d0. advance() is FUN_1001fc70 for one sub-step; the
    // caller splits progress(dt) into sub-steps of at most 1.1 frames.
    class Transition {
    public:
        Transition(RoutedGraphRef graph, float value);
        Transition(std::shared_ptr<const Graph> graph, float value);

        void set(float value, float duration, float weight, bool queue);
        void advance(float dt);

        [[nodiscard]] float value() const { return _value; }
        [[nodiscard]] bool busy() const {
            return _state != 0 || !_keyframes.empty();
        }

    private:
        struct Keyframe {
            float value;
            float duration;
            float weight;
        };

        // The final target of the route in flight.
        [[nodiscard]] float routeTarget() const;

        RoutedGraphRef _graph;
        std::deque<Keyframe> _keyframes; // +0x30
        std::deque<Leg> _legs; // +0x64
        int _state = 0; // +0x44: 0 fetch keyframe, 1 fetch leg, 2 advance
        float _value = 0.0f; // +0x48
        float _invDuration = 0.0f; // +0x4c
        float _dir = 1.0f; // +0x50
        float _legTarget = 0.0f; // +0x54
        float _length = 0.0f; // +0x58
        float _progress = 0.0f; // +0x5c
        float _weight = 1.0f; // +0x60
    };

} // namespace motion::routed
