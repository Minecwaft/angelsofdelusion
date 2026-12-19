#version 460
#extension GL_EXT_nonuniform_qualifier : require
#extension GL_EXT_scalar_block_layout : require
layout(set=0,binding=0) uniform texture2D textures[];
layout(set=0,binding=2) uniform sampler samplers[];
layout(push_constant, scalar) uniform Constants {
    layout(offset=8) uint image_index;
    uint sampler_index;
} pc;
layout(location=0) in vec2 uv;
layout(location=1) noperspective in vec3 light;
layout(location=2) in float opacity;
layout(location=0) out vec4 color;
void main() {
    color=texture(sampler2D(textures[nonuniformEXT(pc.image_index)],samplers[nonuniformEXT(pc.sampler_index)]),uv);
    color.a*=opacity;
    color.rgb*=light*color.a;
}
