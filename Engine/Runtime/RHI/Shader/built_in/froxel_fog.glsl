#version 430 core

// Compute Froxel Volumetric Fog LUT (16x9x24 frustum froxels packed into a 384x9 2D atlas).
// Each thread traces one (x, y) frustum column across all 24 logarithmic depth slices and stores
// accumulated inscattered radiance (rgb) and transmittance (a) for O(1) compositing.

layout(local_size_x = 8, local_size_y = 8) in;

layout(rgba16f, binding = 0) uniform writeonly image2D uDestFroxelLut;

uniform vec3 uCameraPosition;
uniform vec3 uCameraRight;
uniform vec3 uCameraUp;
uniform vec3 uCameraForward;
uniform float uTanHalfFov;
uniform float uAspect;
uniform int uOrthographic;
uniform float uOrthoHalfHeight;
uniform float uCameraNear;
uniform float uCameraFar;
uniform int uFlipClipY;

uniform int uFogEnabled;
uniform int uFogMode;
uniform float uFogDensity;
uniform float uFogStart;
uniform float uFogEnd;
uniform float uFogHeight;
uniform float uFogHeightFalloff;
uniform vec3 uFogColor;
uniform float uFogSunScatter;
uniform vec3 uSunDirection;
uniform vec3 uSunColor;
uniform float uSunEnergy;
uniform float uLightVolumetricFogEnergy;

uniform int uFogVolumeCount;
uniform vec3 uFogVolumePosition[4];
uniform vec3 uFogVolumeAxisX[4];
uniform vec3 uFogVolumeAxisY[4];
uniform vec3 uFogVolumeAxisZ[4];
uniform vec3 uFogVolumeScale[4];
uniform vec3 uFogVolumeSize[4];
uniform float uFogVolumeDensity[4];
uniform vec3 uFogVolumeAlbedo[4];
uniform vec3 uFogVolumeEmission[4];
uniform float uFogVolumeEdgeFade[4];
uniform float uFogVolumeHeightFalloff[4];
uniform int uFogVolumeShape[4];

const int kFroxelX = 16;
const int kFroxelY = 9;
const int kFroxelZ = 24;

float SafeAxisScale(float s) {
    return abs(s) < 1.0e-4 ? 1.0e-4 : s;
}

float EvaluateVolumeDensity(int index, vec3 worldPoint, out vec3 outAlbedo, out vec3 outEmission) {
    outAlbedo = uFogVolumeAlbedo[index];
    outEmission = uFogVolumeEmission[index];
    vec3 size = uFogVolumeSize[index];
    vec3 halfSize = size * 0.5;
    if (uFogVolumeShape[index] != 4 && (halfSize.x <= 0.0 || halfSize.y <= 0.0 || halfSize.z <= 0.0)) {
        return 0.0;
    }

    vec3 localPoint = vec3(0.0);
    float occupancy = 1.0;
    if (uFogVolumeShape[index] != 4) {
        vec3 delta = worldPoint - uFogVolumePosition[index];
        localPoint = vec3(
            dot(delta, uFogVolumeAxisX[index]) / SafeAxisScale(uFogVolumeScale[index].x),
            dot(delta, uFogVolumeAxisY[index]) / SafeAxisScale(uFogVolumeScale[index].y),
            dot(delta, uFogVolumeAxisZ[index]) / SafeAxisScale(uFogVolumeScale[index].z));
        float distNorm = 0.0;
        if (uFogVolumeShape[index] == 3) {
            distNorm = max(abs(localPoint.x) / halfSize.x,
                           max(abs(localPoint.y) / halfSize.y, abs(localPoint.z) / halfSize.z));
        } else if (uFogVolumeShape[index] == 0) {
            distNorm = length(localPoint / halfSize);
        } else if (uFogVolumeShape[index] == 2) {
            vec2 xz = vec2(localPoint.x / halfSize.x, localPoint.z / halfSize.z);
            distNorm = max(length(xz), abs(localPoint.y) / halfSize.y);
        } else {
            if (localPoint.y < -halfSize.y || localPoint.y > halfSize.y) {
                distNorm = 2.0;
            } else {
                float along = (localPoint.y + halfSize.y) / max(size.y, 1.0e-4);
                float allowed = max(1.0 - along, 1.0e-4);
                vec2 xz = vec2(localPoint.x / halfSize.x, localPoint.z / halfSize.z);
                distNorm = max(abs(localPoint.y) / halfSize.y, length(xz) / allowed);
            }
        }
        if (distNorm > 1.0) {
            return 0.0;
        }
        float fade = uFogVolumeEdgeFade[index];
        occupancy = fade > 0.0 ? (1.0 - smoothstep(1.0 - fade, 1.0, distNorm)) : 1.0;
    }

    float falloff = uFogVolumeHeightFalloff[index];
    float heightTerm = 1.0;
    if (falloff > 0.0) {
        float h = uFogVolumeShape[index] == 4
                      ? (worldPoint.y - uFogVolumePosition[index].y)
                      : (localPoint.y + halfSize.y);
        heightTerm = exp(-max(h, 0.0) * falloff);
    }
    return max(uFogVolumeDensity[index], 0.0) * occupancy * heightTerm;
}

