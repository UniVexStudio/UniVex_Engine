// Copyright (c) 2026 UniVex Studios. All Rights Reserved.


#pragma once

#include <cstddef>
#include <span>
#include <vector>

#include "mesh_asset.h"
#include "matrix4x4.h"

namespace UVE::Asset {

/// CPU linear-blend skinning: the authority a GPU skinning path will be verified against.
///
/// This exists before any GPU kernel on purpose. CS4, CS5 and CS8 were all verifiable because a
/// CPU implementation of the same maths already existed to compare against - skinning had no such
/// baseline, which is exactly why the ROADMAP listed it as blocked. A GPU skinning pass written
/// first would have nothing to be right or wrong against.
///
/// Linear blend skinning, plainly: each vertex is transformed by every joint that influences it
/// and the results are mixed by weight. The well-known artifact - volume collapsing at strongly
/// twisted joints, the "candy wrapper" - is inherent to the method, not a defect here; dual
/// quaternion skinning is the alternative and is a different feature, not a bug fix.
///
/// Thread-safety: free functions over caller-owned data, no shared state.

/// Resolves `localPose` (one local-space transform per joint, in MeshAsset::joints order) into
/// the model-space SKINNING matrices a vertex transform consumes - that is, each joint's resolved
/// world transform composed with its inverse bind matrix.
///
/// One forward pass, no recursion: the skeleton's topological ordering guarantees every parent is
/// already resolved when its child is reached. Returns false, leaving `outSkinningMatrices`
/// untouched, if the pose size does not match the joint count or the skeleton is not ordered.
[[nodiscard]] bool TryResolvePose(std::span<const MeshJoint> joints,
                                     std::span<const Math::Matrix4x4> localPose,
                                     std::vector<Math::Matrix4x4>& outSkinningMatrices);

/// Skins `mesh` with `skinningMatrices` (as produced by TryResolvePose) into `outVertices`.
///
/// Positions are transformed as points and normals/tangents as directions - the distinction
/// matters: a skinning matrix has a translation, and applying it to a normal would move the
/// direction by the joint's position instead of merely reorienting it.
///
/// Normals and tangents are transformed by the same blended matrix as the position rather than by
/// its inverse transpose. That is a deliberate, documented approximation: it is exact for the
/// rigid and uniformly-scaled joints that skeletal animation overwhelmingly uses, it is what every
/// mainstream real-time GPU skinning path does, and computing a per-vertex inverse transpose would
/// make the CPU baseline unable to match a GPU implementation that does not. Non-uniformly scaled
/// joints will shear normals; that is the known cost.
///
/// Returns false, leaving `outVertices` untouched, if the mesh is not skinned, its skinning data
/// is structurally invalid, the matrix count does not match the joint count, or any result is
/// non-finite. `outVertices` is sized to match `mesh.vertices`.
[[nodiscard]] bool TrySkinMesh(const MeshAsset& mesh,
                                  std::span<const Math::Matrix4x4> skinningMatrices,
                                  std::vector<MeshVertex>& outVertices);

/// The mesh points each joint owns and where each joint sits in the bind pose, both in the mesh's own space.
/// A vertex belongs to the joint that influences it most when that influence is at least `minimumWeight`; a
/// vertex shared evenly between joints belongs to none, so a joint's points are the part of the surface that
/// really moves with it (what a ragdoll's collider for that joint should wrap). At most `maximumPointsPerJoint`
/// points are kept per joint, spread evenly over the vertices it owns, so a dense mesh stays cheap to fit.
struct MeshJointRegions final {
    /// Per joint (MeshAsset::joints order): the model-space positions of the vertices it owns.
    std::vector<std::vector<Math::Vector3>> points;
    /// Per joint: its bind-pose position in model space (the translation of the inverse of its inverse bind matrix).
    std::vector<Math::Vector3> bindPositions;
};

/// Returns false, leaving `outRegions` untouched, when the mesh is not skinned or its skinning data is invalid, or a
/// joint's inverse bind matrix cannot be inverted.
[[nodiscard]] bool TryCollectJointRegions(const MeshAsset& mesh, float minimumWeight, std::size_t maximumPointsPerJoint,
                                          MeshJointRegions& outRegions);

} // namespace UVE::Asset
