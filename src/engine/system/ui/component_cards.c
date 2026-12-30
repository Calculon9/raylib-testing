/**********************************************************************************************
*
COMPONENT CARDS MODULE (implementation)
*
Every card binding carries a key packing the card's OWNER (the panel, through its target getter)
and the FIELD: key = owner * CARD_KEY_STRIDE + field. A query or write first resolves the owner's
target id, then the component on it, so the same functions serve every panel.
*
**********************************************************************************************/
#include "system/ui/component_cards.h"

#include <math.h>   // isfinite
#include <stdint.h> // intptr_t (chip user data)
#include <stdio.h>  // snprintf (element ids)
#include <string.h> // memset
#include "math/helpers.h"             // DEGREES_PER_RADIAN (the sun's angles are shown in degrees)
#include "colour/colour.h"            // Colour_ParseText / Colour_FormatText
#include "entities/entity_registry.h" // EntityRegistry_GetLight / GetSun / GetAmbience
#include "system/systems.h"           // BindTextboxDynamic
#include "system/ui/panel_shared.h"   // PanelShared_Find

#define CARD_KEY_STRIDE 16 // Fields per card owner in a packed key (every card has fewer)

static ComponentCardTargetFn s_owner_targets[COMPONENT_CARDS_MAX_OWNERS];
static int s_owner_count = 0;

// Colour field text per owner and card (the binding core copies a string value straight away).
static char s_light_colour_text[COMPONENT_CARDS_MAX_OWNERS][16];
static char s_ambience_colour_text[COMPONENT_CARDS_MAX_OWNERS][16];

int ComponentCards_AddTarget(ComponentCardTargetFn target)
{
    for (int i = 0; i < s_owner_count; i++)
    {
        if (s_owner_targets[i] == target)
        {
            return i;
        }
    }
    if (!target || s_owner_count >= COMPONENT_CARDS_MAX_OWNERS)
    {
        return -1;
    }
    s_owner_targets[s_owner_count] = target;
    return s_owner_count++;
}

// The id the cards of `owner` act on, or INVALID_ENTITY_ID.
static EntityId OwnerTarget(int owner)
{
    return (owner >= 0 && owner < s_owner_count && s_owner_targets[owner]) ? s_owner_targets[owner]()
                                                                          : INVALID_ENTITY_ID;
}

// Split a packed key into its owner and field.
static int KeyOwner(int key) { return key / CARD_KEY_STRIDE; }
static int KeyField(int key) { return key % CARD_KEY_STRIDE; }

// ============================================================================
// Defaults and names
// ============================================================================

