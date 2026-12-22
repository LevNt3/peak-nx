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
    vec3 horizonCol = vec3(0.70, 0.86, 0.90);
    vec3 midSkyCol  = vec3(0.42, 0.74, 0.88);
    vec3 zenithCol  = vec3(0.21, 0.51, 0.76);
    float h = clamp(dir.y, 0.0, 1.0);
    vec3 sky = mix(horizonCol, midSkyCol, smoothstep(0.0, 0.34, h));
    sky = mix(sky, zenithCol, smoothstep(0.30, 0.88, h));
    float sunDot = max(dot(dir, sun), 0.0);
    sky += vec3(1.0, 0.91, 0.70) * (pow(sunDot, 12.0) * 0.16 + pow(sunDot, 96.0) * 0.28);
    float horFade = smoothstep(0.14, -0.02, dir.y);
    sky = mix(sky, horizonCol, horFade * 0.78);
    return clamp(sky, 0.0, 1.0);
}

// Interleaved gradient noise for smooth per-pixel PCF rotation (eliminates blocky shadow stairs)
float ign(vec2 p)
{
    return fract(52.9829189 * fract(dot(p, vec2(0.06711056, 0.00583715))));
}

float sampleShadowPCF(vec4 lightPos, float ndl)
{
    vec3 proj = lightPos.xyz / max(lightPos.w, 1e-5);
    vec2 uv = proj.xy * 0.5 + 0.5;
    vec2 edge = abs(proj.xy);
    float boxFade = 1.0 - smoothstep(0.78, 0.97, max(edge.x, edge.y));
    if (boxFade <= 0.001 || proj.z <= 0.0 || proj.z >= 1.0)
        return 1.0;

    // 2048x2048 shadow map with 9-tap rotated Poisson disc PCF -> crisp, rock-solid soft shadows
    float bias = max(0.00085 * (1.0 - ndl), 0.00022);
    float texel = 1.45 / 2048.0;
    float ang = ign(gl_FragCoord.xy) * 6.2831853;
    float ca = cos(ang), sa = sin(ang);
    mat2 rot = mat2(ca, -sa, sa, ca);

    const vec2 kPoisson[9] = vec2[9](
        vec2( 0.000,  0.000),
        vec2(-0.613,  0.175),
        vec2( 0.754, -0.223),
        vec2(-0.184, -0.782),
        vec2( 0.271,  0.714),
        vec2(-0.821, -0.491),
        vec2( 0.519,  0.542),
        vec2(-0.342,  0.861),
        vec2( 0.893,  0.148)
    );

    float lit = 0.0;
    for (int i = 0; i < 9; ++i) {
        vec2 off = (rot * kPoisson[i]) * texel;
        lit += (proj.z - bias <= texture(uShadowMap, uv + off).r) ? 1.0 : 0.0;
    }
    return mix(1.0, lit / 9.0, boxFade);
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
    float fineMask = 0.5;
    if (uFlags.x != 0u) {
        if ((uFlags.y & 32u) != 0u) {
            // Animated dual-layer tropical ocean foam
            vec2 wuv1 = inWorldPos.xz * uUvScale.x + vec2(time * 0.015, time * 0.011);
            vec2 wuv2 = inWorldPos.xz * (uUvScale.x * 1.45) - vec2(time * 0.012, time * 0.018);
            tex = 0.5 * (texture(uAlbedo, wuv1) + texture(uAlbedo, wuv2));
        } else if ((uFlags.y & 4u) != 0u) {
            // Dual-scale triplanar: coarse painterly rock variation + close-up tactile sand/stone grain
            tex = sampleTriplanar(inWorldPos, n, uUvScale.x * 0.55);
            vec4 fineTex = sampleTriplanar(inWorldPos, n, uUvScale.x * 2.35);
            fineMask = dot(fineTex.rgb, vec3(0.299, 0.587, 0.114));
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
    float detailMask = ((uFlags.y & 4u) != 0u) ? mix(mask, fineMask, 0.38) : mask;

    // Screen-space micro-bump from texture gradient for chiseled rock/bark/sand surface detail
    vec3 dpdx = dFdx(inWorldPos);
    vec3 dpdy = dFdy(inWorldPos);
    float dmdx = dFdx(detailMask);
    float dmdy = dFdy(detailMask);
    float bumpStr = ((uFlags.y & 8u) != 0u) ? 0.46 : 0.14;
    if ((uFlags.y & 32u) != 0u) bumpStr = 0.30;
    vec3 surfGrad = cross(dpdy, n) * dmdx + cross(n, dpdx) * dmdy;
    float gradLen = length(surfGrad);
    vec3 bumpN = (gradLen > 1e-5) ? normalize(n - (surfGrad / max(gradLen, 0.04)) * (bumpStr * min(gradLen, 0.42))) : n;

    vec4 albedo;
    if ((uFlags.y & 32u) != 0u) {
        float foam = smoothstep(0.54, 0.78, mask) * 0.58;
        albedo = vec4(mix(baseLin, vec3(0.93, 0.98, 1.0), foam), 0.94);
    } else if ((uFlags.y & 8u) != 0u) {
        // Multi-scale painterly rock/cliff color variation so boulders & walls have crisp surface character
        float grain = mix(0.66, 1.28, mask) * mix(0.90, 1.10, fineMask);
        albedo = vec4(baseLin * grain, uBaseColor.a);
    } else {
        albedo = vec4(texLin * baseLin, tex.a * uBaseColor.a);
    }

    // W/Peak_Rock upward-facing _TopColor blend (golden beach sand, grassy/snowy ledges) with tactile sand grain
    if ((uFlags.y & 16u) != 0u) {
        float sandGrain = mix(0.84, 1.16, mask) * mix(0.91, 1.09, fineMask);
        vec3 topLin = srgbToLinear(uTopColor.rgb) * sandGrain;
        float topT = smoothstep(0.42, 0.70, bumpN.y);
        albedo.rgb = mix(albedo.rgb, topLin, topT);
    }

    // GD/FoliageGD bushes: blend upward-facing _TopColor onto dark stem base colors so shore bushes look lush
    bool isFoliage = ((uFlags.y & 1u) != 0u);
    if (isFoliage && dot(uBaseColor.rgb, vec3(0.333)) < 0.25 && uTopColor.g > 0.25) {
        vec3 folTop = srgbToLinear(uTopColor.rgb);
        albedo.rgb = mix(albedo.rgb, folTop * 0.72, 0.55 * (n.y * 0.5 + 0.5));
    }

    vec3 sunDir = normalize(uSunDir.xyz);
    float rawNdl = dot(bumpN, sunDir);
    float shadow = ((uFlags.y & 32u) != 0u) ? 1.0 : sampleShadowPCF(outLightPos, max(rawNdl, 0.0));

    // Subtle screen-space normal curvature crevice darkening for crisp stylized rock facets
    vec3 dndx = dFdx(n);
    vec3 dndy = dFdy(n);
    float curv = clamp(length(dndx) + length(dndy), 0.0, 1.0);
    float facetAO = 1.0 - curv * 0.14;

    // Balanced linear-space PEAK stylized lighting: warm sunlight + readable cool coastal blue-teal shadows (never crushed black!)
    float sunRamp = smoothstep(-0.04, 0.24, rawNdl) * (0.38 + 0.62 * max(rawNdl, 0.0));
    float hemi = bumpN.y * 0.5 + 0.5;
    vec3 skyAmb = vec3(0.19, 0.28, 0.37);
    vec3 gndAmb = vec3(0.11, 0.10, 0.09);
    vec3 ambient = mix(gndAmb, skyAmb, hemi) * facetAO;
    vec3 sunCol = vec3(0.95, 0.87, 0.73) * sunRamp * shadow;

    // Warm subsurface translucency on sunlit/backlit foliage (palm fronds & bushes glow naturally!)
    vec3 sss = vec3(0.0);
    if (isFoliage) {
        float backLit = pow(max(dot(-viewDir, sunDir), 0.0), 2.5) * 0.55 + max(-rawNdl, 0.0) * 0.25;
        sss = albedo.rgb * vec3(1.10, 1.05, 0.65) * backLit * (0.45 + 0.55 * shadow);
    }

    // Crisp sun specular highlight (stronger on ocean water, subtle on rock/luggage)
    vec3 halfV = normalize(sunDir + viewDir);
    float specPow = ((uFlags.y & 32u) != 0u) ? 64.0 : 28.0;
    float specAmt = ((uFlags.y & 32u) != 0u) ? 0.58 : 0.05;
    vec3 spec = vec3(1.0, 0.95, 0.84) * pow(max(dot(bumpN, halfV), 0.0), specPow) * specAmt * shadow;

    // Subtle grazing sky rim light scaled by surface albedo so dark objects stay rich & separated
    float fresnel = pow(1.0 - max(dot(bumpN, viewDir), 0.0), 4.0);
    vec3 rim = vec3(0.14, 0.22, 0.30) * fresnel * (0.14 + 0.18 * hemi) * (0.28 + 0.72 * albedo.rgb);

    vec3 lit = albedo.rgb * (ambient + sunCol) + sss + spec + rim;
    // Soft highlight rolloff prevents clipped whites while preserving punchy contrast
    lit = lit / (vec3(1.0) + lit * 0.20);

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
