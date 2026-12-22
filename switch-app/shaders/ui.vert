#version 460

layout (location = 0) in vec2 inPos;
layout (location = 1) in vec2 inUV;
layout (location = 2) in vec4 inColor;

layout (location = 0) out vec2 outUV;
layout (location = 1) out vec4 outColor;

void main()
{
    // Map 1280x720 top-left pixel coordinates to NDC (OriginLowerLeft: +Y is top)
    vec2 ndc = vec2(inPos.x / 640.0 - 1.0, 1.0 - inPos.y / 360.0);
    gl_Position = vec4(ndc, 0.0, 1.0);
    outUV = inUV;
    outColor = inColor;
}
