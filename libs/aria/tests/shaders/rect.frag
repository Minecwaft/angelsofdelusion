#version 460
#extension GL_EXT_scalar_block_layout : require
layout(push_constant, scalar) uniform constants {
    vec4 rect;
    vec4 color;
    vec2 extent;
} pc;
layout(location = 0) out vec4 color;
void main() { color = pc.color; }
