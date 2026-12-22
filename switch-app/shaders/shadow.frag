#version 460

layout (location = 0) in vec2 inUV;

layout (std140, binding = 1) uniform DrawUBO {
    mat4 uModel;
    vec4 uBaseColor;
    vec4 uTopColor;
    vec4 uUvScale;
    uvec4 uFlags;
};

layout (binding = 0) uniform sampler2D uAlbedo;

void main()
{
    // Alpha-cutout foliage casts true leaf-shaped dappled shadows instead of solid boxes
    if ((uFlags.y & 1u) != 0u) {
        float cut = (uFlags.x != 0u) ? texture(uAlbedo, inUV).a : uBaseColor.a;
        if (cut < 0.45)
            discard;
    }
}
