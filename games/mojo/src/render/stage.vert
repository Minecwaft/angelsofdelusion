#version 460
#extension GL_EXT_buffer_reference : require
#extension GL_EXT_scalar_block_layout : require
#extension GL_GOOGLE_include_directive : require
#include "draw_mode.glsl"
struct Vertex { vec3 position; vec3 normal; vec2 uv; };
layout(buffer_reference, scalar) readonly buffer Vertices { Vertex data[]; };
struct Pose { vec4 model; vec4 roll; };
layout(buffer_reference,scalar) readonly buffer Poses { Pose data[]; };
struct Glyph { vec4 model; vec4 uv; vec2 projection; uint image; uint mode; float alpha; };
layout(buffer_reference, scalar) readonly buffer Glyphs { Glyph data[]; };
layout(push_constant,scalar) uniform Constants {
    Vertices vertices;
    uint image_index, sampler_index;
    vec4 translate_scale;
    vec4 eye_zoom;
    vec2 projection;
    uint hud, object_id;
    vec4 modulation, roll;
    vec3 direction[3], colors[4];
    vec3 right, down, depth;
    Poses poses;
} pc;
layout(location=0) out vec2 uv;
layout(location=1) noperspective out vec3 light;
layout(location=2) out float opacity;
#ifdef STAGE_UI
layout(location=3) flat out vec4 region;
layout(location=4) flat out uvec2 material;
#endif
invariant gl_Position;
void main() {
    opacity=1;
    light=vec3(1);
#ifdef STAGE_UI
    region=vec4(0);
    material=uvec2(pc.image_index,pc.hud);
    if(pc.hud==DRAW_SPRITE || pc.hud==DRAW_PANEL || pc.hud==DRAW_WIPE || pc.hud==DRAW_QUAD_BATCH) {
        const vec2 corner[6]=vec2[6](vec2(0,0),vec2(1,0),vec2(0,1),vec2(0,1),vec2(1,0),vec2(1,1));
        vec2 q=corner[gl_VertexIndex];
        vec4 model=pc.translate_scale, atlas=pc.eye_zoom;
        vec2 projection=pc.projection;
        if(pc.hud==DRAW_QUAD_BATCH) {
            Glyph glyph=Glyphs(pc.vertices).data[gl_InstanceIndex];
            model=glyph.model;
            atlas=glyph.uv;
            projection=glyph.projection;
            material=uvec2(glyph.image,glyph.mode);
            opacity=glyph.alpha;
        }
        gl_Position=vec4((model.xy+model.zw*q)*projection,0,1);
        uv=atlas.xy+atlas.zw*q;
        region=vec4(min(atlas.xy,atlas.xy+atlas.zw),max(atlas.xy,atlas.xy+atlas.zw));
        if(material.y==2) {uv=q;region=atlas;}
        return;
    }
#endif
    Vertex vertex;
    if(pc.hud==DRAW_BILLBOARD) vertex=Vertex(vec3(0),vec3(0),vec2(0));
    else if(pc.hud==DRAW_SPARK) vertex=pc.vertices.data[gl_InstanceIndex];
    else vertex=pc.vertices.data[gl_VertexIndex];
    vec3 raw_normal=vertex.normal;
    vec4 model=pc.translate_scale, rotation=pc.roll;
    uint object_id=pc.object_id & 0x7fffffffu;
    if((pc.object_id & 0x80000000u)!=0u) {
        Pose pose=pc.poses.data[gl_InstanceIndex];
        model=pose.model;
        rotation=pose.roll;
    }
    vec3 p = vertex.position * vec3(model.ww,abs(model.w));
    if(pc.hud==DRAW_SCENE && object_id==16) p.z=vertex.position.z;
    // DrawIceBlockActorModel flattens only Z while breaking.
    if(pc.modulation.z>0.0 && object_id==11) p.z=vertex.position.z*pc.modulation.z;
    // Dynamic actors (0..1 stage wall/ground, 14..15 title wall/floor stay unrotated).
    if(pc.hud!=DRAW_SPARK && object_id>=2 && object_id!=14 && object_id!=15){
        vec4 q=normalize(rotation);
        p+=2.0*cross(q.xyz,cross(q.xyz,p)+q.w*p);
        vertex.normal+=2.0*cross(q.xyz,cross(q.xyz,vertex.normal)+q.w*vertex.normal);
    }
    p+=model.xyz;
    if(pc.hud==DRAW_SPARK){p=vertex.position; light=vec3(vertex.normal.y);}
    if(pc.hud==DRAW_REFLECTION)p.z=-p.z;
    p-=pc.eye_zoom.xyz;
    vec2 screen=vec2(dot(pc.right,p),dot(pc.down,p));
    gl_Position=vec4(screen*pc.projection,1.0,dot(pc.depth,p)+pc.eye_zoom.w);
    if(pc.hud==DRAW_BILLBOARD || pc.hud==DRAW_SPARK){
        const vec2 q[6]=vec2[6](vec2(0,0),vec2(1,0),vec2(0,1),vec2(0,1),vec2(1,0),vec2(1,1));
        uv=q[gl_VertexIndex];
        float diameter=pc.hud==DRAW_SPARK?vertex.normal.x:model.w;
        gl_Position.xy+=(uv-.5)*diameter*pc.projection;
        return;
    }
    // The backdrop and stars use skyLights (ambient 128). The asteroid
    // layer uses a Z rotation for normals while its geometry follows Q2.
    if(object_id!=16 && object_id!=6 && object_id!=12 && object_id!=13){
        vec3 n=vertex.normal;
        if(object_id==5){
            n=raw_normal;
            n.xy=mat2(pc.modulation.x,pc.modulation.y,-pc.modulation.y,pc.modulation.x)*n.xy;
        }
        if(model.w<0) n.xy=-n.xy;
        light=pc.colors[3];
        for(int i=0;i<3;++i)
            light+=pc.colors[i]*max(0.0,dot(n,pc.direction[i]));
        // VU1 converts vertex colors to integers. The GS interpolates
        // Gouraud color in screen space independently of perspective ST.
        light=floor(clamp(light,0.0,255.0))/128.0;
    }
    // The disc's signed V coordinate wraps in the sampler.
    uv = vertex.uv;
}
