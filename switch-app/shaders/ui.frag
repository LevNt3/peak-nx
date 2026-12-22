#version 460

layout (location = 0) in vec2 inUV;
layout (location = 1) in vec4 inColor;
layout (location = 2) in float inMode;

layout (binding = 0) uniform sampler2D uTex;

layout (location = 0) out vec4 outColor;

void main()
{
    vec4 t = texture(uTex, inUV);
    if (inMode > 1.5) {
        // Scouts/UI SDF-cutout mask (UI_Blur, UI_Blur_Arrow, UI_Blur_DoubleArrow, UI_BlurCircle, UI_Banner)
        float fw = max(fwidth(t.a), 0.015);
        float a = smoothstep(0.5 - fw, 0.5 + fw, t.a) * inColor.a;
        if (a < 0.004)
            discard;
        outColor = vec4(t.rgb * inColor.rgb, a);
    } else if (inMode > 0.5) {
        // Real TextMeshPro DarumaDropOne-Regular SDF anti-aliased rendering
        float fw = max(fwidth(t.a), 0.025);
        float a = smoothstep(0.5 - fw, 0.5 + fw, t.a) * inColor.a;
        if (a < 0.004)
            discard;
        outColor = vec4(inColor.rgb, a);
    } else {
        vec4 c = t * inColor;
        if (c.a < 0.004)
            discard;
        outColor = c;
    }
}