bool ComponentCards_BuildDefault(EntityComponentType type, EntityComponent *out)
{
    if (!out)
    {
        return false;
    }

    EntityComponent comp = {.type = type};
    switch (type)
    {
    case ENTITY_COMPONENT_PORTAL:
    {
        PortalComponentParams portal_params = {
            .entrant_roles = ENTITY_ROLE_BODY | ENTITY_ROLE_PROJECTILE,
            .cooldown_frames = 30};
        PortalComponent_Initialise(&comp.data.portal, &portal_params);
        break;
    }
    case ENTITY_COMPONENT_ROTOR:
        memset(&comp.data.rotor, 0, sizeof(comp.data.rotor)); // Zero defaults, as before the cards were shared
        break;
    case ENTITY_COMPONENT_GEAR:
        memset(&comp.data.gear, 0, sizeof(comp.data.gear));
        break;
    case ENTITY_COMPONENT_MOTOR:
    {
        // 2 rad/s (the old rotor spin) with a torque limit large enough to reach it at once.
        MotorComponentParams motor_params = MotorComponent_DefaultParams();
        if (!MotorComponent_Initialise(&comp.data.motor, &motor_params))
        {
            return false;
        }
        break;
    }
    case ENTITY_COMPONENT_FLUID:
    {
        // A cubic metre container half full of the first fluid, its headspace at atmospheric pressure.
        FluidComponentParams fluid_params = FluidComponent_DefaultParams();
        if (!FluidComponent_Initialise(&comp.data.fluid, &fluid_params))
        {
            return false;
        }
        break;
    }
    case ENTITY_COMPONENT_SUBSTANCE:
        // The default substance (density 1, hardness 2000, ...), typed over on the card.
        comp.data.substance = Substance_Default();
        break;
    case ENTITY_COMPONENT_LABEL:
        // A placeholder name, typed over on the card.
        if (!LabelComponent_Initialise(&comp.data.label, LABEL_DEFAULT_TEXT))
        {
            return false;
        }
        break;
    case ENTITY_COMPONENT_HEALTH:
        if (!HealthComponent_InitialiseDefault(&comp.data.health))
        {
            return false;
        }
        break;
    case ENTITY_COMPONENT_DAMAGE:
    {
        // Default damage matches the bolt definition (1.0, physical).
        DamageComponentParams damage_params = {.amount = 1.0f, .type = DAMAGE_TYPE_PHYSICAL};
        if (!DamageComponent_Initialise(&comp.data.damage, &damage_params))
        {
            return false;
        }
        break;
    }
    case ENTITY_COMPONENT_PROJECTILE:
    {
        // Default: no pierce and no owner (the owner is set when a projectile is fired).
        ProjectileComponentParams projectile_params = {.owner_id = INVALID_ENTITY_ID, .pierce_count = 0};
        if (!ProjectileComponent_Initialise(&comp.data.projectile, &projectile_params))
        {
            return false;
        }
        break;
    }
    case ENTITY_COMPONENT_LAUNCHER:
    {
        // Shared defaults (also used by the prefab loader) so the two paths cannot drift.
        LauncherComponentParams launcher_params = LauncherComponent_DefaultParams();
        if (!LauncherComponent_Initialise(&comp.data.launcher, &launcher_params))
        {
            return false;
        }
        break;
    }
    case ENTITY_COMPONENT_SPRITE:
    {
        // A blank sprite: no texture (so the entity keeps its look until one is entered in COMP SPRITE), one world
        // unit square (resized to each entity's bounds when attached), untinted and flat.
        SpriteComponentParams sprite_params = {
            .size = {1.0f, 1.0f},
            .offset = {0.0f, 0.0f},
            .tint = {255, 255, 255, 255},
            .upright = false};
        if (!SpriteComponent_Initialise(&comp.data.sprite, &sprite_params))
        {
            return false;
        }
        break;
    }
    case ENTITY_COMPONENT_EXTRUSION:
    {
        // Default: a BOX one world unit tall (the standard 1 x 1 footprint becomes a cube); the taper and curved
        // profiles start from their usual top scale and segment count when chosen.
        ExtrusionComponentParams extrusion_params = {.height = 1.0f,
                                                     .top_scale = EXTRUSION_DEFAULT_TOP_SCALE,
                                                     .profile = EXTRUSION_PROFILE_BOX,
                                                     .segments = EXTRUSION_DEFAULT_SEGMENTS};
        if (!ExtrusionComponent_Initialise(&comp.data.extrusion, &extrusion_params))
        {
            return false;
        }
        break;
    }
    case ENTITY_COMPONENT_LIGHT:
    {
        // A warm lamp glow.
        LightComponentParams light_params = LightComponent_DefaultParams();
        if (!LightComponent_Initialise(&comp.data.light, &light_params))
        {
            return false;
        }
        break;
    }
    case ENTITY_COMPONENT_SUN:
    {
        // A sun 50 degrees up at the original fixed direction.
        SunComponentParams sun_params = SunComponent_DefaultParams();
        if (!SunComponent_Initialise(&comp.data.sun, &sun_params))
        {
            return false;
        }
        break;
    }
    case ENTITY_COMPONENT_TEXTURES:
    {
        // One blank slot covering TOP and ALL WALLS, so entering a texture textures the whole entity.
        TexturesComponentParams textures_params = {.slot_count = 1};
        textures_params.slots[0] = TexturesSlot_DefaultParams();
        if (!TexturesComponent_Initialise(&comp.data.textures, &textures_params, NULL))
        {
            return false;
        }
        break;
    }
    case ENTITY_COMPONENT_AMBIENCE:
    {
        // Half dark with a neutral colour, so point lights show straight away.
        AmbienceComponentParams ambience_params = AmbienceComponent_DefaultParams();
        if (!AmbienceComponent_Initialise(&comp.data.ambience, &ambience_params))
        {
            return false;
        }
        break;
    }
    case ENTITY_COMPONENT_MESH:
    {
        // No file yet (the body keeps drawing its shape until one is entered in COMP MESH), unit scale, y up.
        MeshComponentParams mesh_params = MeshComponent_DefaultParams();
        if (!MeshComponent_Initialise(&comp.data.mesh, &mesh_params))
        {
            return false;
        }
        break;
    }
    case ENTITY_COMPONENT_MATTER:
        // MATTER is made from the body's pieces (MatterFields_ConvertSelected), not from pure defaults: refuse it here.
        return false;
    case ENTITY_COMPONENT_NONE:
    default:
        // WORLD / NONE are not attachable with pure defaults: refuse so ADD can never fabricate them.
        return false;
    }

    *out = comp;
    return true;
}

