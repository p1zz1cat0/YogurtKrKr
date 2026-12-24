// Native child Player lifecycle and lazy TJS adaptor bridging for MotionNode.
// Separated from MotionNode.h so MotionNode.h stays independent of Player.h and ncbind.hpp.

#include "MotionNode.h"
#include "../player/Player.h"
#include "ncbind.hpp"
#include "tjsArray.h"

namespace motion::detail {

    using PlayerAdaptor = ncbInstanceAdaptor<Player>;

    void PlayerDeleter::operator()(Player *player) const noexcept {
        delete player;
    }

    OwnedChildPlayer &
    OwnedChildPlayer::operator=(OwnedChildPlayer &&other) noexcept {
        if(this != &other) {
            detachAdaptor();
            player = std::move(other.player);
            cachedAdaptor = std::move(other.cachedAdaptor);
            other.cachedAdaptor.Clear();
        }
        return *this;
    }

    OwnedChildPlayer::~OwnedChildPlayer() {
        detachAdaptor();
    }

    void OwnedChildPlayer::detachAdaptor() const noexcept {
        if(cachedAdaptor.Type() == tvtObject) {
            if(auto *dispatch = cachedAdaptor.AsObjectNoAddRef()) {
                PlayerAdaptor::SetNativeInstance(dispatch, nullptr);
            }
            cachedAdaptor.Clear();
        }
    }

    tTJSVariant OwnedChildPlayer::getOrCreateAdaptor() const {
        if(!player) {
            return {};
        }
        if(cachedAdaptor.Type() == tvtObject) {
            return cachedAdaptor;
        }
        // Create a sticky adaptor so TJS GC never deletes the C++-owned Player.
        if(auto *dispatch =
               PlayerAdaptor::CreateAdaptor(player.get(), /*sticky=*/true)) {
            cachedAdaptor = tTJSVariant(dispatch, dispatch);
            dispatch->Release();
            return cachedAdaptor;
        }
        return {};
    }

    // --- nodeType 3: Motion child Player ---

    void MotionNode::setChildPlayer(Player *player) {
        if(!player) {
            subMotionPayload.reset();
            return;
        }
        if(!subMotionPayload) {
            subMotionPayload = std::make_unique<SubMotionNodePayload>();
        }
        subMotionPayload->child = OwnedChildPlayer(player);
    }

    Player *MotionNode::getChildPlayer() const {
        if(!subMotionPayload) {
            return nullptr;
        }
        return subMotionPayload->child.player.get();
    }

    tTJSVariant MotionNode::getChildPlayerVariant() const {
        if(!subMotionPayload) {
            return {};
        }
        return subMotionPayload->child.getOrCreateAdaptor();
    }

    // --- nodeType 4: Particle children ---

    int MotionNode::getParticleCount() const {
        if(!particlePayload) {
            return 0;
        }
        return static_cast<int>(particlePayload->particles.size());
    }

    Player *MotionNode::getParticleChild(int index) const {
        if(!particlePayload || index < 0 ||
           static_cast<size_t>(index) >= particlePayload->particles.size()) {
            return nullptr;
        }
        return particlePayload->particles[static_cast<size_t>(index)]
            .player.get();
    }

    void MotionNode::addParticleChild(Player *player) {
        if(!player) {
            return;
        }
        ensureParticlePayload().particles.emplace_back(player);
    }

    void MotionNode::eraseParticleChild(int index) {
        if(!particlePayload || index < 0 ||
           static_cast<size_t>(index) >= particlePayload->particles.size()) {
            return;
        }
        auto &particles = particlePayload->particles;
        particles.erase(particles.begin() + index);
    }

    tTJSVariant MotionNode::getParticleArrayVariant() const {
        auto *array = TJSCreateArrayObject();
        if(!array) {
            return {};
        }
        if(particlePayload) {
            static tjs_uint addHint = 0;
            for(const auto &entry : particlePayload->particles) {
                tTJSVariant elem = entry.getOrCreateAdaptor();
                if(elem.Type() == tvtObject) {
                    tTJSVariant *args[] = { &elem };
                    array->FuncCall(0, TJS_W("add"), &addHint, nullptr, 1, args,
                                    array);
                }
            }
        }
        tTJSVariant result(array, array);
        array->Release();
        return result;
    }

} // namespace motion::detail
