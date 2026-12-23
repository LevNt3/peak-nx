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
    vec4 uSkyTop;
    vec4 uSkyMid;
    vec4 uSkyHor;
    vec4 uSunCol;
    vec4 uAmbSky;
    vec4 uPointPos;
    vec4 uPointCol;
};

layout (std140, binding = 1) uniform DrawUBO {
    vec4 uBaseColor;
    vec4 uTopColor;
    vec4 uUvScale;
    uvec4 uFlags;
};

layout (location = 0) out vec2 outUV;

void main()
{
    mat4 modelMat = mat4(inModel0, inModel1, inModel2, inModel3);
    vec4 worldPos = modelMat * vec4(inPos, 1.0);
    // Match main pass wind sway on alpha-cutout palm foliage shadows!
    if ((uFlags.y & 1u) != 0u) {
        float time = uSunDir.w;
        float gust = sin(time * 2.1 + worldPos.x * 0.24 + worldPos.z * 0.19)
                   + 0.45 * cos(time * 3.7 + worldPos.y * 0.35);
        float weight = clamp(inUV.y, 0.0, 1.0) * 0.085;
        worldPos.x += gust * weight;
        worldPos.z += gust * weight * 0.65;
    }
    gl_Position = uLightViewProj * worldPos;
    // ShaderGraph GD/FoliageGD ignores _Shape_ST (12x12 inspector leftover) on alpha-cutout foliage
    vec2 uvScale = ((uFlags.y & 1u) != 0u && uUvScale.x > 6.0) ? vec2(1.0) : uUvScale.xy;
    outUV = inUV * uvScale;
}
