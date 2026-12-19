#version 460
#extension GL_EXT_buffer_reference : require
#extension GL_EXT_scalar_block_layout : require
struct Vertex { vec3 position; vec3 normal; vec2 uv; };
layout(buffer_reference, scalar) readonly buffer Vertices { Vertex data[]; };
layout(buffer_reference, scalar) readonly buffer Indices { uint data[]; };
layout(push_constant,scalar) uniform Constants {
    Vertices vertices;
    layout(offset=60) uint object_id;
} pc;
layout(location=0) out vec2 uv;
layout(location=1) noperspective out vec3 light;
layout(location=2) out float opacity;
invariant gl_Position;
void main() {
    // The UI appends its index stream to the vertex array in the same ring slice.
    uint index=Indices(pc.vertices).data[pc.object_id+uint(gl_VertexIndex)];
    Vertex v=pc.vertices.data[index];
    gl_Position=vec4(v.position.xy,0,1);
    opacity=v.position.z;
    light=v.normal;
    uv=v.uv;
}
