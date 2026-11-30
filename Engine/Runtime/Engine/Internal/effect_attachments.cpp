// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "effect_attachments.h"

#include <algorithm>
#include <cmath>

#include "i_entity_manager.h"
#include "skeleton_3d.h"

namespace AE::Core {

namespace {

/// The owner state a frame hands an effect: its place, its turn (unit length), the speed it is going.
[[nodiscard]] VFX::VfxOwner MakeOwner(const Math::Vector3& position, const Math::Quaternion& rotation,
                                      const Math::Vector3& velocity) noexcept {
    VFX::VfxOwner owner{};
    owner.position = position;
    Math::Quaternion unit{};
    owner.rotation = Math::TryNormalize(rotation, unit) ? unit : Math::Quaternion{};
    owner.velocity = velocity;
    return owner;
}

[[nodiscard]] std::uint64_t EntityKey(const Scene::Entity entity) noexcept {
    return (static_cast<std::uint64_t>(entity.generation) << 32ULL) | static_cast<std::uint64_t>(entity.index);
}

} // namespace

VFX::VfxHandle EffectAttachments::SpawnAt(VFX::VfxWorld& world, const std::string_view assetPath,
                                          const Math::Vector3& position, const Math::Quaternion& rotation) {
    if (assetPath.empty() || !Math::IsFinite(position)) {
        return VFX::kInvalidVfxHandle;
    }
    const VFX::VfxHandle handle = world.Spawn(assetPath, MakeOwner(position, rotation, {}), 0ULL, 0U);
    if (handle.IsValid()) {
        m_spawned.push_back(handle);
    }
    return handle;
}

VFX::VfxHandle EffectAttachments::SpawnAttached(VFX::VfxWorld& world, Scene::IEntityManager& entityManager,
                                                const std::string_view assetPath, const Scene::Entity target,
                                                const std::string_view bone, const Math::Vector3& offsetPosition,
                                                const Math::Quaternion& offsetRotation, const bool follow) {
    if (assetPath.empty() || !Math::IsFinite(offsetPosition)) {
        return VFX::kInvalidVfxHandle;
    }
    Scene::EffectAnchor anchor{};
    if (!Scene::TryFindEffectAnchor(entityManager, target, bone, anchor)) {
        return VFX::kInvalidVfxHandle;
    }
    Scene::ObjectWorldFrame frame{};
    if (!Scene::TryResolveEffectAnchorFrame(entityManager, anchor, offsetPosition, offsetRotation, frame)) {
        return VFX::kInvalidVfxHandle;
    }
    const VFX::VfxHandle handle =
        world.Spawn(assetPath, MakeOwner(frame.position, frame.rotation, {}), EntityKey(target), 0U);
    if (!handle.IsValid()) {
        return handle;
    }
    m_spawned.push_back(handle);
    if (follow) {
        Following entry{};
        entry.handle = handle;
        entry.anchor = anchor;
        entry.offsetPosition = offsetPosition;
        entry.offsetRotation = offsetRotation;
        entry.lastPosition = frame.position;
        entry.lastRotation = frame.rotation;
        entry.hasLast = true;
        m_following.push_back(entry);
    }
    return handle;
}

void EffectAttachments::Update(VFX::VfxWorld& world, Scene::IEntityManager& entityManager, const float deltaSeconds) {
    const bool hasTime = std::isfinite(deltaSeconds) && deltaSeconds > 1e-6F;
    std::erase_if(m_spawned, [&world](const VFX::VfxHandle handle) { return !world.IsAlive(handle); });
    std::erase_if(m_following, [&](Following& entry) {
        if (!world.IsAlive(entry.handle)) {
            return true;
        }
        if (!entityManager.IsAlive(entry.anchor.frameEntity)) {
            // What it rode is gone: stop emitting, let what is already in the air finish, and leave it
            // where the object last was.
            static_cast<void>(world.SetOwner(entry.handle, MakeOwner(entry.lastPosition, entry.lastRotation, {})));
            static_cast<void>(world.Stop(entry.handle));
            return true;
        }
        Scene::ObjectWorldFrame frame{};
        if (!Scene::TryResolveEffectAnchorFrame(entityManager, entry.anchor, entry.offsetPosition,
                                                entry.offsetRotation, frame) ||
            !Math::IsFinite(frame.position)) {
            return false; // the bone is not resolving this frame: keep the last place
        }
        Math::Vector3 velocity{};
        if (entry.hasLast && hasTime) {
            velocity = (frame.position - entry.lastPosition) * (1.0F / deltaSeconds);
        }
        static_cast<void>(world.SetOwner(entry.handle, MakeOwner(frame.position, frame.rotation, velocity)));
        entry.lastPosition = frame.position;
        entry.lastRotation = frame.rotation;
        entry.hasLast = true;
        return false;
    });
}

void EffectAttachments::KillAll(VFX::VfxWorld& world) noexcept {
    for (const VFX::VfxHandle handle : m_spawned) {
        static_cast<void>(world.Kill(handle));
    }
    Clear();
}

} // namespace AE::Core
