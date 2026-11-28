// Copyright (c) 2026 UniVex Studios. All Rights Reserved.

#pragma once

#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "mesh_asset.h"
#include "entity.h"
#include "skin_component.h"
#include "vector3.h"
#include "quaternion.h"
#include "object_3d_common.h"

namespace UVE::Scene {

class IEntityManager;

inline constexpr std::size_t kMaximumSkeletonBones = 256U;

/// The sentinel bone index: "no bone named or resolved". Kept as a named constant because the
/// components built on a skeleton carry two of these (the authored request and the runtime answer)
/// and a bare `UINT32_MAX` in either place reads as an accident.
inline constexpr std::uint32_t kInvalidSkeletonBoneIndex = std::numeric_limits<std::uint32_t>::max();

struct SkeletonBone final {
    std::string name;
    std::int32_t parentIndex = -1;
    Math::Vector3 localPosition{};
    Math::Quaternion localRotation{};
    Math::Vector3 localScale{1.0F, 1.0F, 1.0F};

    [[nodiscard]] bool operator==(const SkeletonBone& other) const noexcept {
        return name == other.name && parentIndex == other.parentIndex &&
               localPosition.x == other.localPosition.x && localPosition.y == other.localPosition.y &&
               localPosition.z == other.localPosition.z && localRotation.x == other.localRotation.x &&
               localRotation.y == other.localRotation.y && localRotation.z == other.localRotation.z &&
               localRotation.w == other.localRotation.w && localScale.x == other.localScale.x &&
               localScale.y == other.localScale.y && localScale.z == other.localScale.z;
    }
};

/// Skeleton3D: a bone hierarchy in its rest pose. A new one is empty - bones are authored in a DCC
/// tool (a Blender armature, say) and arrive with the model they were exported with; this object
/// never invents them. `skeletonAssetPath` names that model, content-relative.
/// One bone's pose right now: local to its parent bone, like SkeletonBone's rest pose.
struct SkeletonBonePose final {
    Math::Vector3 position{};
    Math::Quaternion rotation{};
    Math::Vector3 scale{1.0F, 1.0F, 1.0F};
};

struct Skeleton3DComponent final {
    std::string skeletonAssetPath;
    std::vector<SkeletonBone> bones;
    bool enabled = true;

    // ---- Runtime state, written by animation; never saved --------------------------------------
    /// One entry per bone while something animates the skeleton; empty means the rest pose.
    std::vector<SkeletonBonePose> pose;
    /// How much of the pose a ragdoll is writing right now, 0 (animation only) to 1 (fully simulated). The ragdoll
    /// sets it every frame; the Animation Graph's IK nodes fade out by it, so a falling body is not fought by an
    /// effector that has nothing to reach and comes back as the body stands up.
    float ragdollWeight = 0.0F;

    /// Authored data only: a playing skeleton equals its saved self.
    [[nodiscard]] bool operator==(const Skeleton3DComponent& other) const {
        return skeletonAssetPath == other.skeletonAssetPath && bones == other.bones && enabled == other.enabled;
    }
};

/// The pose a renderer should draw: `pose` when it covers every bone, else the rest pose.
[[nodiscard]] std::vector<SkeletonBonePose> GetSkeletonCurrentPose(const Skeleton3DComponent& skeleton);

[[nodiscard]] bool IsSkeleton3DObjectComponentValid(const Skeleton3DComponent& value) noexcept;

/// A world-space TRS frame: the same {position, rotation, scale} a TransformComponent carries,
/// but composed all the way down a chain rather than authored on one object.
///
/// It is named for the shape, not for the owner, because several of them meet in one resolution -
/// the skeleton's, the bone's, and the object's - and they are interchangeable values. The scene
/// graph composes local transforms into exactly these, TryResolveSkeletonBoneWorldFrame()
/// composes a bone chain into one, and TryMakeBoneAttachmentLocalTransform() inverts that
/// arithmetic to go back the other way.
struct ObjectWorldFrame final {
    Math::Vector3 position{};
    Math::Quaternion rotation{};
    Math::Vector3 scale{1.0F, 1.0F, 1.0F};
};

/// Finds a bone by name, writing its index to `outIndex`. Exact, case-sensitive match; the first
/// bone with that name wins (duplicate names in one skeleton are an asset defect, and picking the
/// first is the only answer that does not depend on iteration order).
[[nodiscard]] bool TryFindSkeletonBoneIndex(const Skeleton3DComponent& skeleton,
                                               std::string_view boneName,
                                               std::uint32_t& outIndex) noexcept;

/// A skeleton prepared for joint-name lookups.
///
/// A skinned mesh asks "which bone draws this joint?" once per joint, every frame, for every
/// instance - so the question has to be answerable without walking every bone each time. Building
/// the lookup is one pass over the bones; each lookup after that is a hash probe, and only a
/// spelling the skeleton does not carry exactly falls back to the comparison loop.
///
/// The rules, in order, are the ones a DCC-tool export needs:
///
/// 1. Exact, case-sensitive match. This is the common case: a model and its armature were exported
///    together, so one spelling is shared by both.
/// 2. The part after the last `:` or `|`, compared case-insensitively. Those two characters are
///    what exporters put between a namespace and a name (`mixamorig:Hips`, `Armature|Spine`), and
///    a mesh and a skeleton routinely disagree about whether to keep it. A caller that saw the
///    names in two different tools has seen both spellings.
///
/// The first bone that matches wins, because duplicate bone names are an asset defect and picking
/// the first is the only answer that does not depend on iteration order.
///
/// The lookup borrows the skeleton: it must not outlive it, and it holds views into its bone
/// names. Not thread-safe for concurrent mutation of the skeleton; read-only use from several
/// threads is fine.
class SkeletonBoneLookup final {
public:
    /// Prepares the lookup. Cheap to call again after the skeleton's bones change; an empty
    /// skeleton leaves it answering nothing.
    void Build(const Skeleton3DComponent& skeleton);

