#version 460

layout (location = 0) in vec2 inUV;
layout (location = 1) in vec4 inColor;

layout (binding = 0) uniform sampler2D uTex;

layout (location = 0) out vec4 outColor;

void main()
{
    vec4 c = texture(uTex, inUV) * inColor;
    if (c.a < 0.004)
        discard;
    outColor = c;
}
