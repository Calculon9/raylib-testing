#include "world/lighting.h"
#include "entities/entity_flags.h"
#include "entities/entity_registry.h"
#include "entities/ambience.h" // AmbienceComponent_AmbientLight
#include "entities/sun.h"      // SunComponent, SceneLight_FromSun
#include <math.h>              // fmaxf, atan2f, remainderf
#include "physics/body2d.h"
#include "common/common.h"      // PI
#include "entities/extrusion.h" // ExtrusionComponent (a shadow caster's height)
#include "entities/sprite.h"    // SpriteComponent_HasTexture (a sprite replaces the solid)
#include "math/geometry.h"      // MAX_SHAPE_VERTICES, IsPointInPolygon, Polygon_Triangulate
#include "world/world2d.h"     // A 2D world's entities (shadow casters)
#include "world/world3d.h"     // A 3D body carrying a point light

// Room for the lights a scene is expected to hold (one per world, a handful of worlds). A scene with more lights than
// this still works: the first MAX_LIGHT_CANDIDATES are considered.
#define MAX_LIGHT_CANDIDATES 32

// The Sun that lights `world`: its own, else the nearest ancestor's (the hop cap turns a corrupt chain into "none").
// Returns NULL when no world above it carries one. The id of the carrying world goes to `out_world_id` (INVALID_ENTITY_ID
// when none; may be NULL). The one walk behind Lighting_FindSunWorldId and Lighting_ResolveForWorld: a registry lookup per
// hop, no copying.
static const SunComponent *FindSun(const Universe *universe, const World *world, EntityId *out_world_id)
{
    if (out_world_id)
    {
        *out_world_id = INVALID_ENTITY_ID;
    }
    if (!universe)
    {
        return NULL;
    }
    EntityId world_id = world ? world->grid_space.object.id : Universe_GetRootWorldId(universe);
    for (int hops = 0; hops <= UNIVERSE_MAX_WORLD_DEPTH + 1 && world_id != INVALID_ENTITY_ID; hops++)
    {
        const SunComponent *sun = EntityRegistry_GetSun(world_id);
        if (sun)
        {
            if (out_world_id)
            {
                *out_world_id = world_id;
            }
            return sun;
        }
        world_id = Universe_GetWorldParentId(universe, world_id); // INVALID above the root, which ends the walk
    }
    return NULL;
}

EntityId Lighting_FindSunWorldId(const Universe *universe, const World *world)
{
    EntityId sun_world_id = INVALID_ENTITY_ID;
    FindSun(universe, world, &sun_world_id);
    return sun_world_id;
}
bool Lighting_IsLivePointLight(EntityId light_id, const LightComponent **out_light, const Body2d **out_entity)
{
    const LightComponent *light = EntityRegistry_GetLight(light_id);
    const Body2d *entity = EntityRegistry_GetEntity(light_id);
    bool live = light && light->intensity > 0.0f && entity &&
                (entity->status_flags & ENTITY_STATUS_FLAG_ALIVE) &&
                !EntityRegistry_HasComponent(light_id, ENTITY_COMPONENT_WORLD);
    if (out_light)
    {
        *out_light = light;
    }
    if (out_entity)
    {
        *out_entity = entity;
    }
    return live;
}

float Lighting_PointLightHeight(const LightComponent *light, const Body2d *entity)
{
    if (!light || !entity)
    {
        return 0.0f;
    }
    const ExtrusionComponent *extrusion = EntityRegistry_GetExtrusion(entity->id);
    float extruded = extrusion ? extrusion->height : 0.0f;
    float anchor = (light->anchor == LIGHT_ANCHOR_TOP) ? extruded
                                                       : (light->anchor == LIGHT_ANCHOR_MIDDLE ? 0.5f * extruded : 0.0f);
    return fmaxf(0.0f, entity->z + anchor + light->height_offset);
}

