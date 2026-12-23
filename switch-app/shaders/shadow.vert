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
    vec4 uSkyTop;
    vec4 uSkyMid;
    vec4 uSkyHor;
    vec4 uSunCol;
    vec4 uAmbSky;
    vec4 uPointPos;
    vec4 uPointCol;
};

layout (std140, binding = 1) uniform DrawUBO {
    mat4 uModel;
    vec4 uBaseColor;
    vec4 uTopColor;
    vec4 uUvScale;
    uvec4 uFlags;
};

layout (location = 0) out vec2 outUV;

void main()
{
    gl_Position = uLightViewProj * uModel * vec4(inPos, 1.0);
    // ShaderGraph GD/FoliageGD ignores _Shape_ST (12x12 inspector leftover) on alpha-cutout foliage
    vec2 uvScale = ((uFlags.y & 1u) != 0u && uUvScale.x > 6.0) ? vec2(1.0) : uUvScale.xy;
    outUV = inUV * uvScale;
}
