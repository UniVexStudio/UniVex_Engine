// Copyright (c) 2026 Westward Studio. All Rights Reserved.
#include "viewport_studio_camera.h"

#include <array>
#include <utility>
#include <vector>

#include "ae/gizmo/bone_shape.h"
#include "ae/gizmo/gizmo_geometry.h"
#include "viewport_render_pass.h"

namespace AE::App::Viewports {

ViewportStudioCamera::ViewportStudioCamera() {
    m_camera.Settings().allowFullOrbit = true;
}

void ViewportStudioCamera::ApplyStudioFraming(const Editor::Editor::ViewportOverlayState& overlayState) {
    m_camera.SetOrthographic(false);
    if (overlayState.studioFramingSerial != m_appliedStudioFramingSerial) {
        m_appliedStudioFramingSerial = overlayState.studioFramingSerial;
        // Front-facing (+Z) and slightly elevated to present characters and effects clearly.
        constexpr float kFrontYaw = 1.5707963F;
        constexpr float kStudioPitch = 0.10F;
        m_camera.CancelAnimation();
        m_camera.Focus(ae::math::Vec3{overlayState.studioTarget[0], overlayState.studioTarget[1],
                                          overlayState.studioTarget[2]},
                       overlayState.studioRadius);
        m_camera.SetYawPitch(kFrontYaw, kStudioPitch);
    }
}

void ViewportStudioCamera::HandleWheelDolly(const Editor::EditorViewportInput& input) {
    if (input.hovered && input.wheel != 0.0F) {
        m_camera.Dolly(input.wheel);
    }
    m_camera.Update(input.deltaTime);
}

void ViewportStudioCamera::UploadBoneOverlays(ae::app::ViewportRenderPass& renderPass,
                                                    const Editor::Editor::ViewportOverlayState& overlayState) {
    const auto toVec3 = [](const std::array<float, 3>& value) {
        return ae::math::Vec3{value[0], value[1], value[2]};
    };
    std::vector<ae::gizmo::BoneOverlay> bones;
    bones.reserve(overlayState.bones.size());
    for (const auto& bone : overlayState.bones) {
        bones.push_back(ae::gizmo::BoneOverlay{toVec3(bone.head), toVec3(bone.tail), toVec3(bone.side),
                                                      bone.hasLink, toVec3(bone.linkFrom), bone.skeletonSelected,
                                                      bone.boneSelected, bone.hasColour, toVec3(bone.colour),
                                                      bone.jointOnly, bone.helper});
    }
    renderPass.SetBones(std::move(bones));
}

void ViewportStudioCamera::UploadColliderLines(ae::app::ViewportRenderPass& renderPass,
                                                     const Editor::Editor::ViewportOverlayState& overlayState) {
    constexpr float kColliderWireRed = 0.20F;
    constexpr float kColliderWireGreen = 0.95F;
    constexpr float kColliderWireBlue = 0.45F;
    constexpr float kColliderWireWidthPixels = 1.5F;
    constexpr float kColliderHighlightWidthPixels = 2.5F;
    const ae::math::Vec3 wireColour{kColliderWireRed, kColliderWireGreen, kColliderWireBlue};
    const ae::math::Vec3 highlightColour{0.70F, 1.00F, 0.82F};
    const auto toVec3 = [](const std::array<float, 3>& value) {
        return ae::math::Vec3{value[0], value[1], value[2]};
    };
    std::vector<ae::gizmo::GizmoLine> lines;
    lines.reserve(overlayState.colliderLines.size());
    for (const auto& line : overlayState.colliderLines) {
        lines.push_back(ae::gizmo::GizmoLine{toVec3(line.from), toVec3(line.to),
                                                 line.highlighted ? highlightColour : wireColour,
                                                 line.highlighted ? kColliderHighlightWidthPixels
                                                                  : kColliderWireWidthPixels});
    }
    renderPass.SetColliderWireframes(std::move(lines));
}

void ViewportStudioCamera::ExportCameraForHost(const Editor::Editor::ViewportOverlayState& overlayState,
                                                     const int width,
                                                     const int height) const {
    auto& cam = overlayState.viewCamera;
    const ae::math::Vec3 eye = m_camera.Eye();
    const ae::math::Vec3 forward = ae::math::Normalize(m_camera.Target() - eye);
    const ae::math::Vec3 right = ae::math::Normalize(ae::math::Cross(forward, m_camera.Up()));
    const ae::math::Vec3 up = ae::math::Normalize(ae::math::Cross(right, forward));
    cam.valid = true;
    cam.eye = {eye.x, eye.y, eye.z};
    cam.forward = {forward.x, forward.y, forward.z};
    cam.right = {right.x, right.y, right.z};
    cam.up = {up.x, up.y, up.z};
    cam.fovYRadians = m_camera.Settings().fovYRadians;
    cam.nearPlane = m_camera.NearPlane();
    cam.orthographic = m_camera.IsOrthographic();
    cam.orthographicHalfHeight = m_camera.OrthographicHalfHeight();
    cam.width = static_cast<float>(width);
    cam.height = static_cast<float>(height);

    overlayState.gizmoPivotValid = false;
    overlayState.gizmoLines.clear();
    overlayState.gizmoTriangles.clear();
    overlayState.selectionMask.clear();
    overlayState.selectionMaskWidth = overlayState.selectionMaskHeight = 0;
    overlayState.sceneDepth.clear();
    overlayState.sceneDepthWidth = overlayState.sceneDepthHeight = 0;
    overlayState.hostGrid.visible = false;
}

} // namespace AE::App::Viewports
