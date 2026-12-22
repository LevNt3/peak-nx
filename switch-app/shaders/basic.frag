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
    vec4 uUvScale; // xy = uvScale (or triplanar scale)
    uvec4 uFlags;  // x = hasTex, y = matFlags
};

layout (binding = 0) uniform sampler2D uAlbedo;

layout (location = 0) out vec4 outColor;

vec4 sampleTriplanar(vec3 worldPos, vec3 worldNormal, float scale)
{
    vec3 w = pow(abs(worldNormal), vec3(4.0));
    w /= max(w.x + w.y + w.z, 1e-4);
    vec4 cx = texture(uAlbedo, worldPos.zy * scale);
    vec4 cy = texture(uAlbedo, worldPos.xz * scale);
    vec4 cz = texture(uAlbedo, worldPos.xy * scale);
    return cx * w.x + cy * w.y + cz * w.z;
}

void main()
{
    vec3 n = normalize(inWorldNormal);
    if (!gl_FrontFacing)
        n = -n;

    vec4 tex = vec4(1.0);
    if (uFlags.x != 0u) {
        if ((uFlags.y & 4u) != 0u) {
            tex = sampleTriplanar(inWorldPos, n, uUvScale.x);
        } else {
            tex = texture(uAlbedo, inUV);
        }
    }

    // Alpha cutout for foliage cards (_Shape or _AlphaClip)
    if ((uFlags.y & 1u) != 0u) {
        float cut = (uFlags.x != 0u) ? tex.a : uBaseColor.a;
        if (cut < 0.45)
            discard;
    }

    vec4 albedo;
    if ((uFlags.y & 8u) != 0u) {
        // Peak_Standard _Texture1 procedural detail modulation on top of _BaseColor
        float mask = dot(tex.rgb, vec3(0.299, 0.587, 0.114));
        albedo = vec4(uBaseColor.rgb * mix(0.68, 1.18, mask), uBaseColor.a);
    } else {
        albedo = tex * uBaseColor;
    }

    float ndl = max(dot(n, normalize(uSunDir.xyz)), 0.0);
    float hemi = n.y * 0.5 + 0.5;
    vec3 ambient = mix(vec3(0.28, 0.31, 0.38), vec3(0.58, 0.68, 0.80), hemi);
    vec3 sun = vec3(1.0, 0.96, 0.88) * ndl * 0.85;
    vec3 lit = albedo.rgb * (ambient * 0.65 + sun);

    // Subtle distance fog for depth readability on mountain scenes
    float dist = length(inWorldPos - uEyePos.xyz);
    float fogT = clamp((dist - 140.0) / 900.0, 0.0, 0.72);
    vec3 fogColor = vec3(0.58, 0.74, 0.90);
    float outAlpha = ((uFlags.y & 2u) != 0u) ? clamp(albedo.a, 0.08, 0.92) : 1.0;
    outColor = vec4(mix(lit, fogColor, fogT), outAlpha);
}
