// Copyright (c) 2026 UniVex Studios. All Rights Reserved.


#include "mesh_skinning.h"

#include <cmath>

#include "logging_macros.h"

namespace UVE::Asset {
namespace {

[[nodiscard]] bool IsMatrixFinite(const Math::Matrix4x4& matrix) noexcept {
    for (const auto& row : matrix.m) {
        for (const float value : row) {
            if (!std::isfinite(value)) {
                return false;
            }
        }
    }
    return true;
}

/// Transforms `point` by `matrix` as an affine point, accumulating in FLOAT.
///
/// Deliberately not Math::TransformPoint, which accumulates in double. That is the right choice
/// for a general-purpose transform, but it is the wrong one here, for two reasons.
///
/// First, consistency inside a single vertex: a skinned normal has no double-precision equivalent
/// (TransformDirection below is float, as any direction transform naturally is), so using a
/// double path for the position and a float path for the normal would apply two different
/// arithmetics to the same vertex under the same matrix.
///
/// Second, and the reason this matters beyond tidiness: a GPU skinning kernel has no float64 - it
/// is an optional Vulkan feature absent from whole classes of hardware. Keeping the CPU on double
/// would put a permanent ~1 ULP disagreement between the two paths on roughly one vertex in six
/// (measured, not estimated), which would make an exact CPU/GPU comparison impossible and force
/// every skinning test onto a tolerance. A tolerance is exactly what stops a test noticing a real
/// defect, because a genuinely wrong weight also looks like a small error. The precision given up
/// is on the order of 1e-7 relative on model-space positions, which is nothing; the ability to
/// assert bit-for-bit agreement forever is worth considerably more.
[[nodiscard]] Math::Vector3 TransformPointFloat(const Math::Matrix4x4& matrix,
                                                      const Math::Vector3& point) noexcept {
    return Math::Vector3{matrix.m[0][0] * point.x + matrix.m[0][1] * point.y +
                                matrix.m[0][2] * point.z + matrix.m[0][3],
                            matrix.m[1][0] * point.x + matrix.m[1][1] * point.y +
                                matrix.m[1][2] * point.z + matrix.m[1][3],
                            matrix.m[2][0] * point.x + matrix.m[2][1] * point.y +
                                matrix.m[2][2] * point.z + matrix.m[2][3]};
}

/// Transforms `direction` by `matrix`'s upper-left 3x3, ignoring translation.
///
/// The difference from the point transform above IS the point: a normal is a direction, and
/// running it through the point transform would displace it by the joint's translation, which on
/// a joint far from the origin turns a unit normal into a vector pointing roughly at that joint.
[[nodiscard]] Math::Vector3 TransformDirection(const Math::Matrix4x4& matrix,
                                                     const Math::Vector3& direction) noexcept {
    return Math::Vector3{
        matrix.m[0][0] * direction.x + matrix.m[0][1] * direction.y + matrix.m[0][2] * direction.z,
        matrix.m[1][0] * direction.x + matrix.m[1][1] * direction.y + matrix.m[1][2] * direction.z,
        matrix.m[2][0] * direction.x + matrix.m[2][1] * direction.y + matrix.m[2][2] * direction.z};
}

/// The weighted sum of the influencing joints' matrices.
///
/// Blending the MATRICES and then transforming once - rather than transforming by each joint and
/// blending the results - is both cheaper and what every GPU skinning path does. For linear blend
/// skinning the two are algebraically identical, since the transform is linear in the matrix; they
/// are not bit-identical in floating point, so the choice has to be the same on both sides of a
/// CPU/GPU comparison. This is that choice, stated once.
[[nodiscard]] Math::Matrix4x4 BlendSkinningMatrices(
    const MeshSkinningInfluence& influence,
    const std::span<const Math::Matrix4x4> skinningMatrices) noexcept {
    Math::Matrix4x4 blended;
    for (auto& row : blended.m) {
        for (float& value : row) {
            value = 0.0F;
        }
    }
    for (std::size_t slot = 0U; slot < kMaxJointInfluences; ++slot) {
        const float weight = influence.weights[slot];
        if (weight == 0.0F) {
            // Skipped rather than multiplied by zero, so a joint with zero influence cannot
            // contribute a NaN through 0 * infinity.
            continue;
        }
        const Math::Matrix4x4& jointMatrix = skinningMatrices[influence.joints[slot]];
        for (std::size_t row = 0U; row < 4U; ++row) {
            for (std::size_t column = 0U; column < 4U; ++column) {
                blended.m[row][column] += jointMatrix.m[row][column] * weight;
            }
        }
    }
    return blended;
}

} // namespace

bool TryResolvePose(const std::span<const MeshJoint> joints,
                       const std::span<const Math::Matrix4x4> localPose,
                       std::vector<Math::Matrix4x4>& outSkinningMatrices) {
    if (joints.size() != localPose.size()) {
        UVE_ERROR("MeshSkinning: a pose of {} transforms cannot drive a skeleton of {} joints",
                  localPose.size(), joints.size());
        return false;
    }
    if (!IsSkeletonTopologicallyOrdered(joints)) {
        UVE_ERROR("MeshSkinning: the skeleton is not topologically ordered, so a single forward "
                  "resolution pass would read a parent that has not been resolved yet");
        return false;
    }

    // Built locally and moved out at the end: a failure part-way through must not leave the caller
    // holding a half-resolved pose, which would look like valid data.
    std::vector<Math::Matrix4x4> modelSpace;
    modelSpace.reserve(joints.size());
    std::vector<Math::Matrix4x4> resolved;
    resolved.reserve(joints.size());

    for (std::size_t index = 0U; index < joints.size(); ++index) {
        const std::uint32_t parent = joints[index].parentIndex;
        // The ordering check above guarantees parent < index, so this read is always of an
        // already-resolved entry - that is the entire reason the ordering is a precondition.
        const Math::Matrix4x4 modelTransform =
            (parent == kInvalidJointParent) ? localPose[index]
                                               : modelSpace[parent] * localPose[index];
        if (!IsMatrixFinite(modelTransform)) {
            UVE_ERROR("MeshSkinning: joint {} resolved to a non-finite model transform", index);
            return false;
        }
        modelSpace.push_back(modelTransform);

        const Math::Matrix4x4 skinning = modelTransform * joints[index].inverseBindMatrix;
        if (!IsMatrixFinite(skinning)) {
            UVE_ERROR("MeshSkinning: joint {} produced a non-finite skinning matrix", index);
            return false;
        }
        resolved.push_back(skinning);
    }

    outSkinningMatrices = std::move(resolved);
    return true;
}

bool TrySkinMesh(const MeshAsset& mesh,
                    const std::span<const Math::Matrix4x4> skinningMatrices,
                    std::vector<MeshVertex>& outVertices) {
    if (!mesh.IsSkinned()) {
        UVE_ERROR("MeshSkinning: TrySkinMesh was given a static mesh");
        return false;
    }
    if (!IsMeshSkinningDataValid(mesh)) {
        return false; // Already logged the specific defect.
    }
    if (skinningMatrices.size() != mesh.joints.size()) {
        UVE_ERROR("MeshSkinning: {} skinning matrices for {} joints", skinningMatrices.size(),
                  mesh.joints.size());
        return false;
    }

    std::vector<MeshVertex> skinned;
    skinned.reserve(mesh.vertices.size());
    for (std::size_t index = 0U; index < mesh.vertices.size(); ++index) {
        const Math::Matrix4x4 blended =
            BlendSkinningMatrices(mesh.skinningInfluences[index], skinningMatrices);

        MeshVertex vertex = mesh.vertices[index];
        vertex.position = TransformPointFloat(blended, vertex.position);
        // Directions, not points - see the helper's comment.
        vertex.normal = TransformDirection(blended, vertex.normal);
        vertex.tangent = TransformDirection(blended, vertex.tangent);
        // Handedness is a sign, not a direction; it survives the transform untouched. A joint with
        // a mirroring (negative determinant) transform would arguably flip it, but mirrored joints
        // are not something this engine's skeletons produce, and inventing a determinant test here
        // would add a branch a GPU path would have to reproduce exactly.

        if (!std::isfinite(vertex.position.x) || !std::isfinite(vertex.position.y) ||
            !std::isfinite(vertex.position.z) || !std::isfinite(vertex.normal.x) ||
            !std::isfinite(vertex.normal.y) || !std::isfinite(vertex.normal.z)) {
            UVE_ERROR("MeshSkinning: vertex {} skinned to a non-finite position or normal",
                      index);
            return false;
        }
        skinned.push_back(vertex);
    }

    outVertices = std::move(skinned);
    return true;
}

bool TryCollectJointRegions(const MeshAsset& mesh, const float minimumWeight, const std::size_t maximumPointsPerJoint,
                            MeshJointRegions& outRegions) {
    if (!mesh.IsSkinned() || !IsMeshSkinningDataValid(mesh) || maximumPointsPerJoint == 0U ||
        mesh.skinningInfluences.size() != mesh.vertices.size()) {
        return false;
    }
    const std::size_t jointCount = mesh.joints.size();
    MeshJointRegions regions;
    regions.points.resize(jointCount);
    regions.bindPositions.resize(jointCount);
    for (std::size_t joint = 0U; joint < jointCount; ++joint) {
        Math::Matrix4x4 bind;
        if (!Math::TryInverse(mesh.joints[joint].inverseBindMatrix, bind)) return false;
        regions.bindPositions[joint] = Math::TransformPoint(bind, Math::Vector3{0.0F, 0.0F, 0.0F});
    }

    // Which vertices each joint owns, in vertex order; then an even spread of at most the cap.
    std::vector<std::vector<std::uint32_t>> owned(jointCount);
    for (std::size_t vertex = 0U; vertex < mesh.vertices.size(); ++vertex) {
        const MeshSkinningInfluence& influence = mesh.skinningInfluences[vertex];
        std::size_t best = 0U;
        for (std::size_t slot = 1U; slot < kMaxJointInfluences; ++slot) {
            if (influence.weights[slot] > influence.weights[best]) best = slot;
        }
        if (influence.weights[best] >= minimumWeight && influence.joints[best] < jointCount) {
            owned[influence.joints[best]].push_back(static_cast<std::uint32_t>(vertex));
        }
    }
    for (std::size_t joint = 0U; joint < jointCount; ++joint) {
        const std::vector<std::uint32_t>& vertices = owned[joint];
        const std::size_t keep = std::min(vertices.size(), maximumPointsPerJoint);
        regions.points[joint].reserve(keep);
        for (std::size_t i = 0U; i < keep; ++i) {
            regions.points[joint].push_back(mesh.vertices[vertices[(i * vertices.size()) / keep]].position);
        }
    }
    outRegions = std::move(regions);
    return true;
}

} // namespace UVE::Asset
