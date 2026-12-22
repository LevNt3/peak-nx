#version 460

layout (location = 0) in vec3 inWorldNormal;
layout (location = 1) in vec2 inUV;
layout (location = 2) in vec3 inWorldPos;

layout (std140, binding = 0) uniform FrameUBO {
    mat4 uViewProj;
    vec4 uSunDir;
    vec4 uEyePos;
};

layout (std140, binding = 1) uniform DrawUBO {
    mat4 uModel;
    vec4 uBaseColor;
    uvec4 uFlags; // x = hasTex, y = matFlags
};

layout (binding = 0) uniform sampler2D uAlbedo;

layout (location = 0) out vec4 outColor;

void main()
{
    vec4 tex = (uFlags.x != 0u) ? texture(uAlbedo, inUV) : vec4(1.0);
    vec4 albedo = tex * uBaseColor;

    // Simple alpha cutout for foliage cards
    if ((uFlags.y & 1u) != 0u && albedo.a < 0.45)
        discard;

    vec3 n = normalize(inWorldNormal);
    float ndl = max(dot(n, normalize(uSunDir.xyz)), 0.0);
    float hemi = n.y * 0.5 + 0.5;
    vec3 ambient = mix(vec3(0.24, 0.27, 0.34), vec3(0.55, 0.65, 0.78), hemi);
    vec3 sun = vec3(1.0, 0.96, 0.88) * ndl * 0.85;
    vec3 lit = albedo.rgb * (ambient * 0.65 + sun);

    // Subtle distance fog for depth readability on mountain scenes
    float dist = length(inWorldPos - uEyePos.xyz);
    float fogT = clamp((dist - 120.0) / 900.0, 0.0, 0.75);
    vec3 fogColor = vec3(0.58, 0.74, 0.90);
    outColor = vec4(mix(lit, fogColor, fogT), 1.0);
}
