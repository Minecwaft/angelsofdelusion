#version 460
#extension GL_EXT_buffer_reference : require
#extension GL_EXT_scalar_block_layout : require
#extension GL_EXT_shader_explicit_arithmetic_types_int64 : require
layout(buffer_reference, scalar) readonly buffer vertices { vec4 v[]; };
layout(push_constant, scalar) uniform constants {
    uint64_t vertex_address;
    vec2 extent;
    uint texture_index;
    uint sampler_index;
} pc;
layout(location = 0) out vec2 uv;
void main() {
    vec4 v = vertices(pc.vertex_address).v[gl_VertexIndex];
    uv = v.zw;
    gl_Position = vec4(v.xy / pc.extent * 2.0 - 1.0, 0.0, 1.0);
}
