#version 460
#extension GL_EXT_buffer_reference : require
#extension GL_EXT_scalar_block_layout : require
#extension GL_EXT_shader_explicit_arithmetic_types_int64 : require
// Vertices pulled from the per-frame ring by device address: position and uv, scalar layout.
struct vertex { vec3 position; vec2 uv; };
layout(buffer_reference, scalar) readonly buffer vertices { vertex v[]; };
layout(push_constant, scalar) uniform constants {
    mat4 transform;
    uint64_t vertex_address;
    uint texture_index;
    uint sampler_index;
} pc;
layout(location = 0) out vec2 uv;
void main() {
    vertex v = vertices(pc.vertex_address).v[gl_VertexIndex];
    uv = v.uv;
    gl_Position = pc.transform * vec4(v.position, 1.0);
}
