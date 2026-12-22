#version 460

layout (location = 0) in vec3 inWorldNormal;
layout (location = 1) in vec2 inUV;
layout (location = 2) in vec3 inWorldPos;
layout (location = 3) in vec4 outLightPos;

layout (std140, binding = 0) uniform FrameUBO {
    mat4 uViewProj;
    mat4 uLightViewProj;
    vec4 uSunDir;   // xyz = sunDir, w = time
    vec4 uEyePos;   // xyz = eyePos, w = fogEnd
    vec4 uCamRight; // xyz = right, w = tanHalfFov * aspect
    vec4 uCamUp;    // xyz = up, w = tanHalfFov
    vec4 uCamFwd;   // xyz = fwd, w = fogStart
};

layout (std140, binding = 1) uniform DrawUBO {
    mat4 uModel;
    vec4 uBaseColor;
    vec4 uTopColor;
    vec4 uUvScale;
    uvec4 uFlags;
};

layout (binding = 0) uniform sampler2D uAlbedo;
layout (binding = 1) uniform sampler2D uShadowMap;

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

vec3 srgbToLinear(vec3 c) { return pow(max(c, vec3(0.0)), vec3(2.2)); }
vec3 linearToSrgb(vec3 c) { return pow(max(c, vec3(0.0)), vec3(1.0 / 2.2)); }

float sampleShadowPCF(vec4 lightPos, float ndl)
{
    vec3 proj = lightPos.xyz / max(lightPos.w, 1e-5);
    vec2 uv = proj.xy * 0.5 + 0.5;
    // Fade shadows smoothly near the edges of the 110m shadow box
    vec2 edge = abs(proj.xy);
    float boxFade = 1.0 - smoothstep(0.82, 0.98, max(edge.x, edge.y));
    if (boxFade <= 0.001 || proj.z <= 0.0 || proj.z >= 1.0)
        return 1.0;

    float bias = max(0.0018 * (1.0 - ndl), 0.00055);
    float texel = 1.0 / 1024.0;
    float lit = 0.0;
    // 4-tap rotated PCF for crisp soft sun shadows
    lit += (proj.z - bias <= texture(uShadowMap, uv + vec2(-0.7, -0.4) * texel).r) ? 1.0 : 0.0;
    lit += (proj.z - bias <= texture(uShadowMap, uv + vec2( 0.7, -0.3) * texel).r) ? 1.0 : 0.0;
    lit += (proj.z - bias <= texture(uShadowMap, uv + vec2(-0.3,  0.7) * texel).r) ? 1.0 : 0.0;
    lit += (proj.z - bias <= texture(uShadowMap, uv + vec2( 0.4,  0.7) * texel).r) ? 1.0 : 0.0;
    return mix(1.0, lit * 0.25, boxFade);
}

