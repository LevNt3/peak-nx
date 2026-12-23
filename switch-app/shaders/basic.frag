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
    vec4 uSkyTop;   // rgb = sRGB top sky, w = fogMul
    vec4 uSkyMid;   // rgb = sRGB mid sky, w = unused
    vec4 uSkyHor;   // rgb = sRGB horizon sky, w = unused
    vec4 uSunCol;   // rgb = linear sun color, w = unused
    vec4 uAmbSky;   // rgb = linear sky ambient, w = unused
    vec4 uPointPos; // xyz = dynamic point light world pos, w = radius (0 = off)
    vec4 uPointCol; // rgb = linear point light color, w = nightFactor (0..1)
};

layout (std140, binding = 1) uniform DrawUBO {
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

// Unity URP ACES Filmic tone mapping (gives PEAK's luminous creamy sand & rich teal shadows)
vec3 acesFilm(vec3 x)
{
    return clamp((x * (2.51 * x + 0.03)) / (x * (2.43 * x + 0.59) + 0.14), 0.0, 1.0);
}

// Dynamic PEAK Biome & Day/Night sky gradient (matches sky.frag 1:1!)
vec3 evalSkyLinear(vec3 dir, vec3 sun)
{
    vec3 horizonLin = srgbToLinear(uSkyHor.rgb) * 1.48;
    vec3 midLin     = srgbToLinear(uSkyMid.rgb) * 1.42;
    vec3 zenithLin  = srgbToLinear(uSkyTop.rgb) * 1.38;

    float h = clamp(dir.y, 0.0, 1.0);
    vec3 sky = mix(horizonLin, midLin, smoothstep(0.0, 0.30, h));
    sky = mix(sky, zenithLin, smoothstep(0.26, 0.86, h));

    float sunDot = max(dot(dir, sun), 0.0);
    vec3 sunTint = uSunCol.rgb * 0.65;
    sky += sunTint * (pow(sunDot, 7.0) * 0.24 + pow(sunDot, 64.0) * 0.40);

    float horFade = smoothstep(0.16, -0.02, dir.y);
    sky = mix(sky, horizonLin, horFade * 0.82);
    return sky;
}

// Interleaved gradient noise for smooth per-pixel PCF rotation
float ign(vec2 p)
{
    return fract(52.9829189 * fract(dot(p, vec2(0.06711056, 0.00583715))));
}

// Procedural subtle sand/stone grain (zero extra texture bandwidth!)
float hash31(vec3 p)
{
    p = fract(p * 0.1031);
    p += dot(p, p.yzx + 33.33);
    return fract((p.x + p.y) * p.z);
}

float sampleShadowPCF(vec4 lightPos, float ndl)
{
    float shScale = uSkyMid.w;
    if (shScale <= 0.01)
        return 1.0;

    vec3 proj = lightPos.xyz / max(lightPos.w, 1e-5);
    vec2 uv = (proj.xy * 0.5 + 0.5) * shScale;
    vec2 edge = abs(proj.xy);
    float boxFade = 1.0 - smoothstep(0.76, 0.96, max(edge.x, edge.y));
    if (boxFade <= 0.001 || proj.z <= 0.0 || proj.z >= 1.0)
        return 1.0;

    // Sub-viewport shadow map (512/1024/1536 inside 1536x1536 atlas) with 5-tap rotated PCF
    float bias = max(0.0012 * (1.0 - ndl), 0.00032);
    float texel = 1.35 / 1536.0;
    float maxUv = shScale - texel * 1.5;
    float ang = ign(gl_FragCoord.xy) * 6.2831853;
    float ca = cos(ang), sa = sin(ang);
    mat2 rot = mat2(ca, -sa, sa, ca);

    float lit = (proj.z - bias <= texture(uShadowMap, clamp(uv, vec2(texel), vec2(maxUv))).r) ? 1.0 : 0.0;
    lit += (proj.z - bias <= texture(uShadowMap, clamp(uv + (rot * vec2( 0.86,  0.22)) * texel, vec2(texel), vec2(maxUv))).r) ? 1.0 : 0.0;
    lit += (proj.z - bias <= texture(uShadowMap, clamp(uv + (rot * vec2(-0.22,  0.86)) * texel, vec2(texel), vec2(maxUv))).r) ? 1.0 : 0.0;
    lit += (proj.z - bias <= texture(uShadowMap, clamp(uv + (rot * vec2(-0.86, -0.22)) * texel, vec2(texel), vec2(maxUv))).r) ? 1.0 : 0.0;
    lit += (proj.z - bias <= texture(uShadowMap, clamp(uv + (rot * vec2( 0.22, -0.86)) * texel, vec2(texel), vec2(maxUv))).r) ? 1.0 : 0.0;
    return mix(1.0, lit * 0.20, boxFade);
}

void main()
{
    vec3 viewDir = normalize(uEyePos.xyz - inWorldPos);
    vec3 n = normalize(inWorldNormal);
    bool isFoliage = ((uFlags.y & 1u) != 0u);
    // Flip normals only for non-foliage transparent sheets; foliage uses view-independent upward shading below
    // so thin grass/leaf cards never snap dark/bright as the player walks around them!
    if (!isFoliage && (uFlags.y & 2u) != 0u && dot(n, viewDir) < 0.0)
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
            // Single-pass triplanar (3 fetches instead of 6 for high FPS!)
            tex = sampleTriplanar(inWorldPos, n, uUvScale.x * 0.65);
        } else {
            tex = texture(uAlbedo, inUV);
        }
    }

    if (isFoliage) {
        float cut = (uFlags.x != 0u) ? tex.a : uBaseColor.a;
        if (cut < 0.45)
            discard;
    }

    // Unity 6 URP Linear project: m_SavedProperties.m_Colors are ALREADY in linear space; only 8-bit textures are sRGB!
    vec3 baseLin = max(uBaseColor.rgb, vec3(0.0));
    vec3 texLin = srgbToLinear(tex.rgb);
    float mask = dot(tex.rgb, vec3(0.299, 0.587, 0.114));

    // Screen-space micro-bump from texture gradient for chiseled rock/bark/sand (skip on alpha-cutout foliage!)
    vec3 bumpN = n;
    if (isFoliage) {
        // View-independent upward-biased foliage normal matching Unity GD/FoliageGD
        vec3 upN = (n.y < 0.0) ? -n : n;
        bumpN = normalize(mix(upN, vec3(0.0, 1.0, 0.0), 0.68));
    } else {
        vec3 dpdx = dFdx(inWorldPos);
        vec3 dpdy = dFdy(inWorldPos);
        float dmdx = dFdx(mask);
        float dmdy = dFdy(mask);
        float bumpStr = ((uFlags.y & 8u) != 0u) ? 0.36 : 0.12;
        if ((uFlags.y & 32u) != 0u) bumpStr = 0.28;
        vec3 surfGrad = cross(dpdy, n) * dmdx + cross(n, dpdx) * dmdy;
        float gradLen = length(surfGrad);
        if (gradLen > 1e-5) {
            bumpN = normalize(n - (surfGrad / max(gradLen, 0.04)) * (bumpStr * min(gradLen, 0.38)));
        }
    }

    vec4 albedo;
    if ((uFlags.y & 32u) != 0u) {
        float foam = smoothstep(0.54, 0.78, mask) * 0.58;
        // Fresnel sky reflection on rolling ocean surface
        float wFresnel = pow(1.0 - max(dot(bumpN, viewDir), 0.0), 3.0) * 0.42;
        vec3 reflSky = evalSkyLinear(reflect(-viewDir, bumpN), normalize(uSunDir.xyz));
        vec3 waterCol = mix(baseLin, reflSky * 0.55, wFresnel);
        albedo = vec4(mix(waterCol, vec3(0.90, 0.97, 0.99), foam), 0.94);
    } else if ((uFlags.y & 8u) != 0u) {
        // Painterly rock/bark tonal variation (matches W/Peak_Rock & W/Peak_Standard)
        albedo = vec4(baseLin * mix(0.76, 1.22, mask), uBaseColor.a);
    } else {
        albedo = vec4(texLin * baseLin, tex.a * uBaseColor.a);
    }

    // W/Peak_Rock upward-facing _TopColor blend (bright creamy-gold beach sand & cliff tops!)
    if ((uFlags.y & 16u) != 0u) {
        // Subtle sand grain sparkle/texture without extra texture fetches
        float grain = mix(0.92, 1.08, mask);
        vec3 topLin = max(uTopColor.rgb, vec3(0.0)) * grain;
        float topT = smoothstep(0.36, 0.68, bumpN.y);
        albedo.rgb = mix(albedo.rgb, topLin, topT);
    }

    vec3 sunDir = normalize(uSunDir.xyz);
    float rawNdl = dot(bumpN, sunDir);
    float shadow = ((uFlags.y & 32u) != 0u) ? 1.0 : sampleShadowPCF(outLightPos, isFoliage ? 0.55 : max(rawNdl, 0.0));

    // Subtle screen-space normal curvature crevice darkening for stylized rock facets (skip on foliage)
    float facetAO = isFoliage ? 1.0 : (1.0 - clamp(length(dFdx(n)) + length(dFdy(n)), 0.0, 1.0) * 0.14);

    // Dynamic PEAK Biome & Day/Night lighting
    float sunRamp = isFoliage
        ? (0.38 + 0.62 * smoothstep(-0.25, 0.55, rawNdl))
        : (smoothstep(-0.08, 0.30, rawNdl) * (0.42 + 0.58 * max(rawNdl, 0.0)));
    float hemi = bumpN.y * 0.5 + 0.5;
    vec3 skyAmb = uAmbSky.rgb;
    vec3 gndAmb = uAmbSky.rgb * vec3(0.82, 0.60, 0.42);
    vec3 ambient = mix(gndAmb, skyAmb, hemi) * facetAO;
    vec3 sunCol = uSunCol.rgb * sunRamp * shadow;

    // Warm sunlit translucency on foliage (palm fronds & beach grass glow naturally)
    vec3 sss = vec3(0.0);
    if (isFoliage) {
        float backLit = pow(max(dot(-viewDir, sunDir), 0.0), 2.5) * 0.32 + 0.14;
        sss = albedo.rgb * vec3(1.12, 1.04, 0.68) * backLit * (0.50 + 0.50 * shadow);
    }

    // Crisp sun specular highlight (stronger on ocean water, subtle satin sheen on sand/props)
    vec3 halfV = normalize(sunDir + viewDir);
    float specPow = ((uFlags.y & 32u) != 0u) ? 64.0 : 22.0;
    float specAmt = ((uFlags.y & 32u) != 0u) ? 0.55 : 0.04;
    vec3 spec = vec3(1.0, 0.96, 0.85) * pow(max(dot(bumpN, halfV), 0.0), specPow) * specAmt * shadow;

    // Dynamic 3D Point Light (Lit Campfire / Camp Lantern / Signal Flare illuminating rocks & sand at night!)
    vec3 ptLight = vec3(0.0);
    if (uPointPos.w > 0.1) {
        vec3 toPt = uPointPos.xyz - inWorldPos;
        float ptDist = length(toPt);
        if (ptDist < uPointPos.w) {
            vec3 ptDir = toPt / max(ptDist, 1e-4);
            float att = clamp(1.0 - ptDist / uPointPos.w, 0.0, 1.0);
            att = att * att;
            float pNdl = max(dot(bumpN, ptDir), 0.18);
            ptLight = uPointCol.rgb * (att * pNdl);
        }
    }

    vec3 lit = albedo.rgb * (ambient + sunCol + ptLight) + sss + spec;
    // Emissive world FX flag (bit 6 = 64u): self-lit flames, flares, beacons
    if ((uFlags.y & 64u) != 0u) {
        lit = baseLin * 2.2;
    }

    // Dreamy PEAK aerial perspective fog matching evalSkyLinear 1:1 (reaches 100% sky before cull edge!)
    float dist = length(inWorldPos - uEyePos.xyz);
    float fogStart = uCamFwd.w;
    float fogEnd = max(uEyePos.w, fogStart + 25.0);
    // Gentle early airy depth haze + guaranteed 100% opaque transition before render-distance cutoff
    float airHaze = 1.0 - exp(-pow(max(dist - fogStart * 0.45, 0.0) / (fogEnd * 0.58), 1.45));
    float farWall = smoothstep(fogEnd * 0.68, fogEnd, dist);
    float fogT = clamp(max(airHaze * smoothstep(fogStart * 0.35, fogEnd * 0.85, dist), farWall), 0.0, 1.0);

    vec3 fogLin = evalSkyLinear(-viewDir, sunDir);
    vec3 sceneLin = mix(lit, fogLin, fogT);

    // Subtle PEAK screen-corner vignette + ACES Filmic tone mapping -> sRGB
    vec2 screenUV = gl_FragCoord.xy / vec2(1280.0, 720.0);
    vec2 vigP = (screenUV - 0.5) * vec2(1.45, 1.05);
    float vig = 1.0 - smoothstep(0.45, 1.08, dot(vigP, vigP)) * 0.22;
    vec3 finalSrgb = linearToSrgb(acesFilm(sceneLin * 0.68 * vig));

    float outAlpha = ((uFlags.y & 2u) != 0u) ? clamp(albedo.a, 0.08, 0.92) : 1.0;
    outColor = vec4(finalSrgb, outAlpha);
}
