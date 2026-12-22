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
    vec4 uTopColor;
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

vec3 srgbToLinear(vec3 c)
{
    return pow(max(c, vec3(0.0)), vec3(2.2));
}

vec3 linearToSrgb(vec3 c)
{
    return pow(max(c, vec3(0.0)), vec3(1.0 / 2.2));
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

    vec3 baseLin = srgbToLinear(uBaseColor.rgb);
    vec3 texLin = srgbToLinear(tex.rgb);
    float mask = dot(tex.rgb, vec3(0.299, 0.587, 0.114));

    vec4 albedo;
    if ((uFlags.y & 32u) != 0u) {
        // GD/Water-GD: sunny tropical turquoise ocean + subtle white seafoam waves
        float foam = smoothstep(0.58, 0.85, mask) * 0.45;
        albedo = vec4(mix(baseLin, vec3(0.88, 0.96, 0.98), foam), 0.92);
    } else if ((uFlags.y & 8u) != 0u) {
        // Peak_Standard / Peak_Rock _Texture1 procedural detail modulation
        albedo = vec4(baseLin * mix(0.75, 1.18, mask), uBaseColor.a);
    } else {
        albedo = vec4(texLin * baseLin, tex.a * uBaseColor.a);
    }

    // W/Peak_Rock upward-facing _TopColor blend (golden beach sand, alpine snow, mossy cliff tops)
    if ((uFlags.y & 16u) != 0u) {
        vec3 topLin = srgbToLinear(uTopColor.rgb) * mix(0.86, 1.12, mask);
        float topT = smoothstep(0.42, 0.72, n.y);
        albedo.rgb = mix(albedo.rgb, topLin, topT);
    }

    // Bright stylized tropical daylight (linear space)
    float ndl = max(dot(n, normalize(uSunDir.xyz)), 0.0);
    float hemi = n.y * 0.5 + 0.5;
    vec3 skyAmb = vec3(0.32, 0.46, 0.56);
    vec3 gndAmb = vec3(0.16, 0.17, 0.21);
    vec3 ambient = mix(gndAmb, skyAmb, hemi);
    vec3 sun = vec3(1.05, 0.98, 0.86) * ndl * 0.92;
    vec3 lit = albedo.rgb * (ambient * 0.95 + sun);

    // Distance fog matching PEAK's sunny turquoise-blue atmosphere
    float dist = length(inWorldPos - uEyePos.xyz);
    float fogT = clamp((dist - 160.0) / 860.0, 0.0, 0.88);
    vec3 fogLin = srgbToLinear(vec3(0.55, 0.78, 0.84));
    vec3 finalSrgb = linearToSrgb(mix(lit, fogLin, fogT));

    float outAlpha = ((uFlags.y & 2u) != 0u) ? clamp(albedo.a, 0.08, 0.92) : 1.0;
    outColor = vec4(finalSrgb, outAlpha);
}
