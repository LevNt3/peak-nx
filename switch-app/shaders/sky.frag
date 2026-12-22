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

void main()
{
    vec3 dir = normalize(uCamFwd.xyz + uCamRight.xyz * (inNdc.x * uCamRight.w) + uCamUp.xyz * (inNdc.y * uCamUp.w));
    vec3 sun = normalize(uSunDir.xyz);
    float t = uSunDir.w;

    // PEAK 3-stop tropical coastal sky gradient (matches basic.frag evalSkySrgb seamlessly!)
    vec3 horizonCol = vec3(0.68, 0.85, 0.89);
    vec3 midSkyCol  = vec3(0.42, 0.74, 0.87);
    vec3 zenithCol  = vec3(0.22, 0.52, 0.75);

    float h = clamp(dir.y, 0.0, 1.0);
    vec3 sky = mix(horizonCol, midSkyCol, smoothstep(0.0, 0.34, h));
    sky = mix(sky, zenithCol, smoothstep(0.30, 0.88, h));

    // Stylized painterly cumulus cloud bands above the horizon
    if (dir.y > 0.02) {
        vec2 cuv = dir.xz / (dir.y + 0.22) * 1.15 + vec2(t * 0.008, t * 0.004);
        float c = fbm(cuv);
        float cloudMask = smoothstep(0.52, 0.70, c) * smoothstep(0.04, 0.20, dir.y) * smoothstep(0.95, 0.45, dir.y);
        vec3 cloudLight = vec3(0.95, 0.96, 0.92);
        vec3 cloudShade = vec3(0.75, 0.85, 0.88);
        float cLit = smoothstep(0.45, 0.78, fbm(cuv + sun.xz * 0.22));
        vec3 cloudCol = mix(cloudShade, cloudLight, cLit);
        sky = mix(sky, cloudCol, cloudMask * 0.55);
    }

    // Glowing golden sun disc + soft atmospheric halo
    float sunDot = max(dot(dir, sun), 0.0);
    float halo = pow(sunDot, 10.0) * 0.22 + pow(sunDot, 80.0) * 0.35;
    float disc = smoothstep(0.9985, 0.9994, sunDot);
    sky += vec3(1.0, 0.92, 0.72) * halo;
    sky = mix(sky, vec3(1.0, 0.98, 0.90), disc);

    // Horizon mist band so distant terrain fog blends 100% invisibly into the sky
    float horFade = smoothstep(0.14, -0.02, dir.y);
    sky = mix(sky, horizonCol, horFade * 0.78);

    outColor = vec4(clamp(sky, 0.0, 1.0), 1.0);
}
