#version 450 core

#ifdef VERTEX_SHADER
layout(location = 0) in vec2 aPos;
layout(location = 1) in vec2 aUV;
layout(location = 2) in vec4 aColor;
layout(location = 3) in vec4 aS0;
layout(location = 4) in vec4 aS1;

uniform vec2 uSize;

out vec2 vUV;
out vec4 vColor;
out vec4 vS0;
out vec4 vS1;

void main() {
    vUV = aUV;
    vColor = aColor;
    vS0 = aS0;
    vS1 = aS1;
    vec2 safeSize = max(uSize, vec2(1.0));
    gl_Position = vec4(aPos.x / safeSize.x * 2.0 - 1.0,
                       1.0 - aPos.y / safeSize.y * 2.0,
                       0.0,
                       1.0);
}
#endif

#ifdef FRAGMENT_SHADER
in vec2 vUV;
in vec4 vColor;
in vec4 vS0;
in vec4 vS1;

uniform sampler2D uTex;
uniform float uH;

out vec4 oColor;

float cov(float v) {
    return clamp(v, 0.0, 1.0);
}

void main() {
#ifdef AE_VULKAN
    vec2 p = gl_FragCoord.xy;
#else
    vec2 p = vec2(gl_FragCoord.x, uH - gl_FragCoord.y);
#endif
    int mode = int(vS1.w + 0.5);
    vec4 c = vColor;
    if (mode == 1 || mode == 2) {
        vec2 q = abs(p - vS0.xy) - (vS0.zw - vec2(vS1.x));
        float d = length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - vS1.x;
        float a = cov(0.5 - d);
        if (mode == 2) {
            a *= cov(d + vS1.y + 0.5);
        }
        c.a *= a;
    } else if (mode == 3) {
        float d = abs(length(p - vS0.xy) - vS0.z);
        c.a *= cov(vS0.w * 0.5 + 0.5 - d);
    } else if (mode == 4) {
        vec2 a = vS0.xy;
        vec2 b = vS0.zw;
        vec2 ab = b - a;
        float len = max(length(ab), 1.0e-5);
        float dist = abs(ab.x * (p.y - a.y) - ab.y * (p.x - a.x)) / len;
        bool steepAxisY = abs(ab.y) > abs(ab.x);
        float pm = steepAxisY ? p.y : p.x;
        float lo = steepAxisY ? min(a.y, b.y) : min(a.x, b.x);
        float hi = steepAxisY ? max(a.y, b.y) : max(a.x, b.x);
        float px = floor(pm);
        float along = min(px + 1.0, hi) - max(px, lo);
        c.a *= cov((vS1.x + 0.5 - dist) * min(1.0, max(along, 0.0)));
    } else if (mode == 5) {
        float t = texture(uTex, vUV).r;
        c.a *= pow(t, 0.8);
    } else if (mode == 6) {
        c = texture(uTex, vUV);
    }
    oColor = c;
}
#endif