    /// Writes the index of the bone `jointName` names, or leaves `outBoneIndex` untouched and
    /// returns false. An empty name names no bone.
    [[nodiscard]] bool TryFind(std::string_view jointName,
                                  std::uint32_t& outBoneIndex) const noexcept;

private:
    const Skeleton3DComponent* m_skeleton = nullptr;
    std::unordered_map<std::string_view, std::uint32_t> m_boneOfName;
};

/// Binds every joint of `mesh` to the bone that draws it, producing the Skin a MeshInstance3D
/// carries: one bind per joint, in joint order, each pairing the mesh's inverse bind matrix with
/// the index of the skeleton bone of the same name.
///
/// This is the single place the mesh-to-skeleton binding is decided. The renderer resolves a
/// joint's bone through the same lookup every frame rather than trusting stored indices, so a
/// skeleton that is re-authored or re-exported binds again on its own; this function is what
/// produces the inspectable record of that binding, and what an importer or an editor offers as
/// "auto skin" instead of an author hand-mapping joints to bones.
///
/// A joint with no bone of its name is still bound, with `boneIndex` left at -1: the renderer
/// leaves such a joint at its rest pose, and dropping the entry instead would make the bind list
/// disagree with the mesh's joint list that indexes it.
///
/// Returns false, leaving `outSkin` untouched, when the mesh has no joints, the skeleton has no
/// bones, or not one joint's name answers a bone - in each of those cases there is no binding to
/// record, and a Skin of all-invalid entries would only be a different way of saying so.
[[nodiscard]] bool TryBuildSkinFromMeshJoints(const Asset::MeshAsset& mesh,
                                                 const Skeleton3DComponent& skeleton,
                                                 SkinComponent& outSkin);

/// The world frame of one bone, given the skeleton object's own world frame.
///
/// Walks the bone's parent chain from the root down - the bone chain's own order, not the
/// skeleton's storage order, because a bone's local transform is relative to its PARENT BONE - and
/// composes each step: the posed local transform when the runtime pose covers that bone, else the
/// rest pose the skeleton was imported with. A chain that loops, leaves the bone array, or is
/// deeper than the bone limit is refused rather than walked forever.
/// The skeleton's own world frame is passed as a frame rather than as three loose values on
/// purpose: an empty `{}` for a scale would silently mean zero and collapse every bone to a point,
/// while an empty ObjectWorldFrame means the identity - the frame a skeleton at the origin is in.
[[nodiscard]] bool TryResolveSkeletonBoneWorldFrame(const Skeleton3DComponent& skeleton,
                                                       std::uint32_t boneIndex,
                                                       const ObjectWorldFrame& skeletonWorldFrame,
                                                       ObjectWorldFrame& outFrame) noexcept;

/// Applies only an explicit authored/imported skeleton asset payload. This function deliberately
/// rejects an empty asset or empty hierarchy so retarget metadata cannot hydrate a Skeleton3D object.
[[nodiscard]] inline bool TryBindExplicitSkeleton3DAsset(
    Skeleton3DComponent& target, std::string assetPath, std::vector<SkeletonBone> bones) {
    Skeleton3DComponent candidate;
    candidate.skeletonAssetPath = std::move(assetPath);
    candidate.bones = std::move(bones);
    candidate.enabled = target.enabled;
    if (candidate.skeletonAssetPath.empty() || candidate.bones.empty() ||
        !IsSkeleton3DObjectComponentValid(candidate)) {
        return false;
    }
    target = std::move(candidate);
    return true;
}

struct Skeleton3DObjectDefinition final {
    static constexpr std::string_view defaultName = "Skeleton3D";
    Skeleton3DComponent skeleton{};
};

/// The Object3D recipe under this object's name, then the skeleton component.
void ApplySkeleton3DObjectDefinition(IEntityManager& entityManager, Entity entity,
                                      const Skeleton3DObjectDefinition& value);

} // namespace UVE::Scene