float HenyeyGreensteinPhase(float cosTheta, float g) {
    float g2 = g * g;
    float denom = max(1.0 + g2 - 2.0 * g * cosTheta, 1.0e-3);
    return (1.0 - g2) / (4.0 * 3.14159265 * pow(denom, 1.5));
}

void main() {
    ivec2 tile = ivec2(gl_GlobalInvocationID.xy);
    if (tile.x >= kFroxelX || tile.y >= kFroxelY) {
        return;
    }

    vec2 uv = (vec2(tile) + 0.5) / vec2(float(kFroxelX), float(kFroxelY));
    vec2 ndc = uv * 2.0 - 1.0;
    if (uFlipClipY != 0) {
        ndc.y = -ndc.y;
    }
    float safeAspect = max(uAspect, 1.0e-4);
    float tanHalf = max(uTanHalfFov, 0.0);
    vec3 rayDir = uOrthographic != 0
                      ? normalize(uCameraForward)
                      : normalize(uCameraRight * (ndc.x * tanHalf * safeAspect) +
                                  uCameraUp * (ndc.y * tanHalf) +
                                  uCameraForward);
    vec3 rayOrigin = uOrthographic != 0
                         ? (uCameraPosition +
                            (uCameraRight * (ndc.x * safeAspect) + uCameraUp * ndc.y) * max(uOrthoHalfHeight, 0.0))
                         : uCameraPosition;

    float safeNear = max(uCameraNear, 0.05);
    float safeFar = max(uCameraFar, safeNear + 1.0);
    float depthRatio = safeFar / safeNear;

    vec3 sunDir = length(uSunDirection) > 1.0e-5 ? normalize(uSunDirection) : vec3(0.0, 1.0, 0.0);
    float cosSun = dot(rayDir, sunDir);
    float phase = HenyeyGreensteinPhase(cosSun, 0.62) * (1.0 + max(uFogSunScatter, 0.0) * 6.0);
    float day = smoothstep(-0.08, 0.18, sunDir.y);
    vec3 sunRadiance = max(uSunColor, vec3(0.0)) * max(uSunEnergy, 0.0) * max(uLightVolumetricFogEnergy, 0.0) * day;
    vec3 baseFogScatter = max(uFogColor, vec3(0.0)) + sunRadiance * (phase * 0.35);

    int activeVolumes = clamp(uFogVolumeCount, 0, 4);
    float transmittance = 1.0;
    vec3 accumulatedScatter = vec3(0.0);
    float prevDist = safeNear;

    for (int z = 0; z < kFroxelZ; ++z) {
        float sliceFrac = float(z + 1) / float(kFroxelZ);
        float nextDist = uOrthographic != 0
                             ? mix(safeNear, safeFar, sliceFrac)
                             : (safeNear * pow(depthRatio, sliceFrac));
        float stepLen = max(nextDist - prevDist, 1.0e-4);
        float midDist = 0.5 * (prevDist + nextDist);
        vec3 samplePoint = rayOrigin + rayDir * midDist;

        float sigmaT = 0.0;
        vec3 inScatter = vec3(0.0);
        if (uFogEnabled != 0) {
            float globalDensity = 0.0;
            if (uFogMode == 0) {
                float fogSpan = max(uFogEnd - max(uFogStart, 0.0), 1.0e-3);
                if (midDist >= max(uFogStart, 0.0) && midDist <= uFogEnd) {
                    globalDensity = 1.0 / fogSpan;
                }
            } else if (uFogMode == 2) {
                float k = 1.0 / max(uFogHeightFalloff, 0.01);
                globalDensity = max(uFogDensity, 0.0) * exp(-max(samplePoint.y - uFogHeight, 0.0) * k);
            } else {
                globalDensity = max(uFogDensity, 0.0);
            }
            sigmaT += globalDensity;
            inScatter += baseFogScatter * globalDensity;
        }

        for (int vi = 0; vi < activeVolumes; ++vi) {
            vec3 volAlbedo;
            vec3 volEmission;
            float volDensity = EvaluateVolumeDensity(vi, samplePoint, volAlbedo, volEmission);
            if (volDensity > 0.0) {
                sigmaT += volDensity;
                inScatter += volAlbedo * (max(uFogColor, vec3(0.05)) + sunRadiance * 0.5) * volDensity + volEmission;
            }
        }

        float stepTau = sigmaT * stepLen;
        float stepTransmittance = exp(-stepTau);
        vec3 sliceIntegral = sigmaT > 1.0e-5
                                 ? (inScatter / sigmaT) * (1.0 - stepTransmittance)
                                 : (inScatter * stepLen);
        accumulatedScatter += transmittance * sliceIntegral;
        transmittance *= stepTransmittance;
        prevDist = nextDist;

        imageStore(uDestFroxelLut, ivec2(z * kFroxelX + tile.x, tile.y),
                   vec4(accumulatedScatter, clamp(transmittance, 0.0, 1.0)));
    }
}
