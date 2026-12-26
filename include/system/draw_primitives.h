/**********************************************************************************************
*
DRAW PRIMITIVES MODULE
*
**********************************************************************************************/
#ifndef DRAW_PRIMITIVES_H
#define DRAW_PRIMITIVES_H

#include "raylib.h"
#include "common/common.h"
#include "camera/camera.h"
#include "math/cvectors.h"
#include "system/texture_registry.h" // TextureId
#include "entities/light.h"            // SceneLight
#include "entities/extrusion.h"        // ExtrusionRing

Color ToRaylibColor(ColourRgba colour);

// Draw a whole texture as a world-space quad. `world_centre` and `world_size` are in WORLD units;
// `space_to_pixel_mtx` is the SAME world->pixel matrix the surrounding draw uses (so the texture
// tracks camera pan/zoom/rotation identically to the vector geometry). `tint` modulates the
// texture ({255,255,255,255} => untinted). No-op if `texture_id` resolves to no texture.
//
// A3 LIMITATION: this decomposes the affine matrix into DrawTexturePro's position + per-axis size +
// single rotation model. That is EXACT only for a non-sheared, per-axis-uniform world->pixel
// transform (pan/zoom/camera-rotation are fine). It CANNOT represent shear/skew; if a sheared
// world basis ever reaches the viewport the texture will not track the geometry exactly. The
// documented escape hatch is a rotated-quad via rlgl (transform the 4 corners through the matrix +
// textured triangles), which composes with ANY affine matrix. That fallback is deliberately NOT
// implemented — keep this primitive to the single DrawTexturePro call until runtime shows skew
// artefacts (the spike validated pan/zoom/rotation tracking with no shear, so it is not needed).
//
// world_rotation_radians is the ENTITY's OWN rotation (Newtonoid2d.rotation, radians). It composes
// with the matrix-derived angle so the sprite spins with the entity exactly as the vertex path does
// (which applies the entity basis BEFORE the matrix). Both terms use the same CCW math-angle
// convention (local_axis_x = (cos, sin); the matrix angle is atan2(U.y, U.x)), so they simply ADD.
void DrawTextureInWorld(TextureId texture_id, Vector2d world_centre, Vector2d world_size,
                        Matrix3x3 space_to_pixel_mtx, ColourRgba tint, float world_rotation_radians);
// Draw a world-space parallelogram (`top_left`, `top_right`, `bottom_left`; the fourth corner implied) textured with
// coordinates running from `uv_min` at top_left to `uv_max` at the far corner, so a repeating texture tiles across it
// (a matter quad's cells: one repeat per cell). Works under a flat or a tilted camera (the latter cut into pieces so the
// texture does not warp).
void DrawTiledQuadInWorld(TextureId texture_id, Vector2d top_left, Vector2d top_right, Vector2d bottom_left,
                          Vector2d uv_min, Vector2d uv_max, Matrix3x3 space_to_pixel_mtx, ColourRgba tint);
// Draw a texture STANDING on the ground at `ground_position` (its feet), `world_size` wide and tall
// in world units. Under a projective (tilted ground camera) matrix it is a screen-facing billboard
// scaled by depth, with its bottom edge on the projected feet. Under an affine (flat top-down)
// matrix there is no depth, so it falls back to DrawTextureInWorld (flat, centred on the position,
// spun by `world_rotation_radians`). Callers sort standing sprites back to front by the depth
// MatrixW_3x3_Vector2d(matrix, ground_position) (larger = further).
void DrawUprightSpriteInWorld(TextureId texture_id, Vector2d ground_position, Vector2d world_size,
                              Matrix3x3 space_to_pixel_mtx, ColourRgba tint, float world_rotation_radians);

