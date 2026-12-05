#version 450 core

#ifdef VERTEX_SHADER
layout(location = 0) in vec3 aPosition;
#if defined(AE_ALPHA_CUTOUT) || defined(AE_MATERIAL_GRAPH_VERTEX)
layout(location = 2) in vec2 aTexCoord;
#endif
#ifdef AE_ALPHA_CUTOUT
out vec2 vTexCoord;
#endif
#if defined(AE_MATERIAL_GRAPH) && defined(AE_MATERIAL_GRAPH_VERTEX)
layout(location = 1) in vec3 aNormal;
#endif

#if defined(AE_INSTANCED) || defined(AE_INDIRECT_INSTANCED)
// The instanced shadow variant, mirroring lit_shadowed_3d.glsl's arrangement: same define name,
// same binding 0, same transposed upload convention, same uInstanceBaseIndex + gl_InstanceID
// indexing. One rule across both shaders rather than two.
//
// Only the model matrix is needed here - a depth-only pass has no normals to transform - so this
// binds one buffer where the lit shader binds three. The base-index buffer is still required
// because gl_InstanceID restarts at zero for every draw while the frame shares one upload.
layout(std430, binding = 0) readonly buffer InstanceTransformBlock {
    mat4 instanceModels[];
};
layout(std430, binding = 2) readonly buffer InstanceBaseBlock {
    int uInstanceBaseIndex;
};
#ifdef AE_INDIRECT_INSTANCED
layout(std430, binding = 3) readonly buffer VisibleIndexBlock {
    uint visibleIndices[];
};
#endif
#else
uniform mat4 uModel;
#endif
uniform mat4 uLightSpaceMatrix;

#if defined(AE_MATERIAL_GRAPH) && defined(AE_MATERIAL_GRAPH_VERTEX)
// A graph that writes World Offset moves the vertex, so the depth this pass writes has to come
// from the moved vertex: otherwise the object casts the shadow of a shape it no longer has. Only
// the displacement is read here - the rest of the graph's surface is the fragment shader's
// business. The maps and the camera are declared again because the lit shader's declarations live
// in a different stage and a different program.
uniform sampler2D uAlbedoTexture;
uniform sampler2D uNormalTexture;
uniform sampler2D uMetallicRoughnessTexture;
uniform sampler2D uAOTexture;
uniform sampler2D uEmissiveTexture;
uniform vec3 uViewPosition;
uniform mat4 uNormalMatrix;
vec3 AeVertexSafeNormalize(vec3 value) {
    float lengthSquared = dot(value, value);
    return lengthSquared > 1.0e-8 ? value * inversesqrt(lengthSquared) : vec3(0.0, 0.0, 1.0);
}
#endif
// AE_MATERIAL_GRAPH_VERTEX_DECLARATIONS
void main() {
#if defined(AE_INDIRECT_INSTANCED)
    mat4 model = instanceModels[uInstanceBaseIndex + int(visibleIndices[gl_InstanceID])];
#elif defined(AE_INSTANCED)
    mat4 model = instanceModels[uInstanceBaseIndex + gl_InstanceID];
#else
    mat4 model = uModel;
#endif
#ifdef AE_ALPHA_CUTOUT
    vTexCoord = aTexCoord;
#endif
    vec4 world = model * vec4(aPosition, 1.0);
#if defined(AE_MATERIAL_GRAPH) && defined(AE_MATERIAL_GRAPH_VERTEX)
    aeCameraPosition = uViewPosition;
    aeObjectPosition = model[3].xyz;
    // Scale-invariant object space, the same convention the lit shader feeds the graph, so one
    // graph displaces the same vertex the same way in the shadow map and in the scene.
    aeObjectVertex = aPosition * vec3(max(length(model[0].xyz), 1.0e-5),
                                      max(length(model[1].xyz), 1.0e-5),
                                      max(length(model[2].xyz), 1.0e-5));
    AeMaterialSurface shadowSurface = EvaluateMaterialGraph(
        aTexCoord,
        AeVertexSafeNormalize(mat3(uNormalMatrix) * aNormal),
        AeVertexSafeNormalize(uViewPosition - world.xyz),
        world.xyz,
        uGraphTime);
    world.xyz += shadowSurface.worldOffset;
#endif
    gl_Position = uLightSpaceMatrix * world;
}
#endif

#ifdef FRAGMENT_SHADER
#ifdef AE_ALPHA_CUTOUT
in vec2 vTexCoord;
uniform sampler2D uAlbedoTexture;
uniform float uAlphaCutoff;
uniform vec3 uUvScale;
uniform vec3 uUvOffset;
#endif

void main() {
#ifdef AE_ALPHA_CUTOUT
    vec2 scale = dot(uUvScale.xy, uUvScale.xy) > 0.0 ? uUvScale.xy : vec2(1.0);
    vec2 uv = vTexCoord * scale + uUvOffset.xy;
    if (uAlphaCutoff > 0.0 && texture(uAlbedoTexture, uv).a < uAlphaCutoff) {
        discard;
    }
#endif
}
#endif