float Lighting_FalloffReach(float distance, float radius, float falloff)
{
    if (!(radius > 0.0f) || !(distance < radius))
    {
        return 0.0f; // Out of reach (or a degenerate radius)
    }
    const float t = distance / radius;
    const float linear = 1.0f - t;
    const float soft_base = 1.0f - (t * t);
    const float soft = soft_base * soft_base;
    return linear + ((soft - linear) * falloff); // mix(linear, soft, falloff)
}

// Give `point` the cone of a spot light, with its direction turned from the carrying entity's own axes into the world:
// `axis_x` and `axis_y` are the entity's forward and left unit vectors on the ground (a 3D body passes its own axes seen
// from above, `up` its own z, so a tilted body points its light with it). A point light (no cone) is left as it is.
static void SetSpotCone(ScenePointLight *point, const LightComponent *light, Vector3d axis_x, Vector3d axis_y, Vector3d axis_z)
{
    if (!LightComponent_IsSpot(light))
    {
        return;
    }
    const Vector3d local = LightComponent_LocalDirection(light);
    point->spot = true;
    point->direction = VectorNormalize_3d(VectorSum_3d(VectorSum_3d(VectorScale_3d(axis_x, local.x),
                                                                    VectorScale_3d(axis_y, local.y)),
                                                       VectorScale_3d(axis_z, local.z)));
    LightCone_Cosines(light, &point->cone_outer_cos, &point->cone_inner_cos);
}

// Give `point` the cone of a spot light carried by a 2D `entity`: its forward and left on the ground, up the world's z.
void Lighting_SetSpotCone2d(ScenePointLight *point, const LightComponent *light, const Body2d *entity)
{
    SetSpotCone(point, light, (Vector3d){entity->local_axis_x.x, entity->local_axis_x.y, 0.0f},
                (Vector3d){entity->local_axis_y.x, entity->local_axis_y.y, 0.0f}, (Vector3d){0.0f, 0.0f, 1.0f});
}

// Add the live point lights that sit in `world_id` to `scene` (up to SCENE_MAX_POINT_LIGHTS), for the wall shading. A
// light in another world is in other coordinates, so it does not shade these walls.
static void CollectWorldPointLights(EntityId world_id, SceneLight *scene)
{
    EntityId light_entities[MAX_LIGHT_CANDIDATES];
    int light_count = EntityRegistry_GetLightEntities(light_entities, MAX_LIGHT_CANDIDATES);
    light_count = light_count > MAX_LIGHT_CANDIDATES ? MAX_LIGHT_CANDIDATES : light_count;
    scene->point_count = 0;
    for (int i = 0; i < light_count && scene->point_count < SCENE_MAX_POINT_LIGHTS; i++)
    {
        const LightComponent *light = NULL;
        const Body2d *entity = NULL;
        // A 3D body's light shines from its centre, raised or lowered by its anchor (BASE: the bottom of its height,
        // MIDDLE: its centre, TOP: its top) and the height offset, as a 2D body's does up its extrusion.
        World3d *body_world = NULL;
        const Body3d *body = World3d_GetBody(light_entities[i], &body_world);
        if (body)
        {
            light = EntityRegistry_GetLight(light_entities[i]);
            if (body_world->base.grid_space.object.id != world_id || !light || !(light->intensity > 0.0f))
            {
                continue;
            }
            // The top and bottom of the body along its own z (its pieces' box), measured from its centre of mass.
            Vector3d low, high;
            Body3d_LocalBounds(body, &low, &high);
            float anchor = (light->anchor == LIGHT_ANCHOR_TOP) ? high.z : (light->anchor == LIGHT_ANCHOR_BASE ? low.z : 0.0f);
            float scale = light->intensity / 255.0f;
            ScenePointLight *point = &scene->points[scene->point_count++];
            *point = (ScenePointLight){.position = {body->position.x, body->position.y},
                                       .height = fmaxf(0.0f, body->position.z + anchor + light->height_offset),
                                       .radius = light->radius,
                                       .falloff = light->falloff,
                                       .red = (float)light->colour.r * scale,
                                       .green = (float)light->colour.g * scale,
                                       .blue = (float)light->colour.b * scale,
                                       .entity_id = light_entities[i]};
            // A spot light's cone turns with the body (its own x forward, y left, z up).
            SetSpotCone(point, light, Quaternion_RotateVector(body->orientation, (Vector3d){1.0f, 0.0f, 0.0f}),
                        Quaternion_RotateVector(body->orientation, (Vector3d){0.0f, 1.0f, 0.0f}),
                        Quaternion_RotateVector(body->orientation, (Vector3d){0.0f, 0.0f, 1.0f}));
            continue;
        }
        if (EntityRegistry_GetEntityWorldId(light_entities[i]) != world_id ||
            !Lighting_IsLivePointLight(light_entities[i], &light, &entity))
        {
            continue;
        }
        // Colour from 0 .. 255 to 0 .. 1, times the intensity, once here rather than per face.
        float scale = light->intensity / 255.0f;
        ScenePointLight *point = &scene->points[scene->point_count++];
        *point = (ScenePointLight){.position = entity->anchor_position,
                                   .height = Lighting_PointLightHeight(light, entity),
                                   .radius = light->radius,
                                   .falloff = light->falloff,
                                   .red = (float)light->colour.r * scale,
                                   .green = (float)light->colour.g * scale,
                                   .blue = (float)light->colour.b * scale,
                                   .entity_id = light_entities[i]};
        Lighting_SetSpotCone2d(point, light, entity);
    }
}

