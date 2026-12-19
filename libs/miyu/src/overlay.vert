#version 460
#extension GL_EXT_scalar_block_layout : require
#extension GL_GOOGLE_include_directive : require
#include "draw_mode.glsl"
layout(push_constant,scalar) uniform Constants {
    layout(offset=16) vec4 translate_scale;
    vec4 eye_zoom;
    vec2 projection;
    uint hud;
} pc;
layout(location=0) out vec2 uv;
void main() {
    if(pc.hud==DRAW_GLASS){
        const vec2 corner[6]=vec2[6](vec2(0,0),vec2(1,0),vec2(0,1),vec2(0,1),vec2(1,0),vec2(1,1));
        float margin=pc.projection.y;
        vec2 p=pc.translate_scale.xy-margin+(pc.translate_scale.zw+2.0*margin)*corner[gl_VertexIndex];
        gl_Position=vec4(p/pc.eye_zoom.xy*2.0-1.0,0,1);
        uv=p;
        return;
    }
    vec2 q=vec2((gl_VertexIndex<<1)&2,gl_VertexIndex&2);
    gl_Position=vec4(q*2.0-1.0,0,1);
    uv=q;
}
