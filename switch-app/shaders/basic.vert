#version 460

layout (location = 0) in vec3 inPos;
layout (location = 1) in vec3 inNormal;
layout (location = 2) in vec2 inUV;
layout (location = 3) in vec4 inModel0;
layout (location = 4) in vec4 inModel1;
layout (location = 5) in vec4 inModel2;
layout (location = 6) in vec4 inModel3;

layout (std140, binding = 0) uniform FrameUBO {
    mat4 uViewProj;
    mat4 uLightViewProj;
    vec4 uSunDir;   // xyz = sunDir, w = time
    vec4 uEyePos;   // xyz = eyePos, w = fogEnd
    vec4 uCamRight; // xyz = right, w = tanHalfFov * aspect
    vec4 uCamUp;    // xyz = up, w = tanHalfFov
    vec4 uCamFwd;   // xyz = fwd, w = fogStart
    vec4 uSkyTop;   // rgb = sRGB top sky, w = fogMul
    vec4 uSkyMid;   // rgb = sRGB mid sky, w = shadowScale
    vec4 uSkyHor;   // rgb = sRGB horizon sky, w = unused
    vec4 uSunCol;   // rgb = linear sun color, w = unused
    vec4 uAmbSky;   // rgb = linear sky ambient, w = unused
    vec4 uPointPos; // xyz = dynamic point light world pos, w = radius (0 = off)
    vec4 uPointCol; // rgb = linear point light color, w = nightFactor (0..1)
};

layout (std140, binding = 1) uniform DrawUBO {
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
    mat4 modelMat = mat4(inModel0, inModel1, inModel2, inModel3);
    vec4 worldPos = modelMat * vec4(inPos, 1.0);
    float time = uSunDir.w;
    // Gentle tropical wind sway on alpha-cutout palm fronds & shore beach grass
    if ((uFlags.y & 1u) != 0u) {
        float gust = sin(time * 2.1 + worldPos.x * 0.24 + worldPos.z * 0.19)
                   + 0.45 * cos(time * 3.7 + worldPos.y * 0.35);
        float weight = clamp(inUV.y, 0.0, 1.0) * 0.085;
        worldPos.x += gust * weight;
        worldPos.z += gust * weight * 0.65;
    }
    // Subtle rolling ocean swell on GD/Water-GD surfaces
    if ((uFlags.y & 32u) != 0u) {
        worldPos.y += sin(time * 1.35 + worldPos.x * 0.09 + worldPos.z * 0.07) * 0.16
                    + cos(time * 0.95 - worldPos.x * 0.05 + worldPos.z * 0.11) * 0.10;
    }
    gl_Position = uViewProj * worldPos;
    outWorldPos = worldPos.xyz;
    mat3 m3 = mat3(modelMat);
    float det = determinant(m3);
    mat3 nMat = (abs(det) > 1e-6) ? transpose(inverse(m3)) : m3;
    outWorldNormal = normalize(nMat * inNormal);
    // ShaderGraph GD/FoliageGD samples _Shape with raw UV0 (ignores leftover 12x12 _Shape_ST)
    vec2 uvScale = ((uFlags.y & 1u) != 0u && uUvScale.x > 6.0) ? vec2(1.0) : uUvScale.xy;
    outUV = inUV * uvScale;
    outLightPos = uLightViewProj * worldPos;
}
