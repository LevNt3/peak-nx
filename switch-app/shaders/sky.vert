#version 460

layout (location = 0) out vec2 outNdc;

void main()
{
    // Fullscreen triangle covering NDC [-1, 1] without any vertex buffer
    vec2 p = vec2((gl_VertexID == 1) ? 3.0 : -1.0, (gl_VertexID == 2) ? 3.0 : -1.0);
    gl_Position = vec4(p, 0.9999, 1.0);
    outNdc = p;
}