// Fill the polygon `world_vertices` (`count` of them, any winding, convex or concave) with a texture: vertex i takes
// texture coordinate `uvs[i]` (0..1 covers the texture once; larger values repeat it). The polygon is ear-clipped into
// triangles; under a projective (tilted camera) matrix each triangle is split into smaller ones where its depth varies,
// so the texture does not warp, and pieces on or behind the near plane are skipped. Transparent texels show what is
// already drawn. No-op if `texture_id` resolves to no texture.
void DrawTexturedPolygonInWorld(TextureId texture_id, const Vector2d *world_vertices, const Vector2d *uvs, int count,
                                Matrix3x3 space_to_pixel_mtx, ColourRgba tint);

// ---- Extruded polygons ----------------------------------------------------------------------------
// A footprint polygon drawn as a solid under a tilted (projective) camera. `up_column` is the world's height column
// (ResolveWorldHeightColumn); with it, a point lifted by h projects from  M*(x, y, 1) + h * up_column.

// `matrix` with every point raised by `height` (world-local units): the translation column gains height * up_column.
// Drawing the flat footprint with the raised matrix draws the ROOF.
Matrix3x3 RaiseMatrix(Matrix3x3 matrix, Vector3d up_column, float height);

// The up column to raise things with under `matrix`: the camera's `height_column` under a tilted (projective) camera, and
// straight up the screen by one world unit's length in pixels under a flat top-down one (the Isaac-style view, where a
// raised body is drawn above its shadow). Used to draw airborne bodies (z > 0) under either camera.
Vector3d HeightColumnForDrawing(Matrix3x3 matrix, Vector3d height_column);

// How many pixels one world unit covers at `point` under `matrix`, measured along the line of constant depth (the
// direction the ground is not foreshortened), so it includes the zoom, the world's scale and, under a projective
// matrix, the point's depth. Used to size standing sprites and to scale outline widths. 0 behind the camera.
float ScreenScaleAtPoint(Matrix3x3 matrix, Vector2d point);

// How a face of an extruded solid is painted (see DrawExtrudedProfile): a texture, or a flat colour.
typedef enum ExtrusionTextureMapping
{
    EXTRUSION_TEXTURE_STRETCH = 0,
    EXTRUSION_TEXTURE_TILE,
    EXTRUSION_TEXTURE_WRAP
} ExtrusionTextureMapping;
typedef struct ExtrusionFace
{
    TextureId texture_id;
    ColourRgba tint;
    ExtrusionTextureMapping mapping;
    float tile_size; // TILE only, > 0
    ColourRgba colour; // Used when there is no texture: the face's flat colour (alpha 0 = the solid's fill colour)
    float cell_variety; // A matter wall's per-cell brightness variety (Gfx2d_SetLitCellVariety; TILE in cells); 0 = none
} ExtrusionFace;

// How textures lie on an extruded solid's walls, measured once per solid and shared by the 2D and 3D views: where each
// wall starts along the perimeter (world units), the whole perimeter, and the length walked up the profile to each ring
// (on a footprint of the mean radius, so a curved profile is covered evenly).
typedef struct ExtrusionTexCoords
{
    int count; // Footprint vertices
    float perimeter_start[MAX_SHAPE_VERTICES];
    float perimeter;
    float arc[EXTRUSION_MAX_RINGS];
    float arc_total; // The full arc (1 when the profile has no length)
} ExtrusionTexCoords;

// Measure a solid (its footprint and rings, as for DrawExtrudedProfile) for ExtrusionTexCoords_Face.
void ExtrusionTexCoords_Measure(const Vector2d *vertices, int count, const ExtrusionRing *rings, int ring_count,
                                ExtrusionTexCoords *out);

// The texture coordinates of the face between ring `ring` and the next, above footprint edge `edge`, painted with
// `face` (see DrawExtrudedProfile for STRETCH / TILE / WRAP): corners in the order edge start low, edge end low, edge
// end high, edge start high.
void ExtrusionTexCoords_Face(const ExtrusionTexCoords *m, const ExtrusionFace *face, int ring, int edge,
                             Vector2d out_uv[4]);

