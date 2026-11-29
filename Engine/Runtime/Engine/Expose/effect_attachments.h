// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#pragma once

#include <cstddef>
#include <string_view>
#include <vector>

#include "effect_anchor.h"
#include "entity.h"
#include "quaternion.h"
#include "vector3.h"
#include "vfx_world.h"

namespace AE::Scene {
class IEntityManager;
}

namespace AE::Core {

/// The visual effects a game starts by hand - from a script, a Blueprint or a montage notify - and
/// keeps in place. An effect on a level object's ParticleEmitter is the engine's own (SyncVfxRuntime);
/// these are the ones with no object of their own: a hit spark where a bullet landed, a muzzle flash
/// on a weapon bone, a trail behind a hand.
///
/// The effect itself lives in the VfxWorld (its handle is generational, so a stale id never reaches
/// another effect); this only remembers what each one that follows something rides, and moves it
/// there every frame.
class EffectAttachments final {
public:
    /// Starts the `.aefx` file at `assetPath` at a fixed world place. The invalid handle when the
    /// file cannot be loaded.
    [[nodiscard]] VFX::VfxHandle SpawnAt(VFX::VfxWorld& world, std::string_view assetPath,
                                         const Math::Vector3& position, const Math::Quaternion& rotation);

    /// Starts the effect on `target` - or, when `bone` is named, on that bone of the skeleton at or
    /// under it - `offsetPosition` metres (turned with the anchor) and `offsetRotation` away. With
    /// `follow` it keeps moving with it; without, it is placed there once and stays. The invalid
    /// handle (and nothing started) when the file cannot be loaded or the anchor does not resolve.
    [[nodiscard]] VFX::VfxHandle SpawnAttached(VFX::VfxWorld& world, Scene::IEntityManager& entityManager,
                                               std::string_view assetPath, Scene::Entity target,
                                               std::string_view bone, const Math::Vector3& offsetPosition,
                                               const Math::Quaternion& offsetRotation, bool follow);

    /// Moves every following effect to where what it rides is now, and hands the effect that
    /// motion as its velocity. Run once a frame after the pose is known and before VfxWorld::Tick.
    ///  - an effect that has ended is forgotten;
    ///  - when the object it rides is destroyed the effect stops emitting (its live particles finish)
    ///    and stays where the object last was;
    ///  - when only the bone stops resolving (the skeleton is switched off) it stays at its last place
    ///    and picks up again if the bone returns.
    void Update(VFX::VfxWorld& world, Scene::IEntityManager& entityManager, float deltaSeconds);

    /// Removes every effect started through here, at once: the level or the game they belong to is
    /// over. (An effect on a level object's ParticleEmitter is not one of them.)
    void KillAll(VFX::VfxWorld& world) noexcept;

    /// Forgets every effect without touching the world (it is being torn down).
    void Clear() noexcept {
        m_following.clear();
        m_spawned.clear();
    }

    [[nodiscard]] std::size_t FollowingCount() const noexcept { return m_following.size(); }
    [[nodiscard]] std::size_t SpawnedCount() const noexcept { return m_spawned.size(); }

private:
    struct Following final {
        VFX::VfxHandle handle{};
        Scene::EffectAnchor anchor{};
        Math::Vector3 offsetPosition{};
        Math::Quaternion offsetRotation{};
        Math::Vector3 lastPosition{};
        Math::Quaternion lastRotation{};
        bool hasLast = false;
    };

    std::vector<Following> m_following;
    /// Every effect started through here that has not been seen ending yet.
    std::vector<VFX::VfxHandle> m_spawned;
};

} // namespace AE::Core