SceneLight Lighting_ResolveForWorld(const Universe *universe, const World *world)
{
    const SunComponent *sun = FindSun(universe, world, NULL);
    SceneLight scene = sun ? SceneLight_FromSun(sun) : SceneLight_Unlit();
    if (!universe)
    {
        return scene;
    }
    EntityId world_id = world ? world->grid_space.object.id : Universe_GetRootWorldId(universe);
    CollectWorldPointLights(world_id, &scene);

    // The ambient light: the world's own AMBIENCE, else the nearest ancestor's (as the light map lays them down), else
    // none (fully lit). The hop cap turns a corrupt chain into "none".
    for (int hops = 0; hops <= UNIVERSE_MAX_WORLD_DEPTH + 1 && world_id != INVALID_ENTITY_ID; hops++)
    {
        const AmbienceComponent *ambience = EntityRegistry_GetAmbience(world_id);
        if (ambience)
        {
            ColourRgba ambient = AmbienceComponent_AmbientLight(ambience);
            scene.ambient_red = (float)ambient.r / 255.0f;
            scene.ambient_green = (float)ambient.g / 255.0f;
            scene.ambient_blue = (float)ambient.b / 255.0f;
            break;
        }
        world_id = Universe_GetWorldParentId(universe, world_id);
    }
    return scene;
}

// ---- Ground shadows of point lights -------------------------------------------------------------
// A point of a solid at height H throws its shadow along the line from the light (at height h) through it, landing
// h / (h - H) times as far from under the light (H < h). So a solid lower than the light casts a shadow that ends: the
// ground between where its base and its top land. A solid as tall as the light, or taller, shadows out to the edge of
// the light's reach. A solid whose base is above the light casts none on the ground, and nor does one round the light
// that rises above it.

#define LIGHT_SHADOW_ARC_STEP (PI / 8.0f) // Radians between the points of an unending shadow's far arc

// A solid that may cast a shadow: its footprint (world-local) and the heights of its base and top.
typedef struct ShadowCaster
{
    Vector2d footprint[MAX_SHAPE_VERTICES];
    int count;
    float base;
    float top;
} ShadowCaster;

