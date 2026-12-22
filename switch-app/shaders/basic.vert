#version 460

layout (location = 0) in vec3 inPos;
layout (location = 1) in vec3 inNormal;
layout (location = 2) in vec2 inUV;

layout (std140, binding = 0) uniform FrameUBO {
    mat4 uViewProj;
    vec4 uSunDir;
    vec4 uEyePos;
};

layout (std140, binding = 1) uniform DrawUBO {
    mat4 uModel;
    vec4 uBaseColor;
    vec4 uTopColor;
    vec4 uUvScale; // xy = uvScale (or triplanar scale)
    uvec4 uFlags;  // x = hasTex, y = matFlags
};

layout (location = 0) out vec3 outWorldNormal;
layout (location = 1) out vec2 outUV;
layout (location = 2) out vec3 outWorldPos;

void main()
{
    vec4 worldPos = uModel * vec4(inPos, 1.0);
    gl_Position = uViewProj * worldPos;
    outWorldPos = worldPos.xyz;
    // Assume mostly uniform scale for vertical slice normals
    outWorldNormal = normalize(mat3(uModel) * inNormal);
    outUV = inUV * uUvScale.xy;
}
