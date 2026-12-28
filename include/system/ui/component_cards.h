/**********************************************************************************************
*
COMPONENT CARDS MODULE
*
The component cards shared by the Entity Manager (COMP view) and the World Manager (COMP view).
A card's field and chip bindings read and write the component on a TARGET id chosen by the panel
that owns the card: the selected entity for the Entity Manager, the shown world for the World
Manager. A panel registers its target getter once (ComponentCards_AddTarget) and passes the
returned owner when it binds its cards, so both panels run the same card code on different ids.
*
Also here: the default payload for an "add" (ComponentCards_BuildDefault) and the display name of
each component type, so the two panels' ADD buttons and headings can never drift apart.
*
**********************************************************************************************/
#ifndef COMPONENT_CARDS_H
#define COMPONENT_CARDS_H

#include <stdbool.h>
#include "entities/entity_components.h"
#include "entities/entity_id.h"
#include "ui/ui.h"

// Returns the id a panel's cards act on (INVALID_ENTITY_ID when there is none).
typedef EntityId (*ComponentCardTargetFn)(void);

// Most panels that may own cards at once.
#define COMPONENT_CARDS_MAX_OWNERS 4

// Register a panel's target getter. Returns its owner index (0 .. COMPONENT_CARDS_MAX_OWNERS - 1) to pass when binding,
// or -1 when there is no room. Registering the same getter again returns its existing owner.
int ComponentCards_AddTarget(ComponentCardTargetFn target);

// Build the payload a COMP ADD button attaches: the component's default values. False for a type that cannot be added
// with defaults (NONE, WORLD, RELATION).
bool ComponentCards_BuildDefault(EntityComponentType type, EntityComponent *out);

// The all-caps display name of a component type ("LIGHT", "AMBIENCE" ...).
const char *ComponentCards_TypeName(EntityComponentType type);

// The LIGHT card (a point or spot light): anchor chips "<prefix>base" / "middle" / "top" and the fields "<prefix>colour",
// "radius", "intensity", "height", "falloff", "cone_angle", "cone_softness", "heading", "pitch" (for example prefix "sm_light_"). Binds every one found under `root` (`panel_name`
// names the panel in miss logs) to the target of `owner`, and returns the four fields in out_fields, in that order
// (NULL where missing), so the panel can lock them or show its no-value text.
#define COMPONENT_CARD_LIGHT_FIELDS 9
void ComponentCards_BindLight(UIElement *root, const char *panel_name, const char *prefix, int owner,
                              UIElement *out_fields[COMPONENT_CARD_LIGHT_FIELDS]);

// The SUN card (a world's sun): fields "<prefix>heading", "elevation", "strength", "ambient" (for example prefix
// "wm_sun_"), bound like the LIGHT card; returns them in out_fields in that order.
#define COMPONENT_CARD_SUN_FIELDS 4
void ComponentCards_BindSun(UIElement *root, const char *panel_name, const char *prefix, int owner,
                            UIElement *out_fields[COMPONENT_CARD_SUN_FIELDS]);
// The AMBIENCE card: fields "<prefix>darkness" and "<prefix>colour" (for example "wm_ambience_"), bound like the LIGHT
// card; returns them in out_fields in that order.
#define COMPONENT_CARD_AMBIENCE_FIELDS 2
void ComponentCards_BindAmbience(UIElement *root, const char *panel_name, const char *prefix, int owner,
                                 UIElement *out_fields[COMPONENT_CARD_AMBIENCE_FIELDS]);

#endif // COMPONENT_CARDS_H
