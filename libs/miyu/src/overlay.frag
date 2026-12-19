#version 460
#extension GL_EXT_nonuniform_qualifier : require
#extension GL_EXT_scalar_block_layout : require
#extension GL_GOOGLE_include_directive : require
#include "draw_mode.glsl"
// Debug overlay glass (debug.cppm), kept apart from stage.frag so the scene shader's register budget does not pay for these loops.
layout(set=0,binding=0) uniform texture2D textures[];
layout(set=0,binding=2) uniform sampler samplers[];
layout(push_constant, scalar) uniform Constants {
    layout(offset=8) uint image_index;
    uint sampler_index;
    vec4 translate_scale;
    vec4 eye_zoom;
    vec2 projection;
    uint hud;
    uint object_id;
    vec4 modulation, roll;
} pc;
layout(location=0) in vec2 uv;
layout(location=0) out vec4 color;
vec3 fetch(uint image, vec2 at) {
    return textureLod(sampler2D(textures[nonuniformEXT(image)],samplers[nonuniformEXT(pc.sampler_index)]),at,0.0).rgb;
}
// Liquid glass follows AndroidLiquidGlassView from imgui-liquid-glass.
vec4 glass() {
    vec2 p=uv, screen=pc.eye_zoom.xy, half_size=pc.translate_scale.zw*0.5;
    vec2 q=p-(pc.translate_scale.xy+half_size);
    float radius=min(pc.eye_zoom.z,min(half_size.x,half_size.y));
    vec2 k=abs(q)-(half_size-radius);
    float sd=length(max(k,0.0))+min(max(k.x,k.y),0.0)-radius;
    vec2 s=vec2(q.x<0.0?-1.0:1.0,q.y<0.0?-1.0:1.0);
    vec2 n=(k.x>0.0 && k.y>0.0)?normalize(k)*s:(k.x>k.y?vec2(s.x,0):vec2(0,s.y));
    float coverage=1.0-smoothstep(-0.75,0.75,sd);
    // Soft key shadow below the panel: offset down, wide falloff.
    vec2 ks=abs(q-vec2(0,10))-(half_size-radius);
    float shadow_sd=length(max(ks,0.0))+min(max(ks.x,ks.y),0.0)-radius;
    float shadow=0.34*pow(1.0-clamp((shadow_sd+8.0)/(pc.projection.y+6.0),0.0,1.0),2.2);
    float opacity=pc.eye_zoom.w;
    if(coverage<=0.0) return vec4(0,0,0,shadow*opacity);
    float bevel=pc.roll.y, t=clamp(-sd,0.0,bevel);
    float depth=1.0-t/bevel;
    float displacement=(1.0-sqrt(1.0-depth*depth))*pc.roll.x;
    vec2 gradient=normalize(n+0.3*(length(q)>0.0?normalize(q):vec2(0)));
    vec2 bent=p+displacement*gradient;
    vec2 spread=displacement*gradient*pc.roll.z*abs(q.x*q.y)/max(half_size.x*half_size.y,1.0);
    vec2 lo=max(pc.translate_scale.xy/screen,0.5/screen);
    vec2 hi=max(lo,min((pc.translate_scale.xy+pc.translate_scale.zw)/screen,1.0-0.5/screen));
    vec3 c;
    if(t>=bevel){
        vec2 at=clamp(p/screen,lo,hi);
        c=fetch(pc.object_id,at);
        if(pc.projection.x<1.0) c=mix(fetch(pc.image_index,at),c,pc.projection.x);
    }else{
        for(int i=0;i<3;++i){
            vec2 at=clamp((bent+float(1-i)*spread)/screen,lo,hi);
            c[i]=fetch(pc.object_id,at)[i];
            if(pc.projection.x<1.0) c[i]=mix(fetch(pc.image_index,at)[i],c[i],pc.projection.x);
        }
    }
    float luminance=dot(c,vec3(0.2126,0.7152,0.0722));
    c=clamp(mix(vec3(luminance),c,pc.roll.w),0.0,1.0);
    c=mix(c,pc.modulation.rgb,pc.modulation.a);
    const vec2 light_dir=vec2(-0.70710678,-0.70710678);
    float rim=pow(1.0-sqrt(t/bevel),5.0);
    float facing=max(dot(n,light_dir),0.0), away=max(dot(n,-light_dir),0.0);
    c*=1.0-0.14*rim*away;
    c+=0.20*rim*(1.0-c);
    c+=0.55*rim*pow(facing,4.0)*(1.0-c);
    // A hairline edge, bright where it faces the light, and a faint sheen over the top.
    float edge=1.0-smoothstep(0.0,1.2,abs(sd+0.7));
    c+=edge*(0.10+0.38*facing+0.06*away)*(1.0-c);
    c+=0.045*(1.0-smoothstep(0.0,min(half_size.y*1.4,90.0),q.y+half_size.y))*(1.0-c);
    float glass_alpha=coverage*opacity;
    float alpha=glass_alpha+shadow*opacity*(1.0-coverage);
    return vec4(c*glass_alpha,alpha);
}
// 12: scale only. 13: edge coverage in display-referred scene color.
// The thin outlines on the marble and the one-texel seams in the blocks need
// distinct treatment. Only blend a pixel with a supported staircase turn.
float energy(vec3 c) {return dot(c,vec3(.25,.625,.125));}
vec3 resolveScene() {
    vec3 center=fetch(pc.image_index,uv);
    if(pc.hud==DRAW_RESOLVE) return center;
    vec2 dx=vec2(pc.eye_zoom.x,0),dy=vec2(0,pc.eye_zoom.y);
    vec3 l=fetch(pc.image_index,uv-dx),r=fetch(pc.image_index,uv+dx);
    vec3 t=fetch(pc.image_index,uv-dy),b=fetch(pc.image_index,uv+dy);
    float c=energy(center);
    vec4 d=vec4(energy(l),energy(r),energy(t),energy(b))-c;
    vec4 a=abs(d);
    float peak=max(max(a.x,a.y),max(a.z,a.w));
    if(peak<max(.045,c*.14)) return center;
    // Require a neighbor on both axes and a continuous interior on the opposite side.
    vec2 side=vec2(a.y>a.x?1:-1,a.w>a.z?1:-1);
    vec2 across=max(a.xz,a.yw),inside=min(a.xz,a.yw);
    float turn=min(across.x,across.y);
    if(turn<peak*.28 || max(inside.x,inside.y)>turn*.70) return center;
    vec2 x=side.x*dx,y=side.y*dy;
    float outer=energy(fetch(pc.image_index,uv+x+y))-c;
    float inner=energy(fetch(pc.image_index,uv-x-y))-c;
    if(abs(outer)<turn*.55 || abs(inner)>peak*.40) return center;
    vec3 cx=side.x>0?r:l,cy=side.y>0?b:t;
    if(min((energy(cx)-c)*outer,(energy(cy)-c)*outer)<=0) return center;
    // Preserve square corners with support in both directions. A longer
    // straight run gives more weight to the neighbor across its normal.
    vec2 continuations=abs(vec2(energy(fetch(pc.image_index,uv+x-y)),
                                 energy(fetch(pc.image_index,uv-x+y)))-c);
    float square=smoothstep(.38,.84,min(continuations.x,continuations.y)/peak);
    float support=clamp(abs(continuations.x-continuations.y)/peak,0,1);
    float weight=(.23+.1*support)*(1-square)*smoothstep(.28,.8,turn/peak);
    vec3 other=mix(cx,cy,clamp(.5+.4*(continuations.y-continuations.x)/peak,.1,.9));
    return clamp(mix(center,other,weight),min(center,min(cx,cy)),max(center,max(cx,cy)));
}
void main() {
    if(pc.hud>=DRAW_RESOLVE){color=vec4(resolveScene(),1);return;}
    if(pc.hud==DRAW_GLASS){color=glass();return;}
    vec2 x=vec2(pc.eye_zoom.x,0),y=vec2(0,pc.eye_zoom.y);
    vec3 d=fetch(pc.image_index,uv+x+y)+fetch(pc.image_index,uv-x+y)
          +fetch(pc.image_index,uv+x-y)+fetch(pc.image_index,uv-x-y);
    if(pc.eye_zoom.z==0.0) color=vec4((d+4.0*fetch(pc.image_index,uv))/8.0,1);
    else {
        vec3 c=fetch(pc.image_index,uv+2*x)+fetch(pc.image_index,uv-2*x)
              +fetch(pc.image_index,uv+2*y)+fetch(pc.image_index,uv-2*y);
        color=vec4((c+2.0*d)/12.0,1);
    }
}
