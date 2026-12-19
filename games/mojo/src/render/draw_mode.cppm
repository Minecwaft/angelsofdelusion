export module mojo.draw_mode;
import std;

export namespace mojo::render {
enum class draw_mode : unsigned {
    scene,            // textured stage geometry; alpha below the cutout masks the sample
    sprite,           // one disc HUD quad, clipped to its atlas rectangle
    panel,            // DrawOverlayBackground's tiled frame around a translucent fill
    billboard,        // one camera-facing spark at a point
    reflection,       // geometry mirrored below the ground at GS FIX 18
    wipe = 6,         // opaque black transition rectangle
    spark,            // particle quads read from the vertex buffer
    quad_batch,       // instanced HUD quads read from the uploaded quad list
};
}