const char *ComponentCards_TypeName(EntityComponentType type)
{
    switch (type)
    {
    case ENTITY_COMPONENT_PORTAL: return "PORTAL";
    case ENTITY_COMPONENT_ROTOR: return "ROTOR";
    case ENTITY_COMPONENT_GEAR: return "GEAR";
    case ENTITY_COMPONENT_MOTOR: return "MOTOR";
    case ENTITY_COMPONENT_FLUID: return "FLUID";
    case ENTITY_COMPONENT_LABEL: return "LABEL";
    case ENTITY_COMPONENT_SUBSTANCE: return "SUBSTANCE";
    case ENTITY_COMPONENT_HEALTH: return "HEALTH";
    case ENTITY_COMPONENT_DAMAGE: return "DAMAGE";
    case ENTITY_COMPONENT_PROJECTILE: return "PROJECTILE";
    case ENTITY_COMPONENT_LAUNCHER: return "LAUNCHER";
    case ENTITY_COMPONENT_SPRITE: return "SPRITE";
    case ENTITY_COMPONENT_EXTRUSION: return "EXTRUSION";
    case ENTITY_COMPONENT_LIGHT: return "LIGHT";
    case ENTITY_COMPONENT_TEXTURES: return "TEXTURES";
    case ENTITY_COMPONENT_AMBIENCE: return "AMBIENCE";
    case ENTITY_COMPONENT_SUN: return "SUN";
    case ENTITY_COMPONENT_MESH: return "MESH";
    case ENTITY_COMPONENT_MATTER: return "MATTER";
    default: return "?"; // NONE / WORLD are never listed
    }
}

// ============================================================================
// Shared helpers
// ============================================================================

// Find "<prefix><suffix>" under root, logging a miss under the panel's name.
static UIElement *FindCardElement(UIElement *root, const char *panel_name, const char *prefix, const char *suffix)
{
    char id[48];
    snprintf(id, sizeof id, "%s%s", prefix, suffix);
    return PanelShared_Find(root, panel_name, id);
}

// ============================================================================
// LIGHT card
// ============================================================================

// Light field numbers (the field half of a packed key). A point light only: the sun has its own card below.
enum
{
    LIGHT_FIELD_COLOUR = 0,   // colour text
    LIGHT_FIELD_RADIUS,       // world units, (0, LIGHT_RADIUS_MAX]
    LIGHT_FIELD_INTENSITY,    // 0 .. LIGHT_INTENSITY_MAX
    LIGHT_FIELD_HEIGHT,       // world units from the anchor, |height| <= LIGHT_HEIGHT_OFFSET_MAX
    LIGHT_FIELD_FALLOFF,      // 0 .. LIGHT_FALLOFF_MAX: straight-line fade to soft curve
    LIGHT_FIELD_CONE_ANGLE,   // degrees, 0 (a point light) .. LIGHT_CONE_ANGLE_MAX (stored in radians)
    LIGHT_FIELD_CONE_SOFTNESS, // 0 .. LIGHT_CONE_SOFTNESS_MAX
    LIGHT_FIELD_HEADING,      // degrees about z from the entity's forward axis (stored in radians)
    LIGHT_FIELD_PITCH,        // degrees above the horizontal, +-LIGHT_PITCH_MAX (stored in radians)
};

