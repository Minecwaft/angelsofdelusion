#version 460
#extension GL_EXT_scalar_block_layout : require
layout(push_constant, scalar) uniform constants {
    vec4 rect;   // x0, y0, x1, y1 in pixels
    vec4 color;
    vec2 extent; // target width and height
    float depth;
} pc;
void main() {
    const vec2 corner[6] = vec2[](vec2(0, 0), vec2(1, 0), vec2(0, 1), vec2(1, 0), vec2(1, 1), vec2(0, 1));
    vec2 p = mix(pc.rect.xy, pc.rect.zw, corner[gl_VertexIndex]);
    gl_Position = vec4(p / pc.extent * 2.0 - 1.0, pc.depth, 1.0);
}