// How an extruded solid is painted (everything DrawExtrudedProfile needs besides its shape and matrix), so a new look
// option is one field here rather than another parameter on every call.
typedef struct ExtrusionLook
{
    ColourRgba fill;                        // Face colour (shaded per face) where a wall has no face of its own
    ColourRgba line;                        // Outline colour
    float line_width;                       // Outline width in screen pixels; 0 = no outline
    const SceneLight *light;                // Directional light that shades the faces (required)
    const ExtrusionFace *const *wall_faces; // One entry per footprint edge, or NULL (see DrawExtrudedProfile)
    float emissive; // 0: the walls are lit; above 0 they give off this brightness (light map mask; pass an unlit light)
} ExtrusionLook;

// Draw the SIDES of an extruded solid: the footprint `vertices` (world-local, `count` of them, in the same space as
// `matrix`) stacked as `rings` (Extrusion_BuildRings: each the footprint scaled about its centroid and lifted to a height),
// with a face joining each ring to the next along every footprint edge, painted as `look` says. Back faces are culled
// and the rest drawn far to near, which is exact for a convex solid. Each face is shaded by the directional light (a
// vertical face: ambient, plus strength when it faces the sun; an upward face blends toward the plain fill colour) and
// filled with the fill colour, or textured. After the faces, the silhouette is outlined in the line colour and width,
// plus every crease of a straight-sided solid (two rings); a curved solid's inner edges are not outlined.
// Draw the roof afterwards (the top ring, ExtrudedProfileRing, with the matrix raised to its height). Does nothing under
// an affine (flat top-down) matrix, where the footprint is just drawn flat.
//
// `look->wall_faces` (may be NULL) holds one entry per footprint edge; entry i paints every face above edge i (wall i):
// in its own flat colour when it has no texture (still shaded), otherwise textured instead of filled: STRETCH one copy
// per wall, TILE every tile_size world units with u along the perimeter (tiles continue round corners) and v up the
// profile, WRAP one copy once round the perimeter (seam at the first vertex) and up the full profile. The texture is
// tinted by texture->tint times the face's shade.
void DrawExtrudedProfile(const Vector2d *vertices, int count, const ExtrusionRing *rings, int ring_count,
                         Matrix3x3 matrix, Vector3d up_column, const ExtrusionLook *look);

// Draw every edge of the extruded solid's ring mesh (front and back faces, top ring included) in `colour`, as a
// wireframe over the drawn solid: the geometry editor's view of the selected entity. Nothing under an affine matrix.
void DrawExtrudedProfileWireframe(const Vector2d *vertices, int count, const ExtrusionRing *rings, int ring_count,
                                  Matrix3x3 matrix, Vector3d up_column, ColourRgba colour);

// True when the screen pixel lies on the roof or any front face of the extruded solid (exactly the shape
// DrawExtrudedProfile plus the roof draw). `out_depth` receives the average ground depth (matrix w; smaller = nearer).
// False under an affine matrix, where nothing is extruded.
bool ExtrudedProfileHitTest(const Vector2d *vertices, int count, const ExtrusionRing *rings, int ring_count,
                            Matrix3x3 matrix, Vector3d up_column, Vector2d pixel, float *out_depth);

// The footprint scaled about its area centroid by `scale`, into out (count entries): one ring of the solid, used to
// draw the roof (the top ring) the same way the sides are built.
void ExtrudedProfileRing(const Vector2d *vertices, int count, float scale, Vector2d *out);
// The screen rectangle (pixels, min = top-left, max = bottom-right) a standing sprite occupies under a
// projective matrix, plus its depth (matrix w; smaller = nearer). Exactly what DrawUprightSpriteInWorld
// draws, so picking uses the same footprint. Returns false under an affine matrix (nothing stands up) or
// when the sprite is on or behind the near plane. Any output pointer may be NULL.
bool GetUprightSpriteScreenRect(Vector2d ground_position, Vector2d world_size, Matrix3x3 space_to_pixel_mtx,
                                Vector2d *out_min, Vector2d *out_max, float *out_depth);