// The light on the target of a key's owner, or NULL.
static LightComponent *KeyLight(int key)
{
    EntityId target = OwnerTarget(KeyOwner(key));
    return target != INVALID_ENTITY_ID ? EntityRegistry_GetLight(target) : NULL;
}

// DYNAMIC read for one light field. BIND_NONE when the target has no light.
static BindingValue QueryLightField(int key)
{
    const LightComponent *light = KeyLight(key);
    if (!light)
    {
        return (BindingValue){ .type = BIND_NONE };
    }
    switch (KeyField(key))
    {
    case LIGHT_FIELD_RADIUS: return (BindingValue){ .type = BIND_FLOAT, .as.f = light->radius };
    case LIGHT_FIELD_INTENSITY: return (BindingValue){ .type = BIND_FLOAT, .as.f = light->intensity };
    case LIGHT_FIELD_HEIGHT: return (BindingValue){ .type = BIND_FLOAT, .as.f = light->height_offset };
    case LIGHT_FIELD_FALLOFF: return (BindingValue){ .type = BIND_FLOAT, .as.f = light->falloff };
    case LIGHT_FIELD_CONE_ANGLE: return (BindingValue){ .type = BIND_FLOAT, .as.f = light->cone_angle * DEGREES_PER_RADIAN };
    case LIGHT_FIELD_CONE_SOFTNESS: return (BindingValue){ .type = BIND_FLOAT, .as.f = light->cone_softness };
    case LIGHT_FIELD_HEADING: return (BindingValue){ .type = BIND_FLOAT, .as.f = light->heading * DEGREES_PER_RADIAN };
    case LIGHT_FIELD_PITCH: return (BindingValue){ .type = BIND_FLOAT, .as.f = light->pitch * DEGREES_PER_RADIAN };
    case LIGHT_FIELD_COLOUR:
    {
        char *text = s_light_colour_text[KeyOwner(key)];
        Colour_FormatText(light->colour, text, sizeof s_light_colour_text[0]);
        return (BindingValue){ .type = BIND_STRING, .as.s = text };
    }
    default: return (BindingValue){ .type = BIND_NONE };
    }
}

// DYNAMIC write for one light field. Rejects (false, the field reverts) anything out of range: a non-finite number, a
// radius outside (0, LIGHT_RADIUS_MAX], an intensity outside 0 .. LIGHT_INTENSITY_MAX, a height beyond
// LIGHT_HEIGHT_OFFSET_MAX or colour text that does not parse.
static bool WriteLightField(int key, BindingValue value)
{
    LightComponent *light = KeyLight(key);
    if (!light)
    {
        return false;
    }
    int field = KeyField(key);
    if (field == LIGHT_FIELD_COLOUR)
    {
        ColourRgba parsed;
        if (value.type != BIND_STRING || !Colour_ParseText(value.as.s, &parsed))
        {
            return false;
        }
        light->colour = parsed;
        return true;
    }
    if (value.type != BIND_FLOAT || !isfinite(value.as.f))
    {
        return false;
    }
    float v = value.as.f;
    switch (field)
    {
    case LIGHT_FIELD_RADIUS: if (v <= 0.0f || v > LIGHT_RADIUS_MAX) return false; light->radius = v; return true;
    case LIGHT_FIELD_INTENSITY: if (v < 0.0f || v > LIGHT_INTENSITY_MAX) return false; light->intensity = v; return true;
    case LIGHT_FIELD_HEIGHT: if (fabsf(v) > LIGHT_HEIGHT_OFFSET_MAX) return false; light->height_offset = v; return true;
    case LIGHT_FIELD_FALLOFF: if (v < 0.0f || v > LIGHT_FALLOFF_MAX) return false; light->falloff = v; return true;
    // The angles are entered in degrees and stored in radians.
    case LIGHT_FIELD_CONE_ANGLE:
        if (v < 0.0f || v * RADIANS_PER_DEGREE > LIGHT_CONE_ANGLE_MAX) return false;
        light->cone_angle = v * RADIANS_PER_DEGREE;
        return true;
    case LIGHT_FIELD_CONE_SOFTNESS: if (v < 0.0f || v > LIGHT_CONE_SOFTNESS_MAX) return false; light->cone_softness = v; return true;
    case LIGHT_FIELD_HEADING: light->heading = v * RADIANS_PER_DEGREE; return true;
    case LIGHT_FIELD_PITCH:
        if (fabsf(v * RADIANS_PER_DEGREE) > LIGHT_PITCH_MAX) return false;
        light->pitch = v * RADIANS_PER_DEGREE;
        return true;
    default: return false;
    }
}

