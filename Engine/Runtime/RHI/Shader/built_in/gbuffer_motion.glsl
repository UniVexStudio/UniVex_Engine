#version 450 core

// Screen-space GBuffer Normal + Motion Vector resolve pass.
// Location 0 writes view-space geometric normal (packed [0,1]) and validity mask.
// Location 1 writes screen-space UV velocity (prevUv - currentUv) for TAA, SSR, and motion blur.

#ifdef VERTEX_SHADER
out vec2 vTexCoord;

void main() {
    vec2 position = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2);
    vTexCoord = position;
    gl_Position = vec4(position * 2.0 - 1.0, 0.0, 1.0);
}
#endif

#ifdef FRAGMENT_SHADER
in vec2 vTexCoord;
layout(location = 0) out vec4 FragNormalRoughness;
layout(location = 1) out vec4 FragVelocity;

uniform sampler2D uDepthTexture;
uniform mat4 uInverseViewProjection;
uniform mat4 uPreviousViewProjection;
uniform mat4 uInverseProjection;
uniform int uOrthographic;
uniform float uDepthNdcScale;
uniform float uDepthNdcBias;
uniform float uProjA;
uniform float uProjB;
uniform float uInvProjX;
uniform float uInvProjY;
uniform int uFastReconstruct;
uniform int uHistoryValid;
uniform float uCameraFar;

float DecodeNdcDepth(float depthSample) {
    float scale = uDepthNdcScale != 0.0 ? uDepthNdcScale : 2.0;
    float bias = uDepthNdcScale != 0.0 ? uDepthNdcBias : -1.0;
    return depthSample * scale + bias;
}

vec3 ReconstructViewPos(vec2 uv, float depthSample) {
    float ndcZ = DecodeNdcDepth(depthSample);
    vec2 ndcXY = uv * 2.0 - 1.0;
    if (uFastReconstruct != 0 && uOrthographic == 0) {
        float viewZ = uProjB / max(uProjA - ndcZ, 1.0e-6);
        float negZ = -viewZ;
        return vec3(ndcXY.x * negZ * uInvProjX, ndcXY.y * negZ * uInvProjY, viewZ);
    }
    vec4 view = uInverseProjection * vec4(ndcXY, ndcZ, 1.0);
    return view.xyz / max(abs(view.w), 1.0e-5);
}

vec3 ReconstructViewNormal(vec2 uv, vec3 centerViewPos) {
    vec2 texel = 1.0 / max(vec2(textureSize(uDepthTexture, 0)), vec2(1.0));
    vec2 halfTexel = texel * 0.5;
    vec2 uvL = clamp(uv - vec2(texel.x, 0.0), halfTexel, vec2(1.0) - halfTexel);
    vec2 uvR = clamp(uv + vec2(texel.x, 0.0), halfTexel, vec2(1.0) - halfTexel);
    vec2 uvD = clamp(uv - vec2(0.0, texel.y), halfTexel, vec2(1.0) - halfTexel);
    vec2 uvU = clamp(uv + vec2(0.0, texel.y), halfTexel, vec2(1.0) - halfTexel);

    float dL = texture(uDepthTexture, uvL).r;
    float dR = texture(uDepthTexture, uvR).r;
    float dD = texture(uDepthTexture, uvD).r;
    float dU = texture(uDepthTexture, uvU).r;

    vec3 pL = dL < 0.999999 ? ReconstructViewPos(uvL, dL) : centerViewPos;
    vec3 pR = dR < 0.999999 ? ReconstructViewPos(uvR, dR) : centerViewPos;
    vec3 pD = dD < 0.999999 ? ReconstructViewPos(uvD, dD) : centerViewPos;
    vec3 pU = dU < 0.999999 ? ReconstructViewPos(uvU, dU) : centerViewPos;

    vec3 dPdx = (dR < 0.999999 && dL < 0.999999)
                    ? (abs(pR.z - centerViewPos.z) < abs(centerViewPos.z - pL.z)
                           ? (pR - centerViewPos)
                           : (centerViewPos - pL))
                    : (dR < 0.999999 ? (pR - centerViewPos)
                                     : (dL < 0.999999 ? (centerViewPos - pL) : vec3(1.0, 0.0, 0.0)));
    vec3 dPdy = (dU < 0.999999 && dD < 0.999999)
                    ? (abs(pU.z - centerViewPos.z) < abs(centerViewPos.z - pD.z)
                           ? (pU - centerViewPos)
                           : (centerViewPos - pD))
                    : (dU < 0.999999 ? (pU - centerViewPos)
                                     : (dD < 0.999999 ? (centerViewPos - pD) : vec3(0.0, 1.0, 0.0)));

    vec3 n = cross(dPdx, dPdy);
    float nLenSq = dot(n, n);
    vec3 normal = nLenSq > 1.0e-12 ? n * inversesqrt(nLenSq) : vec3(0.0, 0.0, 1.0);
    vec3 towardEye = uOrthographic != 0 ? vec3(0.0, 0.0, 1.0) : -centerViewPos;
    if (dot(normal, towardEye) < 0.0) {
        normal = -normal;
    }
    return normal;
}

void main() {
    float depth = texture(uDepthTexture, vTexCoord).r;
    bool isSky = depth >= 0.999999;
    vec3 viewNormal = vec3(0.0, 0.0, 1.0);
    float normDepth = 1.0;
    if (!isSky) {
        vec3 viewPos = ReconstructViewPos(vTexCoord, depth);
        viewNormal = ReconstructViewNormal(vTexCoord, viewPos);
        normDepth = clamp(-viewPos.z / max(uCameraFar, 1.0), 0.0, 1.0);
    }
    FragNormalRoughness = vec4(viewNormal * 0.5 + 0.5, isSky ? 0.0 : 1.0);

    vec2 velocity = vec2(0.0);
    float validReproj = 0.0;
    if (uHistoryValid != 0) {
        float ndcZ = DecodeNdcDepth(depth);
        vec4 worldPos = uInverseViewProjection * vec4(vTexCoord * 2.0 - 1.0, ndcZ, 1.0);
        if (abs(worldPos.w) > 1.0e-5) {
            vec4 prevClip = uPreviousViewProjection * (worldPos / worldPos.w);
            if (abs(prevClip.w) > 1.0e-5) {
                vec2 prevUv = (prevClip.xy / prevClip.w) * 0.5 + 0.5;
                velocity = prevUv - vTexCoord;
                validReproj = (prevUv.x >= 0.0 && prevUv.x <= 1.0 && prevUv.y >= 0.0 && prevUv.y <= 1.0) ? 1.0 : 0.0;
            }
        }
    }
    FragVelocity = vec4(velocity, validReproj, normDepth);
}
#endif
