// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "camera_component.h"

#include <cmath>
#include <numbers>

namespace AE::Scene {
namespace {

[[nodiscard]] bool IsProjectionMode(const CameraProjectionMode projection) noexcept {
    return static_cast<std::uint8_t>(projection) <=
           static_cast<std::uint8_t>(CameraProjectionMode::HumanEye);
}

} // namespace

bool IsCameraComponentValid(const CameraComponent& camera) noexcept {
    return IsProjectionMode(camera.projection) && std::isfinite(camera.fieldOfViewDegrees) &&
           camera.fieldOfViewDegrees >= kMinimumCameraFieldOfViewDegrees &&
           camera.fieldOfViewDegrees < 180.0F && std::isfinite(camera.nearPlane) && camera.nearPlane > 0.0F &&
           std::isfinite(camera.farPlane) && camera.farPlane > camera.nearPlane &&
           std::isfinite(camera.orthographicSize) &&
           camera.orthographicSize >= kMinimumCameraOrthographicSize &&
           std::isfinite(camera.apertureFStop) && camera.apertureFStop >= 0.7F &&
           camera.apertureFStop <= 64.0F &&
           std::isfinite(camera.shutterSpeedSeconds) && camera.shutterSpeedSeconds > 0.0F &&
           camera.shutterSpeedSeconds <= 3600.0F &&
           std::isfinite(camera.iso) && camera.iso >= 10.0F && camera.iso <= 409600.0F;
}

float ComputePhysicalCameraExposure(const CameraComponent& camera) noexcept {
    if (!camera.physicalExposureEnabled || !IsCameraComponentValid(camera)) {
        return 1.0F;
    }
    const float ev100 = std::log2((camera.apertureFStop * camera.apertureFStop) /
                                  camera.shutterSpeedSeconds * (100.0F / camera.iso));
    const float maxLuminance = 1.2F * std::exp2(ev100);
    if (!std::isfinite(maxLuminance) || maxLuminance <= 1.0e-6F) {
        return 1.0F;
    }
    const float exposure = 1.0F / maxLuminance;
    if (exposure < 1.0e-4F) {
        return 1.0e-4F;
    }
    return exposure > 1000.0F ? 1000.0F : exposure;
}

float HumanEyeVerticalFieldOfViewDegrees(const float aspectRatio) noexcept {
    if (!(std::isfinite(aspectRatio) && aspectRatio > 0.0F)) {
        return kHumanEyeCenterVerticalFieldOfViewDegrees;
    }
    const float halfHorizontalRadians =
        kHumanEyeHorizontalFieldOfViewDegrees * (std::numbers::pi_v<float> / 360.0F);
    return 2.0F * std::atan(std::tan(halfHorizontalRadians) / aspectRatio) *
           (180.0F / std::numbers::pi_v<float>);
}

float VerticalFieldOfViewDegrees(const CameraComponent& camera, const float aspectRatio) noexcept {
    if (camera.projection == CameraProjectionMode::HumanEye) {
        return HumanEyeVerticalFieldOfViewDegrees(aspectRatio);
    }
    return camera.fieldOfViewDegrees;
}

float HumanEyeCenterScale(const float aspectRatio) noexcept {
    const float renderHalfRadians =
        HumanEyeVerticalFieldOfViewDegrees(aspectRatio) * (std::numbers::pi_v<float> / 360.0F);
    const float centerHalfRadians =
        kHumanEyeCenterVerticalFieldOfViewDegrees * (std::numbers::pi_v<float> / 360.0F);
    if (!(renderHalfRadians > centerHalfRadians)) {
        return 1.0F;
    }
    const float renderTan = std::tan(renderHalfRadians);
    if (!(renderTan > 0.0F) || !std::isfinite(renderTan)) {
        return 1.0F;
    }
    const float scale = std::tan(centerHalfRadians) / renderTan;
    if (!std::isfinite(scale) || scale <= 0.0F) {
        return 1.0F;
    }
    return scale < 1.0F ? scale : 1.0F;
}

} // namespace AE::Scene