// DYNAMIC read for a light anchor chip (field = LightAnchor): 1 (amber) when the target's light sits at that anchor.
static BindingValue QueryLightAnchor(int key)
{
    const LightComponent *light = KeyLight(key);
    return (BindingValue){ .type = BIND_INT, .as.i = (light && light->anchor == KeyField(key)) ? 1 : 0 };
}

// Click on a light anchor chip: put the target's light at the BASE, MIDDLE or TOP of its entity (the packed key arrives
// through interaction_user_data).
static void HandleLightAnchorClick(UIElement *button)
{
    if (!button)
    {
        return;
    }
    int key = (int)(intptr_t)button->interaction_user_data;
    LightComponent *light = KeyLight(key);
    if (light && KeyField(key) < LIGHT_ANCHOR_COUNT)
    {
        light->anchor = KeyField(key);
    }
}

void ComponentCards_BindLight(UIElement *root, const char *panel_name, const char *prefix, int owner,
                              UIElement *out_fields[COMPONENT_CARD_LIGHT_FIELDS])
{
    static const struct
    {
        const char *suffix;
        int field;
        BindingValueType type;
        int precision;
    } s_fields[COMPONENT_CARD_LIGHT_FIELDS] = {
        {"colour", LIGHT_FIELD_COLOUR, BIND_STRING, 0}, {"radius", LIGHT_FIELD_RADIUS, BIND_FLOAT, 1},
        {"intensity", LIGHT_FIELD_INTENSITY, BIND_FLOAT, 2}, {"height", LIGHT_FIELD_HEIGHT, BIND_FLOAT, 2},
        {"falloff", LIGHT_FIELD_FALLOFF, BIND_FLOAT, 2},
        {"cone_angle", LIGHT_FIELD_CONE_ANGLE, BIND_FLOAT, 1}, {"cone_softness", LIGHT_FIELD_CONE_SOFTNESS, BIND_FLOAT, 2},
        {"heading", LIGHT_FIELD_HEADING, BIND_FLOAT, 1}, {"pitch", LIGHT_FIELD_PITCH, BIND_FLOAT, 1},
    };
    for (int i = 0; i < COMPONENT_CARD_LIGHT_FIELDS; i++)
    {
        UIElement *field = FindCardElement(root, panel_name, prefix, s_fields[i].suffix);
        BindTextboxDynamic(field, s_fields[i].type, s_fields[i].precision, QueryLightField, WriteLightField,
                           (owner * CARD_KEY_STRIDE) + s_fields[i].field);
        out_fields[i] = field;
    }
    // BASE / MIDDLE / TOP chips: a click sets the target light's anchor; the binding highlights the current one.
    static const struct
    {
        const char *suffix;
        int value;                // The anchor the chip selects (the field half of its key)
        UIEventHandler on_click;  // Sets it on the target's light
        BindingQueryFn query;     // Highlights the chip while the light has it
    } s_chips[] = {
        {"base", LIGHT_ANCHOR_BASE, HandleLightAnchorClick, QueryLightAnchor},
        {"middle", LIGHT_ANCHOR_MIDDLE, HandleLightAnchorClick, QueryLightAnchor},
        {"top", LIGHT_ANCHOR_TOP, HandleLightAnchorClick, QueryLightAnchor},
    };
    for (size_t i = 0; i < sizeof s_chips / sizeof s_chips[0]; i++)
    {
        UIElement *chip = FindCardElement(root, panel_name, prefix, s_chips[i].suffix);
        if (!chip)
        {
            continue;
        }
        int key = (owner * CARD_KEY_STRIDE) + s_chips[i].value;
        chip->on_click = s_chips[i].on_click;
        chip->interaction_user_data = (void *)(intptr_t)key;
        if (chip->data.button.binding)
        {
            Binding_Destroy(&chip->data.button.binding);
        }
        Binding binding = {
            .source = { .kind = BIND_SRC_QUERY, .value_type = BIND_INT, .query = s_chips[i].query, .query_key = key},
        };
        chip->data.button.binding = Binding_Create(binding);
    }
}

