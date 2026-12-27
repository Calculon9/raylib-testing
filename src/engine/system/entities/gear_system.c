/**********************************************************************************************
 *
 * GEAR SYSTEM MODULE
 *
 **********************************************************************************************/
#include "system/entities/gear_system.h"
#include <math.h>
#include "entities/entity_registry.h"
#include "world/world2d.h"
#include "world/world3d.h"
#include "world/world.h"
//----------------------------------------------------------------------------------
// Macros and Defines
//----------------------------------------------------------------------------------
// Most gears one world's train walk handles in a frame (the walk's queue and per-gear caches live on the stack).
#define GEAR_SYSTEM_MAX_GEARS 256
// Two gears whose tip circles are apart by up to this fraction of their summed tip radii still mesh, so gears placed
// with their teeth just touching (not overlapping) engage.
#define GEAR_MESH_REACH_SLACK 0.02f
// Modules within this relative difference count as equal.
#define GEAR_MODULE_TOLERANCE 1e-3f
//----------------------------------------------------------------------------------
// Types and Structures Definition
//----------------------------------------------------------------------------------
// One gear of the world, with the radii its drawn outline reaches (in the body's own units, about its anchor).
typedef struct GearEntry
{
    Body2d *body;
    GearComponent *gear;
    float tip_radius;  // Farthest outline corner from the anchor (the tooth tips)
    float root_radius; // Nearest outline corner (the tooth roots)
} GearEntry;
//----------------------------------------------------------------------------------
// Module Functions Definition
//----------------------------------------------------------------------------------
// The tip and root radii of a body's outline: the farthest and nearest corner from its anchor. False for no outline.
static bool OutlineRadii(const Body2d *body, float *out_tip, float *out_root)
{
    const Vector2d *points = (const Vector2d *)body->surface.surface_vectors.items;
    const int count = (int)body->surface.surface_vectors.count;
    if (!points || count < 3)
    {
        return false;
    }
    float tip = 0.0f;
    float root = INFINITY;
    for (int i = 0; i < count; i++)
    {
        const float distance = sqrtf((points[i].x * points[i].x) + (points[i].y * points[i].y));
        tip = fmaxf(tip, distance);
        root = fminf(root, distance);
    }
    *out_tip = tip;
    *out_root = root;
    return true;
}
// Whether two gears mesh: equal modules, and their centres close enough for the teeth to reach into each other but not
// so close that the hubs (root circles) overlap.
static bool GearsEngage(const GearEntry *a, const GearEntry *b)
{
    const float module_scale = fmaxf(a->gear->module, b->gear->module);
    if (fabsf(a->gear->module - b->gear->module) > GEAR_MODULE_TOLERANCE * module_scale)
    {
        return false;
    }
    const Vector2d offset = VectorDiff_2d(b->body->anchor_position, a->body->anchor_position);
    const float distance = sqrtf((offset.x * offset.x) + (offset.y * offset.y));
    const float reach = (a->tip_radius + b->tip_radius) * (1.0f + GEAR_MESH_REACH_SLACK);
    return distance <= reach && distance >= a->root_radius + b->root_radius;
}
// Add a partner to a gear's mesh list (ignored when the list is full).
static void AddMeshPartner(GearComponent *gear, EntityId partner)
{
    if (gear->mesh_partner_count < GEAR_MAX_MESH_PARTNERS)
    {
        gear->mesh_partners[gear->mesh_partner_count++] = partner;
    }
}
// Update all gear entities in a world each frame: find which gears mesh, then drive each gear train from its source (a gear
// with an active MOTOR: MotorComponent_IsActive).
//   1. Engagement: every pair of gears (O(g^2) over the world's gears) is tested by GearsEngage and recorded in both
//      components' mesh_partners. The physics pair filter (GearSystem_AreMeshed) reads that list, so meshed gears do
//      not collide tooth against tooth; the ratio below keeps them turning together instead.
//   2. Drive: a breadth-first walk from each driver gear not yet reached sets every gear it reaches to the train's speed,
//      w_driven = -w_driving * (teeth_driving / teeth_driven), alternating rotation_sign. A rigid train has one speed,
//      so a second driver (a motor on a driven gear) reached by the walk follows the first (in body order) rather than
//      fighting it. The coupling is kinematic: a load on a driven gear does not back-drive the driver's motor or slow
//      the train, so torque-sharing trains are not modelled. The driver's own speed is whatever its motor and contacts
//      leave it (the motor runs before the gears each step, see motor_system.h).
void GearSystem_Update(World2d *world)
{
    if (!world)
    {
        return;
    }
    // Gather the world's gears with their outline radii, clearing last frame's partners.
    GearEntry gears[GEAR_SYSTEM_MAX_GEARS];
    int gear_count = 0;
    Body2d *objects = (Body2d *)world->bodies.items;
    for (int object_index = 0; object_index < world->bodies.count && gear_count < GEAR_SYSTEM_MAX_GEARS; object_index++)
    {
        Body2d *object = &objects[object_index];
        GearComponent *gear = EntityRegistry_GetGear(object->id);
        if (!gear)
        {
            continue;
        }
        gear->mesh_partner_count = 0;
        GearEntry *entry = &gears[gear_count];
        *entry = (GearEntry){.body = object, .gear = gear};
        if (OutlineRadii(object, &entry->tip_radius, &entry->root_radius))
        {
            gear_count++;
        }
    }
    // 1. Engagement.
    for (int a = 0; a < gear_count; a++)
    {
        for (int b = a + 1; b < gear_count; b++)
        {
            if (GearsEngage(&gears[a], &gears[b]))
            {
                AddMeshPartner(gears[a].gear, gears[b].body->id);
                AddMeshPartner(gears[b].gear, gears[a].body->id);
            }
        }
    }
    // 2. Drive each train from its first driver. queue[] holds entry indices; reached[] marks gears already driven.
    bool reached[GEAR_SYSTEM_MAX_GEARS] = {false};
    int queue[GEAR_SYSTEM_MAX_GEARS];
    for (int source = 0; source < gear_count; source++)
    {
        if (reached[source] || !MotorComponent_IsActive(EntityRegistry_GetMotor(gears[source].body->id)) ||
            gears[source].gear->mesh_partner_count == 0)
        {
            continue;
        }
        reached[source] = true;
        gears[source].gear->rotation_sign = 1;
        int head = 0;
        int tail = 0;
        queue[tail++] = source;
        while (head < tail)
        {
            const GearEntry *driving = &gears[queue[head++]];
            for (int p = 0; p < driving->gear->mesh_partner_count; p++)
            {
                // Partners are few (GEAR_MAX_MESH_PARTNERS), so finding their entries by id is a short scan.
                for (int k = 0; k < gear_count; k++)
                {
                    if (reached[k] || gears[k].body->id != driving->gear->mesh_partners[p])
                    {
                        continue;
                    }
                    reached[k] = true;
                    GearEntry *driven = &gears[k];
                    // Meshed external gears turn opposite ways at the inverse ratio of their tooth counts.
                    const float ratio = (float)driving->gear->tooth_count / (float)driven->gear->tooth_count;
                    driven->body->angular_velocity = -driving->body->angular_velocity * ratio;
                    driven->gear->rotation_sign = -driving->gear->rotation_sign;
                    queue[tail++] = k;
                    break;
                }
            }
        }
    }
}
// Whether two bodies are gears the gear system found meshed this frame (see the header).
bool GearSystem_AreMeshed(EntityId a, EntityId b)
{
    const GearComponent *gear = EntityRegistry_GetGear(a);
    if (!gear)
    {
        return false;
    }
    for (int p = 0; p < gear->mesh_partner_count; p++)
    {
        if (gear->mesh_partners[p] == b)
        {
            return true;
        }
    }
    return false;
}