void main()
{
    vec3 n = normalize(inWorldNormal);
    if (!gl_FrontFacing)
        n = -n;

    float time = uSunDir.w;
    vec4 tex = vec4(1.0);
    if (uFlags.x != 0u) {
        if ((uFlags.y & 32u) != 0u) {
            // Animated dual-layer tropical ocean foam
            vec2 wuv1 = inWorldPos.xz * uUvScale.x + vec2(time * 0.015, time * 0.011);
            vec2 wuv2 = inWorldPos.xz * (uUvScale.x * 1.45) - vec2(time * 0.012, time * 0.018);
            tex = 0.5 * (texture(uAlbedo, wuv1) + texture(uAlbedo, wuv2));
        } else if ((uFlags.y & 4u) != 0u) {
            tex = sampleTriplanar(inWorldPos, n, uUvScale.x);
        } else {
            tex = texture(uAlbedo, inUV);
        }
    }

    if ((uFlags.y & 1u) != 0u) {
        float cut = (uFlags.x != 0u) ? tex.a : uBaseColor.a;
        if (cut < 0.45)
            discard;
    }

    vec3 baseLin = srgbToLinear(uBaseColor.rgb);
    vec3 texLin = srgbToLinear(tex.rgb);
    float mask = dot(tex.rgb, vec3(0.299, 0.587, 0.114));

    // Screen-space micro-bump from texture gradient -> chiseled rock/bark/sand surface detail!
    vec3 dpdx = dFdx(inWorldPos);
    vec3 dpdy = dFdy(inWorldPos);
    float dmdx = dFdx(mask);
    float dmdy = dFdy(mask);
    float bumpStr = ((uFlags.y & 8u) != 0u) ? 0.38 : 0.14;
    if ((uFlags.y & 32u) != 0u) bumpStr = 0.28;
    vec3 surfGrad = cross(dpdy, n) * dmdx + cross(n, dpdx) * dmdy;
    float gradLen = length(surfGrad);
    vec3 bumpN = (gradLen > 1e-5) ? normalize(n - (surfGrad / max(gradLen, 0.05)) * (bumpStr * min(gradLen, 0.35))) : n;

    vec4 albedo;
    if ((uFlags.y & 32u) != 0u) {
        float foam = smoothstep(0.56, 0.80, mask) * 0.55;
        albedo = vec4(mix(baseLin, vec3(0.92, 0.98, 1.0), foam), 0.94);
    } else if ((uFlags.y & 8u) != 0u) {
        // Stronger painterly rock/tile variation so shaded cliffs never look flat
        albedo = vec4(baseLin * mix(0.62, 1.32, mask), uBaseColor.a);
    } else {
        albedo = vec4(texLin * baseLin, tex.a * uBaseColor.a);
    }

    // W/Peak_Rock upward-facing _TopColor blend (golden beach sand, grassy/snowy ledges)
    if ((uFlags.y & 16u) != 0u) {
        vec3 topLin = srgbToLinear(uTopColor.rgb) * mix(0.82, 1.18, mask);
        float topT = smoothstep(0.40, 0.70, bumpN.y);
        albedo.rgb = mix(albedo.rgb, topLin, topT);
    }

    vec3 sunDir = normalize(uSunDir.xyz);
    vec3 viewDir = normalize(uEyePos.xyz - inWorldPos);
    float rawNdl = dot(bumpN, sunDir);
    float shadow = ((uFlags.y & 32u) != 0u) ? 1.0 : sampleShadowPCF(outLightPos, max(rawNdl, 0.0));

    // PEAK stylized lighting: crisp warm sunlight + stylized ramp + cool blue-teal shadow bounce
    float sunRamp = smoothstep(-0.06, 0.28, rawNdl) * (0.45 + 0.55 * max(rawNdl, 0.0));
    float hemi = bumpN.y * 0.5 + 0.5;
    vec3 skyAmb = vec3(0.32, 0.45, 0.58);      // cool sky bounce into shadowed rock faces
    vec3 gndAmb = vec3(0.18, 0.16, 0.15);      // warm sand/earth bounce underneath
    vec3 ambient = mix(gndAmb, skyAmb, hemi);
    vec3 sunCol = vec3(1.18, 1.06, 0.88) * sunRamp * shadow;

    // Subtle specular highlight (crisp glint on water & wet rock/metal)
    vec3 halfV = normalize(sunDir + viewDir);
    float specPow = ((uFlags.y & 32u) != 0u) ? 64.0 : 24.0;
    float specAmt = ((uFlags.y & 32u) != 0u) ? 0.65 : 0.08;
    vec3 spec = vec3(1.0, 0.96, 0.86) * pow(max(dot(bumpN, halfV), 0.0), specPow) * specAmt * shadow;

    // Subtle sky Fresnel rim light so shadowed foreground cliffs separate cleanly from background
    float fresnel = pow(1.0 - max(dot(bumpN, viewDir), 0.0), 3.2);
    vec3 rim = vec3(0.36, 0.54, 0.66) * fresnel * (0.20 + 0.15 * hemi);

    vec3 lit = albedo.rgb * (ambient * 0.92 + sunCol) + spec + rim;

    // Dense atmospheric fog matched to sky horizon -> 100% hides render-distance cutoff!
    float dist = length(inWorldPos - uEyePos.xyz);
    float fogStart = uCamFwd.w;
    float fogEnd = max(uEyePos.w, fogStart + 20.0);
    float linFog = smoothstep(fogStart, fogEnd, dist);
    float expFog = 1.0 - exp(-pow(dist / (fogEnd * 0.72), 2.0));
    float heightMist = exp(-max(inWorldPos.y - 4.0, 0.0) * 0.018) * smoothstep(25.0, fogEnd * 0.8, dist) * 0.35;
    float fogT = clamp(max(linFog, expFog * 0.78) + heightMist, 0.0, 1.0);
    // Guarantee 100% opaque fog right before the cull plane
    fogT = mix(fogT, 1.0, smoothstep(fogEnd * 0.82, fogEnd, dist));

    vec3 fogLin = srgbToLinear(vec3(0.67, 0.85, 0.88)); // matches sky.frag horizonCol!
    vec3 finalSrgb = linearToSrgb(mix(lit, fogLin, fogT));

    float outAlpha = ((uFlags.y & 2u) != 0u) ? clamp(albedo.a, 0.08, 0.92) : 1.0;
    outColor = vec4(finalSrgb, outAlpha);
}
