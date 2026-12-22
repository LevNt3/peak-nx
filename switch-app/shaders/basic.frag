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

// Exact same 3-stop sky + sun halo function as sky.frag so 100% fogged terrain dissolves seamlessly into the sky
vec3 evalSkySrgb(vec3 dir, vec3 sun)
{
    vec3 horizonCol = vec3(0.68, 0.85, 0.89);
    vec3 midSkyCol  = vec3(0.42, 0.74, 0.87);
    vec3 zenithCol  = vec3(0.22, 0.52, 0.75);
    float h = clamp(dir.y, 0.0, 1.0);
    vec3 sky = mix(horizonCol, midSkyCol, smoothstep(0.0, 0.34, h));
    sky = mix(sky, zenithCol, smoothstep(0.30, 0.88, h));
    float sunDot = max(dot(dir, sun), 0.0);
    sky += vec3(1.0, 0.92, 0.72) * (pow(sunDot, 10.0) * 0.22 + pow(sunDot, 80.0) * 0.35);
    float horFade = smoothstep(0.14, -0.02, dir.y);
    sky = mix(sky, horizonCol, horFade * 0.78);
    return clamp(sky, 0.0, 1.0);
}

float sampleShadowPCF(vec4 lightPos, float ndl)
{
    vec3 proj = lightPos.xyz / max(lightPos.w, 1e-5);
    vec2 uv = proj.xy * 0.5 + 0.5;
    // Fade shadows smoothly near the edges of the 112m shadow box
    vec2 edge = abs(proj.xy);
    float boxFade = 1.0 - smoothstep(0.80, 0.98, max(edge.x, edge.y));
    if (boxFade <= 0.001 || proj.z <= 0.0 || proj.z >= 1.0)
        return 1.0;

    float bias = max(0.0022 * (1.0 - ndl), 0.0006);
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
    vec3 viewDir = normalize(uEyePos.xyz - inWorldPos);
    vec3 n = normalize(inWorldNormal);
    // Only flip normals for double-sided alpha-cutout foliage / transparent sheets (never flip solid CW meshes!)
    if ((uFlags.y & 3u) != 0u && dot(n, viewDir) < 0.0)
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

    // Screen-space micro-bump from texture gradient for chiseled rock/bark/sand surface detail
    vec3 dpdx = dFdx(inWorldPos);
    vec3 dpdy = dFdy(inWorldPos);
    float dmdx = dFdx(mask);
    float dmdy = dFdy(mask);
    float bumpStr = ((uFlags.y & 8u) != 0u) ? 0.34 : 0.12;
    if ((uFlags.y & 32u) != 0u) bumpStr = 0.26;
    vec3 surfGrad = cross(dpdy, n) * dmdx + cross(n, dpdx) * dmdy;
    float gradLen = length(surfGrad);
    vec3 bumpN = (gradLen > 1e-5) ? normalize(n - (surfGrad / max(gradLen, 0.05)) * (bumpStr * min(gradLen, 0.35))) : n;

    vec4 albedo;
    if ((uFlags.y & 32u) != 0u) {
        float foam = smoothstep(0.56, 0.80, mask) * 0.55;
        albedo = vec4(mix(baseLin, vec3(0.92, 0.98, 1.0), foam), 0.94);
    } else if ((uFlags.y & 8u) != 0u) {
        albedo = vec4(baseLin * mix(0.68, 1.24, mask), uBaseColor.a);
    } else {
        albedo = vec4(texLin * baseLin, tex.a * uBaseColor.a);
    }

    // W/Peak_Rock upward-facing _TopColor blend (golden beach sand, grassy/snowy ledges)
    if ((uFlags.y & 16u) != 0u) {
        vec3 topLin = srgbToLinear(uTopColor.rgb) * mix(0.86, 1.14, mask);
        float topT = smoothstep(0.42, 0.72, bumpN.y);
        albedo.rgb = mix(albedo.rgb, topLin, topT);
    }

    vec3 sunDir = normalize(uSunDir.xyz);
    float rawNdl = dot(bumpN, sunDir);
    float shadow = ((uFlags.y & 32u) != 0u) ? 1.0 : sampleShadowPCF(outLightPos, max(rawNdl, 0.0));

    // Balanced linear-space PEAK stylized lighting (rich cool sky shadows, warm sunlight, zero blowout)
    float sunRamp = smoothstep(-0.04, 0.22, rawNdl) * (0.35 + 0.65 * max(rawNdl, 0.0));
    float hemi = bumpN.y * 0.5 + 0.5;
    vec3 skyAmb = vec3(0.11, 0.17, 0.23);
    vec3 gndAmb = vec3(0.07, 0.06, 0.05);
    vec3 ambient = mix(gndAmb, skyAmb, hemi);
    vec3 sunCol = vec3(0.96, 0.89, 0.76) * sunRamp * shadow;

    // Crisp sun specular highlight (stronger on water, subtle on rock/props)
    vec3 halfV = normalize(sunDir + viewDir);
    float specPow = ((uFlags.y & 32u) != 0u) ? 64.0 : 28.0;
    float specAmt = ((uFlags.y & 32u) != 0u) ? 0.55 : 0.05;
    vec3 spec = vec3(1.0, 0.95, 0.84) * pow(max(dot(bumpN, halfV), 0.0), specPow) * specAmt * shadow;

    // Subtle grazing sky rim light scaled by surface albedo so dark objects never wash out
    float fresnel = pow(1.0 - max(dot(bumpN, viewDir), 0.0), 4.0);
    vec3 rim = vec3(0.12, 0.20, 0.28) * fresnel * (0.12 + 0.16 * hemi) * (0.25 + 0.75 * albedo.rgb);

    vec3 lit = albedo.rgb * (ambient + sunCol) + spec + rim;
    // Soft highlight rolloff prevents clipped/overexposed whites while keeping midtones punchy
    lit = lit / (vec3(1.0) + lit * 0.18);

    // Sky-matched atmospheric distance fog: 0% near camera, reaches 100% exact sky color before cull plane
    float dist = length(inWorldPos - uEyePos.xyz);
    float fogStart = uCamFwd.w;
    float fogEnd = max(uEyePos.w, fogStart + 25.0);
    float linFog = smoothstep(fogStart, fogEnd, dist);
    float expHaze = 1.0 - exp(-pow(max(dist - fogStart * 0.6, 0.0) / (fogEnd * 0.65), 1.8));
    float fogT = clamp(max(linFog, expHaze * smoothstep(fogStart * 0.6, fogEnd * 0.88, dist)), 0.0, 1.0);
    fogT = mix(fogT, 1.0, smoothstep(fogEnd * 0.78, fogEnd, dist));

    vec3 fogLin = srgbToLinear(evalSkySrgb(-viewDir, sunDir));
    vec3 finalSrgb = linearToSrgb(mix(lit, fogLin, fogT));

    float outAlpha = ((uFlags.y & 2u) != 0u) ? clamp(albedo.a, 0.08, 0.92) : 1.0;
    outColor = vec4(finalSrgb, outAlpha);
}
