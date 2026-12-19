#version 460
#extension GL_EXT_nonuniform_qualifier : require
#extension GL_EXT_scalar_block_layout : require
#extension GL_GOOGLE_include_directive : require
#include "draw_mode.glsl"
layout(set=0,binding=0) uniform texture2D textures[];
layout(set=0,binding=2) uniform sampler samplers[];
layout(push_constant, scalar) uniform Constants {
    layout(offset=8) uint image_index;
    uint sampler_index;
    layout(offset=32) vec4 eye_zoom;
    layout(offset=56) uint hud;
    layout(offset=60) uint object_id;
    vec4 modulation;
} pc;
layout(location=0) in vec2 uv;
layout(location=1) noperspective in vec3 light;
layout(location=2) in float opacity;
#ifdef STAGE_UI
layout(location=3) flat in vec4 region;
layout(location=4) flat in uvec2 material;
#endif
layout(location=0) out vec4 color;
// Writing gl_SampleMask forces late depth tests. Omit it for draws that cannot clear samples.
#ifdef STAGE_OPAQUE
layout(early_fragment_tests) in;
#endif
void main() {
#ifndef STAGE_NO_MASK
    gl_SampleMask[0]=-1;
#endif
#ifdef STAGE_UI
    uint mode=material.y,tex=material.x;
    float alpha=pc.hud==DRAW_QUAD_BATCH ? opacity : pc.modulation.w;
#else
#define mode pc.hud
#define tex pc.image_index
#define alpha pc.modulation.w
#endif
    vec2 at=uv;
#ifdef STAGE_UI
    if(mode==DRAW_WIPE){color=vec4(0,0,0,1);return;}
    if(mode==DRAW_PANEL){
        vec2 extent=region.xy;
        // DrawOverlayBackground 2671c0 tiles resource 3629 in two-pixel
        // strips. Reconstruct its source coordinates in one quad.
        vec2 p=uv*extent;
        vec2 farEdge=extent-p;
        bool side=p.x<20.0 || farEdge.x<=20.0;
        bool cap=p.y<20.0 || farEdge.y<=20.0;
        vec2 src;
        bool corner=side && cap;
        if(corner)
            src=vec2(p.x<20.0?p.x+1.0:65.0-farEdge.x,p.y<20.0?p.y+1.0:65.0-farEdge.y);
        else if(p.x<3.0 || farEdge.x<=5.0)
            src=vec2(p.x<3.0?p.x+1.0:65.0-farEdge.x,22.0+mod(p.y,2.0));
        else if(p.y<3.0 || farEdge.y<=6.0)
            src=vec2(22.0+mod(p.x,2.0),p.y<3.0?p.y+1.0:65.0-farEdge.y);
        else {
            color=vec4(0,0,0,alpha*(147.0/255.0));
            return;
        }
        color=textureLod(sampler2D(textures[nonuniformEXT(tex)],samplers[nonuniformEXT(pc.sampler_index)]),
                         min(src,vec2(63.5))/64.0,0.0);
        color.rgb*=color.a;
        if(!corner && farEdge.x>2.0 && farEdge.y>2.0)
            color.a+=(1.0-color.a)*(147.0/255.0);
        color*=alpha;
        return;
    }
    // Only clip the filter footprint. Insetting the entire UV rectangle distorts interior texels.
    if(mode==DRAW_SPRITE) {
        vec2 halfTexel=0.5/vec2(textureSize(sampler2D(textures[nonuniformEXT(tex)],samplers[nonuniformEXT(pc.sampler_index)]),0));
        vec2 inset=min(halfTexel,(region.zw-region.xy)*0.5);
        at=clamp(at,region.xy+inset,region.zw-inset);
    }
#endif
    color=texture(sampler2D(textures[nonuniformEXT(tex)],samplers[nonuniformEXT(pc.sampler_index)]),at);
    #ifdef STAGE_OPAQUE
    color=vec4(color.rgb*light,1);
    #else
    // Transparent texels must not occlude subsequent geometry or
    // become opaque when the reflection pass applies constant alpha.
    if(mode==DRAW_SCENE || mode==DRAW_REFLECTION){
        bool cutout=alpha<0.0;
#ifndef STAGE_NO_MASK
        if(color.a<(cutout ? 0.5 : 0.01)) gl_SampleMask[0]=0;
#endif
        if(cutout) color.a=1.0;
    }
#ifdef STAGE_UI
    if(mode==DRAW_SPRITE)color.a*=alpha;
#endif
    // Provisional GS particle blend on Aria's premultiplied pipeline.
    if(mode==DRAW_SPARK){
        // DrawSpark sets RGB to 255. GS modulation has unity at 128.
        color.a*=light.x;
        color.rgb=min(color.rgb*(255.0/128.0),vec3(1))*color.a;
        return;
    }
    if(mode==DRAW_SCENE && (pc.object_id&0x7fffffffu)==16u)color.a*=alpha;
    // DrawReflections sets GS FIX=18. We composite before the translucent
    // floor, so account for its 51/128 coverage in this pass.
    if(mode==DRAW_REFLECTION)color.a=18.0/(128.0-51.0);
    color.rgb*=light*color.a;
    #endif
}