// Fill `out` with `entity` as a shadow caster for a light at `centre`, `height` up, with `radius`. False when it casts
// none: not visible, not drawn as a solid, out of reach, its base above the light, or round the light and rising
// above it.
static bool ShadowCasterOf(const Body2d *entity, Vector2d centre, float height, float radius, ShadowCaster *out)
{
    const ExtrusionComponent *extrusion = EntityRegistry_GetExtrusion(entity->id);
    if (!(entity->status_flags & ENTITY_STATUS_FLAG_VISIBLE) || !extrusion ||
        SpriteComponent_HasTexture(EntityRegistry_GetSprite(entity->id)) || entity->z >= height)
    {
        return false;
    }
    // Cheap reach test first: the light against a circle round the footprint's bounding box.
    float reach = radius + (0.5f * (float)VectorMagnitude_2d(entity->bounds_size));
    Vector2d offset = {entity->anchor_position.x - centre.x, entity->anchor_position.y - centre.y};
    int count = (int)entity->surface.surface_vectors.count;
    if (count < 3 || (offset.x * offset.x) + (offset.y * offset.y) > reach * reach)
    {
        return false;
    }
    out->count = count > MAX_SHAPE_VERTICES ? MAX_SHAPE_VERTICES : count;
    out->base = entity->z;
    out->top = entity->z + extrusion->height;
    Body2d_TransformVertices(entity, out->footprint, out->count);
    return !(out->top >= height && IsPointInPolygon(centre, out->footprint, ZERO_VECTOR_2D, out->count));
}

// Where the shadow of `point`, `point_height` up, lands for a light at `centre`, `height` up (point_height < height).
static Vector2d ShadowLanding(Vector2d point, float point_height, Vector2d centre, float height)
{
    float scale = height / (height - point_height);
    return (Vector2d){centre.x + ((point.x - centre.x) * scale), centre.y + ((point.y - centre.y) * scale)};
}

// Piece `piece` of a 3D body as a shadow caster (its outline from above and its lowest and highest points,
// Body3d_PoseOutlineFromAbove), by the same rules as a solid: not a sensor, in reach, its bottom below the light, and
// not round the light and rising above it. Each piece casts its own shadow, so a concave group of pieces shades as its
// shape. False for a piece past the body's count.
static bool ShadowCasterOfBody(const Body3d *body, int piece, Vector2d centre, float height, float radius,
                               ShadowCaster *out)
{
    if (piece >= body->piece_count)
    {
        return false;
    }
    const Body3dPiecePose pose = Body3d_PiecePose(body, piece);
    Vector2d offset = {pose.position.x - centre.x, pose.position.y - centre.y};
    float reach = radius + Body3d_PieceRadius(&body->pieces[piece]);
    // A sensor or a hidden body (VISIBLE cleared, as for a 2D body) casts no shadow.
    if (body->sensor || !(body->flags.status_flags & ENTITY_STATUS_FLAG_VISIBLE) ||
        (offset.x * offset.x) + (offset.y * offset.y) > reach * reach)
    {
        return false;
    }
    out->count = Body3d_PoseOutlineFromAbove(&pose, out->footprint, &out->base, &out->top);
    out->base = fmaxf(out->base, 0.0f); // A body sunk a hair into the floor shades from the floor up
    return out->count >= 3 && out->base < height &&
           !(out->top >= height && IsPointInPolygon(centre, out->footprint, ZERO_VECTOR_2D, out->count));
}

// The next shadow caster of `world` after `*cursor` (start it at 0): its solids (world->bodies) first, then, in a 3D
// world, its bodies' pieces. False when there are no more.
static bool NextShadowCaster(const World *world, int *cursor, Vector2d centre, float height, float radius,
                             ShadowCaster *out)
{
    const World2d *world_2d = World_AsConst2d(world);
    const World3d *world_3d = World_AsConst3d(world);
    const int entity_count = world_2d ? (int)world_2d->bodies.count : 0;
    // Past the entities the cursor walks every body's piece slots (BODY3D_MAX_PIECES each; unused ones cast nothing).
    const int body_count = world_3d ? World3d_BodyCount(world_3d) : 0;
    while (*cursor < entity_count + (body_count * BODY3D_MAX_PIECES))
    {
        int index = (*cursor)++;
        const int slot = index - entity_count;
        bool found = (index < entity_count)
                         ? ShadowCasterOf(&((const Body2d *)world_2d->bodies.items)[index], centre, height, radius, out)
                         : ShadowCasterOfBody(&World3d_Bodies(world_3d)[slot / BODY3D_MAX_PIECES],
                                              slot % BODY3D_MAX_PIECES, centre, height, radius, out);
        if (found)
        {
            return true;
        }
    }
    return false;
}