// ============================================================================
// SUN card
// ============================================================================

// Sun field numbers (the field half of a packed key).
enum
{
    SUN_FIELD_HEADING = 0, // direction toward the sun, shown in degrees (stored in radians)
    SUN_FIELD_ELEVATION,   // height above the horizon, shown in degrees 0 .. 90 (stored in radians)
    SUN_FIELD_STRENGTH,    // 0 .. 1
    SUN_FIELD_AMBIENT,     // 0 .. 1
};

// The sun on the target of a key's owner (a world), or NULL.
static SunComponent *KeySun(int key)
{
    EntityId target = OwnerTarget(KeyOwner(key));
    return target != INVALID_ENTITY_ID ? EntityRegistry_GetSun(target) : NULL;
}

// DYNAMIC read for one sun field. BIND_NONE when the target has no sun.
static BindingValue QuerySunField(int key)
{
    const SunComponent *sun = KeySun(key);
    if (!sun)
    {
        return (BindingValue){ .type = BIND_NONE };
    }
    switch (KeyField(key))
    {
    case SUN_FIELD_HEADING: return (BindingValue){ .type = BIND_FLOAT, .as.f = sun->heading * DEGREES_PER_RADIAN };
    case SUN_FIELD_ELEVATION: return (BindingValue){ .type = BIND_FLOAT, .as.f = sun->elevation * DEGREES_PER_RADIAN };
    case SUN_FIELD_STRENGTH: return (BindingValue){ .type = BIND_FLOAT, .as.f = sun->strength };
    case SUN_FIELD_AMBIENT: return (BindingValue){ .type = BIND_FLOAT, .as.f = sun->ambient };
    default: return (BindingValue){ .type = BIND_NONE };
    }
}

// DYNAMIC write for one sun field. Rejects (false, the field reverts) a non-finite number, a strength / ambient outside
// 0 .. 1 or an elevation outside 0 .. 90 degrees. The heading and elevation are entered in degrees and stored in radians.
static bool WriteSunField(int key, BindingValue value)
{
    SunComponent *sun = KeySun(key);
    if (!sun || value.type != BIND_FLOAT || !isfinite(value.as.f))
    {
        return false;
    }
    float v = value.as.f;
    switch (KeyField(key))
    {
    case SUN_FIELD_HEADING: sun->heading = v / DEGREES_PER_RADIAN; return true;
    case SUN_FIELD_ELEVATION:
    {
        if (v < 0.0f || v > 90.0f) return false;
        // Clamp the radians so rounding at 90 degrees cannot leave a hair over pi / 2 (which the sun's range check rejects).
        float radians = v / DEGREES_PER_RADIAN;
        sun->elevation = radians > LIGHT_ELEVATION_MAX ? LIGHT_ELEVATION_MAX : radians;
        return true;
    }
    case SUN_FIELD_STRENGTH: if (v < 0.0f || v > 1.0f) return false; sun->strength = v; return true;
    case SUN_FIELD_AMBIENT: if (v < 0.0f || v > 1.0f) return false; sun->ambient = v; return true;
    default: return false;
    }
}