// The closed outline of a polygon (world-local vertices) through `matrix`, `line_width` screen pixels wide with round
// joins (a width of 0 or less draws nothing). With `light` given, its edges are rim-lit by the light's point lights where
// they face one (the lit-solid shader's outline mode, as a solid's wall edges are); `height` is the polygon's height
// above the ground, for the lights' distance. Plain lines are drawn instead when `light` is NULL, no point light reaches
// the polygon, part of it is behind the camera, or the shader is unavailable.
void DrawPolygonOutline(const Vector2d *vertices, int count, Matrix3x3 matrix, float height, const SceneLight *light,
                        ColourRgba colour, float line_width);

// Keep a drawn polygon (world-local `vertices`, `count` of them, through `matrix`) out of the darkness: the light map is
// set to `brightness` over it (1 = as drawn, up to twice as bright; see LightMap_AddMask), so an emissive body gives off
// light rather than being lit. Concave outlines are split into triangles (Polygon_Triangulate). Nothing when any vertex
// is behind the camera.
void AddEmissiveMask(const Vector2d *vertices, int count, Matrix3x3 matrix, float brightness);

// As DrawTransformedLineEx, with round joins (Gfx2d_DrawJoinedLine): for outlines whose thick edges must meet cleanly.
void DrawTransformedJoinedLine(Vector2d start, Vector2d end, Matrix3x3 tfrm_mtx, float line_width,
                               ColourRgba line_colour);
void DrawTransformedLineEx(Vector2d start, Vector2d end, Matrix3x3 world_to_pixel_mtx, float line_width, ColourRgba line_colour);
void DrawTransformedLineV(Vector2d start, Vector2d end, Matrix3x3 world_to_pixel_mtx, ColourRgba line_colour);
// As DrawTransformedLineEx, but transforms the endpoints to pixel space, clips the
// resulting pixel-space segment to the axis-aligned rectangle [clip_min, clip_max]
// (Liang-Barsky), and draws only the surviving portion. Clipping happens AFTER the
// transform, so it is correct under camera rotation and zoom. Lines fully outside the
// rectangle are skipped.
void DrawTransformedLineClippedEx(Vector2d start, Vector2d end, Matrix3x3 tfrm_mtx,
                                  float line_width, ColourRgba line_colour,
                                  Vector2d clip_min, Vector2d clip_max);
// Thin wrapper over DrawTransformedLineClippedEx with a 1.0f line width, mirroring
// DrawTransformedLineV for the grid draw sites.
void DrawTransformedLineClippedV(Vector2d start, Vector2d end, Matrix3x3 tfrm_mtx,
                                 ColourRgba line_colour,
                                 Vector2d clip_min, Vector2d clip_max);
void DrawTransformedArrowV(Vector2d start, Vector2d end, Matrix3x3 world_to_pixel_mtx, ColourRgba line_colour);

// Filled triangle / quad in SOURCE coordinates, transformed through `world_to_pixel_mtx`. Under a
// projective (tilted ground) matrix the polygon is first clipped to the camera's near plane, so
// geometry on or behind the camera never produces garbage; under an affine matrix they are exactly
// the plain transform-and-fill they replaced. The triangle is drawn in the order given. The quad
// draws as the two triangles (c2,c1,c0) and (c3,c2,c0), the winding the grid fill always used.
void DrawTransformedTriangleFill(Vector2d a, Vector2d b, Vector2d c, Matrix3x3 world_to_pixel_mtx,
                                 ColourRgba colour);
void DrawTransformedQuadFill(Vector2d c0, Vector2d c1, Vector2d c2, Vector2d c3,
                             Matrix3x3 world_to_pixel_mtx, ColourRgba colour);

#endif