bool Lighting_LightCastsShadows(const World *world, Vector2d centre, float height, float radius)
{
    ShadowCaster caster;
    int cursor = 0;
    return NextShadowCaster(world, &cursor, centre, height, radius, &caster);
}

// A caster's shadow is everything its footprint sweeps as it is scaled from where its base lands to where its top
// lands: the landed base (handed out as triangles, as it may be concave) plus, for each footprint edge, the band
// between its two landings (a trapezoid: the landed edges are parallel). When the top does not land within twice the
// radius (a solid as tall as the light, or nearly), each band runs instead from the landed base edge out to an arc at
// twice the radius (convex: inside the wedge from the light, beyond the edge, within the circle).
void Lighting_ForEachShadowRegion(const World *world, Vector2d centre, float height, float radius,
                                  LightShadowRegionFn region_fn, void *context)
{
    if (!world || !region_fn)
    {
        return;
    }
    const float far = 2.0f * radius;
    ShadowCaster caster;
    int cursor = 0;
    while (NextShadowCaster(world, &cursor, centre, height, radius, &caster))
    {
        const int count = caster.count;
        Vector2d base[MAX_SHAPE_VERTICES];
        Vector2d top[MAX_SHAPE_VERTICES];
        bool ends = caster.top < height; // The top lands somewhere ...
        for (int i = 0; i < count; i++)
        {
            base[i] = ShadowLanding(caster.footprint[i], caster.base, centre, height);
            if (ends)
            {
                top[i] = ShadowLanding(caster.footprint[i], caster.top, centre, height);
                float dx = top[i].x - centre.x;
                float dy = top[i].y - centre.y;
                ends = (dx * dx) + (dy * dy) <= far * far; // ... and within the drawn reach
            }
        }

        // The landed base.
        int triangles[3 * (MAX_SHAPE_VERTICES - 2)];
        int triangle_count = Polygon_Triangulate(base, count, triangles);
        for (int k = 0; k < triangle_count; k++)
        {
            Vector2d triangle[3] = {base[triangles[k * 3]], base[triangles[(k * 3) + 1]], base[triangles[(k * 3) + 2]]};
            region_fn(triangle, 3, context);
        }

        // Each edge's band.
        for (int i = 0; i < count; i++)
        {
            int next = (i + 1) % count;
            Vector2d region[LIGHT_SHADOW_MAX_POINTS];
            int points = 0;
            region[points++] = base[i];
            region[points++] = base[next];
            if (ends)
            {
                region[points++] = top[next];
                region[points++] = top[i];
            }
            else
            {
                // The far arc from the next corner's direction round to this one's, the short way.
                float angle_a = atan2f(base[i].y - centre.y, base[i].x - centre.x);
                float angle_b = atan2f(base[next].y - centre.y, base[next].x - centre.x);
                float sweep = remainderf(angle_a - angle_b, (2.0f * PI));
                int steps = 1 + (int)(fabsf(sweep) / LIGHT_SHADOW_ARC_STEP);
                for (int s = 0; s <= steps; s++)
                {
                    float angle = angle_b + (sweep * (float)s / (float)steps);
                    region[points++] = (Vector2d){centre.x + (far * cosf(angle)), centre.y + (far * sinf(angle))};
                }
            }
            region_fn(region, points, context);
        }
    }
}