void ComponentCards_BindSun(UIElement *root, const char *panel_name, const char *prefix, int owner,
                            UIElement *out_fields[COMPONENT_CARD_SUN_FIELDS])
{
    static const struct
    {
        const char *suffix;
        int field;
        int precision;
    } s_fields[COMPONENT_CARD_SUN_FIELDS] = {
        {"heading", SUN_FIELD_HEADING, 1}, {"elevation", SUN_FIELD_ELEVATION, 1},
        {"strength", SUN_FIELD_STRENGTH, 2}, {"ambient", SUN_FIELD_AMBIENT, 2},
    };
    for (int i = 0; i < COMPONENT_CARD_SUN_FIELDS; i++)
    {
        UIElement *field = FindCardElement(root, panel_name, prefix, s_fields[i].suffix);
        BindTextboxDynamic(field, BIND_FLOAT, s_fields[i].precision, QuerySunField, WriteSunField,
                           (owner * CARD_KEY_STRIDE) + s_fields[i].field);
        out_fields[i] = field;
    }
}

// ============================================================================
// AMBIENCE card
// ============================================================================

enum
{
    AMBIENCE_FIELD_DARKNESS = 0, // 0 .. 1
    AMBIENCE_FIELD_COLOUR,       // colour text
};

// The ambience on the target of a key's owner, or NULL.
static AmbienceComponent *KeyAmbience(int key)
{
    EntityId target = OwnerTarget(KeyOwner(key));
    return target != INVALID_ENTITY_ID ? EntityRegistry_GetAmbience(target) : NULL;
}

// DYNAMIC read for one ambience field. BIND_NONE when the target has no ambience.
static BindingValue QueryAmbienceField(int key)
{
    const AmbienceComponent *ambience = KeyAmbience(key);
    if (!ambience)
    {
        return (BindingValue){ .type = BIND_NONE };
    }
    if (KeyField(key) == AMBIENCE_FIELD_DARKNESS)
    {
        return (BindingValue){ .type = BIND_FLOAT, .as.f = ambience->darkness };
    }
    char *text = s_ambience_colour_text[KeyOwner(key)];
    Colour_FormatText(ambience->colour, text, sizeof s_ambience_colour_text[0]);
    return (BindingValue){ .type = BIND_STRING, .as.s = text };
}

// DYNAMIC write for one ambience field: darkness 0 .. 1, or colour text (#RRGGBB, #RRGGBBAA or a palette name).
static bool WriteAmbienceField(int key, BindingValue value)
{
    AmbienceComponent *ambience = KeyAmbience(key);
    if (!ambience)
    {
        return false;
    }
    if (KeyField(key) == AMBIENCE_FIELD_DARKNESS)
    {
        if (value.type != BIND_FLOAT || !isfinite(value.as.f) || value.as.f < 0.0f || value.as.f > 1.0f)
        {
            return false;
        }
        ambience->darkness = value.as.f;
        return true;
    }
    ColourRgba parsed;
    if (value.type != BIND_STRING || !Colour_ParseText(value.as.s, &parsed))
    {
        return false;
    }
    ambience->colour = parsed;
    return true;
}

void ComponentCards_BindAmbience(UIElement *root, const char *panel_name, const char *prefix, int owner,
                                 UIElement *out_fields[COMPONENT_CARD_AMBIENCE_FIELDS])
{
    UIElement *darkness = FindCardElement(root, panel_name, prefix, "darkness");
    UIElement *colour = FindCardElement(root, panel_name, prefix, "colour");
    BindTextboxDynamic(darkness, BIND_FLOAT, 2, QueryAmbienceField, WriteAmbienceField,
                       (owner * CARD_KEY_STRIDE) + AMBIENCE_FIELD_DARKNESS);
    BindTextboxDynamic(colour, BIND_STRING, 0, QueryAmbienceField, WriteAmbienceField,
                       (owner * CARD_KEY_STRIDE) + AMBIENCE_FIELD_COLOUR);
    out_fields[0] = darkness;
    out_fields[1] = colour;
}
