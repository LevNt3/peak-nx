#version 460

layout (location = 0) in vec2 inNdc;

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
    vec4 uPointPos; // xyz = dynamic point light world pos, w = radius
    vec4 uPointCol; // rgb = linear point light color, w = nightFactor (0..1)
};

layout (location = 0) out vec4 outColor;

float hash21(vec2 p)
{
    p = fract(p * vec2(123.34, 456.21));
    p += dot(p, p + 45.32);
    return fract(p.x * p.y);
}

float vnoise(vec2 p)
{
    vec2 i = floor(p);
    vec2 f = fract(p);
    f = f * f * (3.0 - 2.0 * f);
    float a = hash21(i);
    float b = hash21(i + vec2(1.0, 0.0));
    float c = hash21(i + vec2(0.0, 1.0));
    float d = hash21(i + vec2(1.0, 1.0));
    return mix(mix(a, b, f.x), mix(c, d, f.x), f.y);
}

float fbm(vec2 p)
{
    float s = 0.0;
    s += 0.55 * vnoise(p);
    s += 0.30 * vnoise(p * 2.13 + vec2(7.1, 3.4));
    s += 0.15 * vnoise(p * 4.47 + vec2(1.7, 9.2));
    return s;
}

vec3 srgbToLinear(vec3 c) { return pow(max(c, vec3(0.0)), vec3(2.2)); }
vec3 linearToSrgb(vec3 c) { return pow(max(c, vec3(0.0)), vec3(1.0 / 2.2)); }

vec3 acesFilm(vec3 x)
{
    return clamp((x * (2.51 * x + 0.03)) / (x * (2.43 * x + 0.59) + 0.14), 0.0, 1.0);
}

void main()
{
    vec3 dir = normalize(uCamFwd.xyz + uCamRight.xyz * (inNdc.x * uCamRight.w) + uCamUp.xyz * (inNdc.y * uCamUp.w));
    vec3 sun = normalize(uSunDir.xyz);
    float t = uSunDir.w;

    // Dynamic PEAK Biome & Day/Night 3-stop sky gradient (matches basic.frag evalSkyLinear 1:1!)
    vec3 horizonLin = srgbToLinear(uSkyHor.rgb) * 1.48;
    vec3 midLin     = srgbToLinear(uSkyMid.rgb) * 1.42;
    vec3 zenithLin  = srgbToLinear(uSkyTop.rgb) * 1.38;

    float h = clamp(dir.y, 0.0, 1.0);
    vec3 sky = mix(horizonLin, midLin, smoothstep(0.0, 0.30, h));
    sky = mix(sky, zenithLin, smoothstep(0.26, 0.86, h));

    // Soft stylized painterly pastel cloud wisps near the horizon (matches PEAK's subtle flat clouds)
    if (dir.y > 0.02) {
        vec2 cuv = dir.xz / (dir.y + 0.32) * 0.75 + vec2(t * 0.004, t * 0.002);
        float c = fbm(cuv);
        float cloudMask = smoothstep(0.55, 0.72, c) * smoothstep(0.03, 0.18, dir.y) * smoothstep(0.75, 0.25, dir.y);
        vec3 cloudCol = mix(horizonLin, srgbToLinear(vec3(0.96, 0.99, 0.97)) * 1.65, 0.65);
        sky = mix(sky, cloudCol, cloudMask * 0.34);
    }

    // Warm golden sun scatter + glowing sun disc
    float sunDot = max(dot(dir, sun), 0.0);
    vec3 sunTint = uSunCol.rgb * 0.65;
    sky += sunTint * (pow(sunDot, 7.0) * 0.24 + pow(sunDot, 64.0) * 0.40);
    float disc = smoothstep(0.9986, 0.9994, sunDot);
    sky = mix(sky, sunTint * 1.85, disc);

    // Twinkling night starfield when nightFactor > 0.25
    float nightF = clamp(uPointCol.w, 0.0, 1.0);
    if (nightF > 0.20 && dir.y > 0.04) {
        vec2 starGrid = floor(dir.xz / (dir.y + 0.18) * 95.0);
        float sh = hash21(starGrid);
        if (sh > 0.991) {
            float twinkle = 0.65 + 0.35 * sin(t * 2.6 + sh * 400.0);
            float starFade = smoothstep(0.20, 0.75, nightF) * smoothstep(0.04, 0.25, dir.y);
            sky += vec3(0.95, 0.96, 1.0) * (twinkle * starFade * 1.45);
        }
    }

    // Horizon mist band so distant terrain fog blends 100% invisibly into the sky
    float horFade = smoothstep(0.16, -0.02, dir.y);
    sky = mix(sky, horizonLin, horFade * 0.82);

    // Matching subtle screen-corner vignette + ACES Filmic tone mapping -> sRGB
    vec2 screenUV = gl_FragCoord.xy / vec2(1280.0, 720.0);
    vec2 vigP = (screenUV - 0.5) * vec2(1.45, 1.05);
    float vig = 1.0 - smoothstep(0.45, 1.08, dot(vigP, vigP)) * 0.22;
    outColor = vec4(linearToSrgb(acesFilm(sky * 0.68 * vig)), 1.0);
}
