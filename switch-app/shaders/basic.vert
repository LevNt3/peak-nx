#version 460

layout (location = 0) in vec3 inPos;
layout (location = 1) in vec3 inNormal;
layout (location = 2) in vec2 inUV;

layout (std140, binding = 0) uniform FrameUBO {
    mat4 uViewProj;
    mat4 uLightViewProj;
    vec4 uSunDir;   // xyz = sunDir, w = time
    vec4 uEyePos;   // xyz = eyePos, w = fogEnd
    vec4 uCamRight; // xyz = right, w = tanHalfFov * aspect
    vec4 uCamUp;    // xyz = up, w = tanHalfFov
    vec4 uCamFwd;   // xyz = fwd, w = fogStart
    vec4 uSkyTop;   // rgb = sRGB top sky, w = fogMul
    vec4 uSkyMid;   // rgb = sRGB mid sky, w = unused
    vec4 uSkyHor;   // rgb = sRGB horizon sky, w = unused
    vec4 uSunCol;   // rgb = linear sun color, w = unused
    vec4 uAmbSky;   // rgb = linear sky ambient, w = unused
    vec4 uPointPos; // xyz = dynamic point light world pos, w = radius (0 = off)
    vec4 uPointCol; // rgb = linear point light color, w = nightFactor (0..1)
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
layout (location = 3) out vec4 outLightPos;

void main()
{
    vec4 worldPos = uModel * vec4(inPos, 1.0);
    gl_Position = uViewProj * worldPos;
    outWorldPos = worldPos.xyz;
    mat3 m3 = mat3(uModel);
    float det = determinant(m3);
    mat3 nMat = (abs(det) > 1e-6) ? transpose(inverse(m3)) : m3;
    outWorldNormal = normalize(nMat * inNormal);
    // ShaderGraph GD/FoliageGD samples _Shape with raw UV0 (ignores leftover 12x12 _Shape_ST)
    vec2 uvScale = ((uFlags.y & 1u) != 0u && uUvScale.x > 6.0) ? vec2(1.0) : uUvScale.xy;
    outUV = inUV * uvScale;
    outLightPos = uLightViewProj * worldPos;
}
