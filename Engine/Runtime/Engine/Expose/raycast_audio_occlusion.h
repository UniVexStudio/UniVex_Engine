// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#pragma once

#include <cstdint>
#include <span>

#include "audio_occlusion.h"
#include "i_entity_manager.h"

namespace AE::Physics {
class IRaycastSystem;
} // namespace AE::Physics

namespace AE::Core {

/// Physics-driven occlusion: the concrete IAudioOcclusionProvider that turns the raycast system
/// into an occlusion answer.
///
/// It lives in ae_core rather than ae_audio because the dependency only points one way - audio
/// declares the narrow query interface it needs, and the module that already knows both physics and
/// audio supplies the implementation. Putting it in ae_audio would make the audio library depend on
/// physics, and putting it in ae_physics would make physics depend on audio; neither is true.
///
/// The query is deliberately not a single centre ray. One ray gives a hard oracle that flips between
/// "clear" and "fully blocked" as a source crosses a doorway edge, which sounds like a switch. Three
/// rays - to each ear and to the head centre - give a blocked fraction in thirds, so a source sliding
/// out from behind a wall fades instead of popping. The system's own smoothing turns that into a
/// continuous curve.
///
/// Cost: three raycasts per source per query, batched through `IRaycastSystem::RaycastBatch()` so
/// every source in a frame shares one collider BVH build at `kAudioOcclusionQueryIntervalSeconds`
/// (10 Hz).
///
/// Thread-safety: read-only once constructed. Raycast() performs no mutation, so the provider is
/// safe to call from the engine thread alongside the rest of the audio update; the borrows it takes
/// (entity manager, raycast system) must outlive it.
class RaycastAudioOcclusion final : public Audio::IAudioOcclusionProvider {
public:
    RaycastAudioOcclusion(Scene::IEntityManager& entityManager,
                             const Physics::IRaycastSystem& raycastSystem) noexcept;

    /// Distance in metres either side of the listener centre that the ear rays start from. 0.1 m is
    /// roughly an adult head; it is a constant rather than a knob because a source that is blocked
    /// for one ear and clear for the other is exactly the partial occlusion this is meant to model.
    static constexpr float kEarOffsetMeters = 0.1F;

    /// Shorter than any audible path: a source sitting on the listener has nothing between them, and
    /// tracing a zero-length ray would only ask the physics system about an undefined direction.
    static constexpr float kMinimumTraceDistanceMeters = 0.01F;

    [[nodiscard]] float QueryOcclusion(const Audio::AudioOcclusionQuery& query) const override;

    void QueryOcclusionBatch(std::span<const Audio::AudioOcclusionQuery> queries,
                             std::span<float> outBlockages) const override;

private:
    Scene::IEntityManager& m_entityManager;
    const Physics::IRaycastSystem& m_raycastSystem;
};

} // namespace AE::Core
