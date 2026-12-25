#include "system/ui/state_manager_system.h"
#include "colour/colour.h" // Colour_ParseText / Colour_FormatText (LOOK and slot colour fields)
#include "system/ui/panel_shared.h"            // Flag families, header block, field lock, selection helpers
#include "system/ui/component_cards.h"         // Shared component cards (LIGHT), defaults and names
#include "system/ui/ui_icons.h"                // Fold marks on the COMP card headers
#include <string.h>
#include <stdint.h>                              // intptr_t (aim-mode chip user data)
#include <math.h>                                // isfinite (launcher field validation)
#include "system/command_system.h"
#include "system/ui/ui_loader.h"
#include "system/view_host_system.h"
#include "system/systems.h"
#include "system/ui_system.h"
#include "system/utility_system.h"
#include "system/viewport_system.h"
#include "ui/ui_constructors.h"
#include "ui/ui_input.h"                         // ResetUIInputState (drop focus when a body hides)
#include "physics/newtonoid.h"
#include "math/geometry.h"                       // MAX_SHAPE_VERTICES (GEOMETRY-view row-pool size)
#include "math/coordinate_space.h"
#include "world/universe.h"
#include "entities/entity_registry.h"
#include "entities/entity_components.h"
#include "entities/health.h"
#include "entities/damage.h"
#include "entities/projectile_component.h"
#include "entities/launcher.h"
#include "system/entities/ancestry.h"          // Ancestry_WalkUp / Ancestry_GetKind
#include "system/entities/relation_system.h"   // RelationSystem_GetRelation
#include "entities/entity_id.h"                 // EntityId_GetSlotIndex / INVALID_ENTITY_ID
#include "world/target_resolver.h"              // TargetRef (primary selection payload)
#include "ui/binding.h"                          // BindingValue / BIND_STRING
#include <stdio.h>                               // snprintf for the read-only label text
#include "system/ui/body3d_fields.h"           // The 3D Body card (sm.body.*)
#include "system/ui/collider2d_fields.h"       // The SHAPE view's 2D Collider pieces card (sm.piece2d.*)
#include "system/ui/mesh_fields.h"             // The COMP MESH card (sm.mesh.*)
#include "system/ui/matter_fields.h"           // The COMP MATTER card (sm.matter.*), CONVERT / BAKE
#include "system/ui/prefab_fields.h"           // The Prefab card (sm.prefab.*), SAVE AS PREFAB
#include "world/world3d.h"                      // World3d_BodyOfId (the header of a 3D body)

// Writable fields of the 3D Body card (state_manager.xml, sm.body.*): size, position, turn, velocity, spin, mass,
// restitution, friction, fill, line, emissive, gravity scale and line width; then the COMP MESH card's path, scale,
// offset, tint, clip and speed (a body-only component, sm.mesh.*), and the SHAPE view's piece size, offset and turn,
// locked with them.
#define STATE_MANAGER_BODY3D_FIELD_COUNT 22

// The PHYS view's cards: the 2D Physics and Transform cards, and the 3D Body card shown in their place for a 3D body.
static UIElement *s_sm_physics_card = NULL;
static UIElement *s_sm_transform_card = NULL;
static UIElement *s_sm_body3d_card = NULL;
static UIElement *s_sm_look_card = NULL; // COMP view's LOOK card (a 3D body's look is on its PHYS card)
// The COLLIDER view's Pieces card (3D bodies only), its piece chips (shown up to the body's piece count) and its FIT
// PIECES TO MESH button (shown only with a render mesh).
static UIElement *s_sm_pieces_card = NULL;
// One chip per hand-editable piece (the markup has BODY3D_MAX_EDIT_PIECES); a matter body's further pieces get none.
static UIElement *s_sm_piece_chips[BODY3D_MAX_EDIT_PIECES] = {NULL};
static UIElement *s_sm_piece_fit_mesh_button = NULL;
// The COLLIDER view's Corners card (a convex chosen piece) and its corner rows (shown up to the piece's corner count), and
// the Piece corners card (a box or hull piece's footprint, a 2D POLYGON piece's corners), hidden without corners.
static UIElement *s_sm_corners_card = NULL;
static UIElement *s_sm_corner_rows[BODY3D_MAX_CONVEX_POINTS] = {NULL};
static UIElement *s_sm_vertices_card = NULL;
// The LOOK view's Surface and Vertices cards (a 2D entity's outline; hidden for a 3D body).
static UIElement *s_sm_geo_summary_card = NULL;
static UIElement *s_sm_look_vertices_card = NULL;
// The COLLIDER view's Collider pieces card (2D entities only), its piece chips (shown up to the entity's piece count) and
// its Size, Offset and Turn fields (locked with the other fields).
static UIElement *s_sm_pieces2d_card = NULL;
static UIElement *s_sm_piece2d_chips[MAX_COLLIDER_PIECES] = {NULL};
static UIElement *s_sm_piece2d_fields[3] = {NULL};

// ============================================================================
// Module State
// ============================================================================

static ViewHostSystem *state_manager_panel = NULL;

static bool state_manager_refresh_dirty = true;

// Selection-driven layout state (see "Selection-driven layout" below).
#define SM_SHOWN_UNKNOWN (-2)                // No layout applied yet.
// The inputs that decide the layout (tabs, field lock, DELETE label). The layout is re-applied only
// when this changes, as the World Manager does with its own signature.
typedef struct StateManagerLayoutSignature
{
    int entity_count;      // Entities in the selection set
    EntityId primary;      // Primary entity id (INVALID_ENTITY_ID when none): names the DELETE label
    bool has_target;       // A live primary entity exists (a stale ref counts as none)
} StateManagerLayoutSignature;
static StateManagerLayoutSignature s_sm_layout_signature;
static bool s_sm_layout_signature_valid = false; // False until the first layout has been applied.
static ViewSelector *s_sm_selector = NULL;   // The entity tab selector (NULL if allocation failed).
static int s_sm_entity_tab = 0;              // Entity tab remembered across empty selections.
static int s_sm_shown_view = SM_SHOWN_UNKNOWN; // View currently shown.
static bool s_sm_fields_locked = false;      // Cached lock state, so types only change on a flip.

// COMP action button widths: Buttons cannot hug their caption, so the REMOVE / ADD widths are the
// shared UI_ACTION_*_WIDTH_PX constants (markup uses size="action-remove" / "action-add" for the
// same values) and are written on a state flip; the header's toggle simply fills the rest of the
// inline row, so no panel width appears here.

// Which caption/colour an action button currently shows (cached so it is only rewritten on a flip).
enum
{
    SM_ACTION_UNSET = 0,
    SM_ACTION_ADD,
    SM_ACTION_REMOVE,
};

// A COMP header's action button together with the toggle Button to its left. The action button is
// resized and recoloured when its state flips.
typedef struct StateManagerActionPair
{
    UIElement *lead;     // toggle Button (expand / collapse caption)
    UIElement *button;   // ADD / REMOVE action Button
    int state;           // SM_ACTION_* currently displayed
} StateManagerActionPair;

// One attachable component type in the COMP view. Every type has an ATTACHED card and an
// AVAILABLE card in the markup; exactly one of the two is shown (see RefreshComponentsView).
typedef struct StateManagerComponentSection
{
    EntityComponentType type;
    UIElement *section;             // comp_sec_<type>: the ATTACHED card
    UIElement *body;                // comp_body_<type>: the TextFields; NULL for types without fields
    UIElement *note;                // comp_note_<type>: "values: primary only"; NULL without a body
    UIElement *avail_row;           // comp_avail_<type>: the AVAILABLE card
    StateManagerActionPair header;  // comp_tgl_<type> + comp_btn_<type>
    UIElement *avail_button;        // comp_avail_btn_<type>: the Available card's ADD button
    bool expanded;                  // panel-local and per component TYPE (kept across selections)
    bool body_was_shown;            // edge detect so a hiding body can drop input focus
} StateManagerComponentSection;

// Number of attachable component types listed in the COMP view.
#define SM_COMP_SECTION_COUNT 13

// Fixed GEOMETRY-view vertex-row slot count. One row per potential surface vector, so a selection
// with more than this many vertices is capped (rows beyond the pool are not shown); matches the
// MAX_SHAPE_VERTICES vertex budget so no in-range vertex is dropped.
#define STATE_MANAGER_GEOMETRY_ROW_COUNT MAX_SHAPE_VERTICES
// COLLIDER-view corner rows [0, this) may be enabled; rows at or beyond it are known to be disabled, so
// the per-frame refresh only disables rows that were shown last frame. The pool size means "unknown"
// (a freshly built panel), which disables every unused row once. The LOOK view's rows keep their own count.
static int s_sm_geometry_rows_enabled = STATE_MANAGER_GEOMETRY_ROW_COUNT;
static int s_sm_look_rows_enabled = STATE_MANAGER_GEOMETRY_ROW_COUNT;

// Fixed number of pre-declared ancestry line slots (see the Ancestry View State section below).
#define STATE_MANAGER_ANCESTRY_LINE_COUNT 6
// UIElement and String64 references owned by the State Manager panel.

typedef struct StateManagerUI
{
    // COMP view: one entry per attachable type in fixed order (PORTAL, ROTOR, GEAR, HEALTH, DAMAGE, PROJECTILE, LAUNCHER), plus
    // the empty-state lines of the two halves. The refresh shows/hides these elements.
    StateManagerComponentSection comp_sections[SM_COMP_SECTION_COUNT];
    UIElement *comp_attached_empty; // "none attached" line in the Attached half
    UIElement *comp_avail_empty;    // "all attached" line in the Available half

    // Header (selection-driven title / sub-line and multi-select tint) and view-switching state.
    PanelHeader header;             // entity_header container + title + sub-line
    UIElement *delete_button;       // sm_delete (label reflects the selection)
    UIElement *prefab_card;         // prefab_card (shown with a target, like DELETE)
    UIElement *prefab_save_button;  // sm_prefab_save
    // Physics readouts
    UIElement *mass_tbox;
    UIElement *restitution_tbox;
    UIElement *friction_tbox;
    UIElement *pos_c_tbox;
    UIElement *vel_tbox;
    UIElement *accel_tbox;
    UIElement *moment_tbox;
    UIElement *angular_velocity_tbox;
    UIElement *gravity_scale_tbox;      // How strongly gravity pulls the body (1 = normal)
    UIElement *angular_acceleration_tbox;

    // Geometry readouts
    UIElement *pos_tl_tbox;
    UIElement *geometry_center_tbox;
    UIElement *rotation_tbox;
    UIElement *basis_u_tbox;
    UIElement *basis_v_tbox;

    // Health readouts (HEALTH body), the damage readout (DAMAGE body) and the projectile readouts
    // (PROJECTILE body) of the COMP view
    UIElement *health_tbox;
    UIElement *max_health_tbox;
    UIElement *damage_tbox;
    UIElement *projectile_owner_tbox;   // Read-only owner id
    UIElement *projectile_pierce_tbox;  // Editable pierce count
    UIElement *projectile_lifetime_tbox; // Read-only remaining lifetime (s)
    UIElement *projectile_template_tbox; // Read-only name of the template the projectile was fired from

    // Launcher fields (LAUNCHER body of the COMP view); all binding-owned (dynamic query/write)
    UIElement *launcher_angle_tbox;     // Aim angle offset (rad)
    UIElement *launcher_muzzle_tbox;    // Muzzle distance (0 = automatic)
    UIElement *launcher_cooldown_tbox;  // Cooldown (s)
    UIElement *launcher_recoil_tbox;    // Recoil factor [0, 1]
    UIElement *launcher_energy_tbox;    // Muzzle energy (J, > 0)
    UIElement *launcher_speed_tbox;     // Muzzle speed sqrt(2E / m) (read-only, derived)
    UIElement *launcher_template_tbox;  // Projectile template index
    UIElement *launcher_template_name_tbox; // Read-only name of the selected template
    UIElement *launcher_target_tbox;    // Target entity id (shown only in TARGET mode)
    UIElement *launcher_elevation_tbox; // Launch elevation above the ground (degrees; 0 = flat)

    // Sprite fields (SPRITE body of the COMP view); binding-owned (dynamic query/write)
    UIElement *sprite_size_tbox;        // Sprite size in world units (width, height)
    UIElement *sprite_offset_tbox;      // Offset of the sprite from the anchor (world units)
    UIElement *sprite_texture_tbox;     // Texture path ("" = no texture: the polygon keeps drawing)

    // Material section (MATERIAL body of the COMP view): one card per slot, shown while the material has that slot
    UIElement *material_slot[MATERIAL_MAX_SLOTS];            // sm_mat_slot<i>: the slot's card
    UIElement *material_texture_tbox[MATERIAL_MAX_SLOTS];    // Texture path
    UIElement *material_tile_size_tbox[MATERIAL_MAX_SLOTS];  // Tile size
    UIElement *material_walls_tbox[MATERIAL_MAX_SLOTS];      // Specific walls ("0, 2-3")
    UIElement *material_colour_tbox[MATERIAL_MAX_SLOTS];     // Flat colour of an untextured slot (empty = none)
    UIElement *material_tint_tbox[MATERIAL_MAX_SLOTS];       // Texture tint
    UIElement *look_fill_tbox;                               // LOOK: the entity's base fill colour
    UIElement *look_line_tbox;                               // LOOK: the entity's base outline colour
    UIElement *look_line_width_tbox;                         // LOOK: the entity's outline width (pixels)
    UIElement *look_emissive_tbox;                           // LOOK: the entity's emissive brightness
    UIElement *material_add_button;                          // + ADD SLOT

    // Extrusion field (EXTRUSION body of the COMP view); binding-owned (dynamic query/write)
    UIElement *extrusion_height_tbox;   // Visual height of the footprint (world units, > 0)
    UIElement *extrusion_top_scale_tbox; // TAPER: top size relative to the footprint (0 .. 1)
    UIElement *extrusion_segments_tbox;  // DOME / SPHERE: bands of faces

    // Light fields (LIGHT body of the COMP view); binding-owned (dynamic query/write)
    UIElement *light_fields[COMPONENT_CARD_LIGHT_FIELDS]; // The shared LIGHT card's fields (ComponentCards_BindLight)

    // The 3D Body card's writable fields (binding-owned, sm.body.*), kept only to lock them with the other value fields
    UIElement *body_fields[STATE_MANAGER_BODY3D_FIELD_COUNT];

    // Component readouts (portal fields live in the PORTAL body; the relation line is in the TREE view)
    UIElement *comp_portal_cooldown_tbox;   // Editable; binding-owned, no String64
    UIElement *comp_portal_target_tbox;   // Portal Dest. field (editable; binding-owned, no String64)
    UIElement *comp_portal_entrant_roles_tbox;
    String64 *comp_portal_entrant_roles_str;
    UIElement *comp_relation_type_tbox;
    String64 *comp_relation_type_str;

    // LOOK view: the outline's vertex-count readout + fixed readonly vertex-row pool (look_vertexN).
    UIElement *geo_vertex_count_tbox;
    UIElement *look_vertex_tbox[STATE_MANAGER_GEOMETRY_ROW_COUNT];
    // COLLIDER view: the chosen piece's corner-row pool (the markup's geo_vertexN rows in the Piece corners card).
    UIElement *geo_vertex_tbox[STATE_MANAGER_GEOMETRY_ROW_COUNT];
    // ANCESTRY view: fixed line slots, disabled beyond the chain length so they take no space.
    UIElement *ancestry_line_tbox[STATE_MANAGER_ANCESTRY_LINE_COUNT];
} StateManagerUI;

static StateManagerUI s_sm_ui = {0};

// All entity flag definitions and their bound controls stay together as module state. (World and
// cell flags live in the World Manager; the family machinery is shared via panel_shared.)
typedef struct StateManagerFlags
{
    FlagButton entity_role[5];
    FlagButton entity_capability[4];
    FlagButton entity_constraint[3];
    FlagButton entity_status[4];
    FlagButton collision_role_mask[5];
} StateManagerFlags;

static StateManagerFlags s_sm_flags = {
    .entity_role = {
        {"sm_role_wall", ENTITY_ROLE_WALL, NULL},
        {"sm_role_newtonoid", ENTITY_ROLE_NEWTONOID, NULL},
        {"sm_role_projectile", ENTITY_ROLE_PROJECTILE, NULL},
        {"sm_role_effect", ENTITY_ROLE_EFFECT, NULL},
        {"sm_role_camera", ENTITY_ROLE_CAMERA, NULL},
    },
    .entity_capability = {
        {"sm_cap_damageable", ENTITY_CAPABILITY_DAMAGEABLE, NULL},
        {"sm_cap_velocity", ENTITY_CAPABILITY_VELOCITY_ALIGNED, NULL},
        {"sm_cap_affect_owner", ENTITY_CAPABILITY_AFFECT_OWNER, NULL},
        {"sm_cap_sensor", ENTITY_CAPABILITY_SENSOR, NULL},
    },
    .entity_constraint = {
        {"sm_con_pinned", ENTITY_CONSTRAINT_PINNED, NULL},
        {"sm_con_no_contact_response", ENTITY_CONSTRAINT_NO_CONTACT_RESPONSE, NULL},
        {"sm_con_static", ENTITY_CONSTRAINT_STATIC, NULL},
    },
    .entity_status = {
        {"sm_status_alive", ENTITY_STATUS_FLAG_ALIVE, NULL},
        {"sm_status_sleeping", ENTITY_STATUS_FLAG_SLEEPING, NULL},
        {"sm_status_visible", ENTITY_STATUS_FLAG_VISIBLE, NULL},
        {"sm_status_selectable", ENTITY_STATUS_FLAG_SELECTABLE, NULL},
    },
    .collision_role_mask = {
        {"sm_coll_wall", ENTITY_ROLE_WALL, NULL},
        {"sm_coll_newtonoid", ENTITY_ROLE_NEWTONOID, NULL},
        {"sm_coll_projectile", ENTITY_ROLE_PROJECTILE, NULL},
        {"sm_coll_effect", ENTITY_ROLE_EFFECT, NULL},
        {"sm_coll_camera", ENTITY_ROLE_CAMERA, NULL},
    },
};
// ============================================================================
// Ancestry View State (module-owned, read-only)
// ============================================================================
// Fixed number of pre-declared ancestry line slots. Six generations comfortably covers
// selected entity -> parent entities -> owning world -> universe root world for the current
// depth model; any line beyond the actual chain length renders blank.

// Panel-owned backing buffers for the ancestry view's read-only BIND_STRING labels. The binding
// core copies value.as.s into each textbox's own text buffer during the per-frame refresh, but
// the returned pointer must stay valid for the duration of that call, so storage is module-owned
// (never a stack local). One buffer per line slot, plus the header and relation summaries.
static char state_manager_ancestry_line_text[STATE_MANAGER_ANCESTRY_LINE_COUNT][96]; // One per ancestry line.
static char state_manager_ancestry_selected_text[96];                               // Header naming the rooted node.
static char state_manager_ancestry_relation_text[128];                              // Direct-relation summary.

/**
 * Resolve the EntityId the ancestry walk should root on, from the primary ENTITY of the current
 * selection. Selection is read fresh every call (never cached) so the view always reflects the
 * live set. With no entity selected there is no frame-bearing node, so INVALID_ENTITY_ID is
 * returned (callers render the neutral "No selection" state). This is the single source of truth
 * the ancestry shims share, so selection resolution is not duplicated across them.
 */
static EntityId StateManager_AncestryRootId(void)
{
    TargetRef ref;
    if (!PanelShared_PrimaryOfKind(TARGET_KIND_ENTITY, &ref))
    {
        return INVALID_ENTITY_ID;
    }
    return ref.as.entity;
}
/**
 * Query shim for one ancestry line slot (line_key = 0..STATE_MANAGER_ANCESTRY_LINE_COUNT-1).
 * Rooted fresh each frame via StateManager_AncestryRootId, it walks up to the root world into a
 * small stack buffer and formats the requested generation as "<KIND> #<slot>". Slots beyond the
 * actual chain length (or when nothing is selected) render blank: the buffer is set to an empty
 * string and returned as BIND_STRING "" rather than BIND_NONE, because BIND_NONE leaves the
 * textbox's last-good text untouched (stale) instead of clearing it.
 */
static BindingValue StateManager_QueryAncestryLine(int line_key)
{
    // Clamp defensively; the resolver already bounds the key, but keep the array access safe.
    if (line_key < 0 || line_key >= STATE_MANAGER_ANCESTRY_LINE_COUNT)
    {
        return (BindingValue){ .type = BIND_STRING, .as.s = "" };
    }

    char *buf = state_manager_ancestry_line_text[line_key];
    buf[0] = '\0'; // Default to blank so an unused slot always clears.

    EntityId root = StateManager_AncestryRootId();
    if (root == INVALID_ENTITY_ID)
    {
        // Nothing frame-bearing is selected: this slot stays blank.
        return (BindingValue){ .type = BIND_STRING, .as.s = buf };
    }

    // Walk the chain fresh every frame. max_generations is a HOP count, so slots-1 hops yields up
    // to STATE_MANAGER_ANCESTRY_LINE_COUNT ids (start first), matching the slot capacity.
    EntityId chain[STATE_MANAGER_ANCESTRY_LINE_COUNT];
    int count = Ancestry_WalkUp(root, STATE_MANAGER_ANCESTRY_LINE_COUNT - 1, chain,
                                STATE_MANAGER_ANCESTRY_LINE_COUNT);

    if (line_key >= count)
    {
        // Beyond the chain length: leave the slot blank.
        return (BindingValue){ .type = BIND_STRING, .as.s = buf };
    }

    // Classify and format this generation's node. A node should not be invalid mid-chain, but
    // label it honestly if the registry no longer resolves it.
    AncestryNodeKind kind = Ancestry_GetKind(chain[line_key]);
    const char *label = (kind == ANCESTRY_KIND_WORLD)  ? "WORLD"
                      : (kind == ANCESTRY_KIND_ENTITY) ? "ENTITY"
                                                       : "INVALID";
    snprintf(buf, sizeof(state_manager_ancestry_line_text[line_key]), "%s #%u",
             label, EntityId_GetSlotIndex(chain[line_key]));

    return (BindingValue){ .type = BIND_STRING, .as.s = buf };
}

/**
 * Query shim for the ancestry header line. Names the rooted (primary-selected) node, or shows
 * the neutral "No selection" state when nothing frame-bearing is selected. Resolved fresh each
 * frame; returns BIND_STRING pointing at the panel-owned header buffer.
 */
static BindingValue StateManager_QueryAncestrySelected(int key)
{
    (void)key; // Single header source; key is unused.

    EntityId root = StateManager_AncestryRootId();
    if (root == INVALID_ENTITY_ID)
    {
        // Neutral empty state.
        snprintf(state_manager_ancestry_selected_text, sizeof(state_manager_ancestry_selected_text),
                 "Selected: %s", UI_NO_VALUE_TEXT);
        return (BindingValue){ .type = BIND_STRING, .as.s = state_manager_ancestry_selected_text };
    }

    AncestryNodeKind kind = Ancestry_GetKind(root);
    const char *label = (kind == ANCESTRY_KIND_WORLD)  ? "WORLD"
                      : (kind == ANCESTRY_KIND_ENTITY) ? "ENTITY"
                                                       : "INVALID";
    snprintf(state_manager_ancestry_selected_text, sizeof(state_manager_ancestry_selected_text),
             "Selected: %s #%u", label, EntityId_GetSlotIndex(root));

    return (BindingValue){ .type = BIND_STRING, .as.s = state_manager_ancestry_selected_text };
}

/**
 * Query shim for the direct-relation summary line. Reads the rooted node's relation fresh each
 * frame (never caching the RelationComponent* across frames): "Relation: -" when nothing is
 * selected, "Relation: none" when the node has no relation, otherwise
 * "Relation: <type> -> #<target slot>" with an " (inactive)" suffix when the relation is dormant.
 * Returns BIND_STRING pointing at the panel-owned relation buffer.
 */
static BindingValue StateManager_QueryAncestryRelation(int key)
{
    (void)key; // Single relation source; key is unused.

    EntityId root = StateManager_AncestryRootId();
    if (root == INVALID_ENTITY_ID)
    {
        // Neutral empty state (nothing selected).
        snprintf(state_manager_ancestry_relation_text, sizeof(state_manager_ancestry_relation_text),
                 "Relation: %s", UI_NO_VALUE_TEXT);
        return (BindingValue){ .type = BIND_STRING, .as.s = state_manager_ancestry_relation_text };
    }

    RelationComponent *rel = RelationSystem_GetRelation(root);
    if (!rel)
    {
        // Node exists but carries no relation.
        snprintf(state_manager_ancestry_relation_text, sizeof(state_manager_ancestry_relation_text),
                 "Relation: none");
        return (BindingValue){ .type = BIND_STRING, .as.s = state_manager_ancestry_relation_text };
    }

    // Describe the relation by type and target slot; flag an inactive relation for honesty.
    snprintf(state_manager_ancestry_relation_text, sizeof(state_manager_ancestry_relation_text),
             "Relation: %s -> #%u%s", RelationType_ToString(rel->type),
             EntityId_GetSlotIndex(rel->target_entity), rel->is_active ? "" : " (inactive)");

    return (BindingValue){ .type = BIND_STRING, .as.s = state_manager_ancestry_relation_text };
}

// ============================================================================
// UI Loader Resolvers (Application-Specific)
// ============================================================================

// Resolve a state-manager view-type string to its ViewType code. The application owns the
// enum names so the loader stays domain-free. An Unrecognised string reports failure and defaults to the first view.
static ViewType StateManager_ResolveViewType(const char *type_string, bool *resolved,
                                             UILoaderContext *ctx)
{
    (void)ctx; // Currently unused; provided for future application-specific context.

#define SM_VIEW_ENTRY(name) {#name, name}
    static const struct { const char *name; ViewType type; } views[] = {
        SM_VIEW_ENTRY(STATE_MANAGER_PHYSICS_VIEW),
        SM_VIEW_ENTRY(STATE_MANAGER_ATTRIBUTES_VIEW),
        SM_VIEW_ENTRY(STATE_MANAGER_ANCESTRY_VIEW),
        SM_VIEW_ENTRY(STATE_MANAGER_COMPONENTS_VIEW),
        SM_VIEW_ENTRY(STATE_MANAGER_GEOMETRY_VIEW),
        SM_VIEW_ENTRY(STATE_MANAGER_COLLIDER_VIEW),
    };
#undef SM_VIEW_ENTRY

    for (size_t i = 0; i < ARRAY_COUNT(views); i++)
    {
        if (type_string && !strcmp(type_string, views[i].name))
        {
            if (resolved)
            {
                *resolved = true;
            }
            return views[i].type;
        }
    }

    // Unrecognised: report failure and default to the first state-manager view.
    if (resolved)
    {
        *resolved = false;
    }
    return STATE_MANAGER_PHYSICS_VIEW;
}

// Resolve action strings to command codes (adapter for CommandSystem_ResolveString).
// Supplied to the loader to future-proof a declarative command button; no button uses it (DELETE is wired in C - see StateManager_RegisterElements).
static int StateManager_ResolveCommand(const char *cmd_string, UILoaderContext *ctx)
{
    (void)ctx; // Currently unused; provided for future application-specific context.
    return CommandSystem_ResolveString(cmd_string);
}

// Defined below with the other bulk-edit queries; forward-declared for the binding resolver.
static BindingValue StateManager_QueryHeader(int key);

// The LOOK and COLLIDER tabs' read-only source lines for the selection's primary (key 0: what it is DRAWN as; key 1:
// where its COLLIDER comes from), so it is always plain which of the two a view or an edit concerns.
//   Look: a sprite; a 3D body's mesh, matter cells or its collider pieces (it has no other look); a 2D entity's outline
//   (raised by an extrusion).
//   Collider: a 2D entity's pieces fitted to its outline (they follow it) or custom (edited); a 3D body's pieces from
//   its matter cells, fitted to its mesh (every piece follows a mesh segment), custom over a mesh, or its only shape.
static BindingValue StateManager_QuerySource(int key)
{
    const Body3d *body = Body3dFields_SelectedBody();
    const Newtonoid2d *entity = body ? NULL : Collider2dFields_SelectedEntity();
    const EntityId id = body ? body->id : (entity ? entity->id : INVALID_ENTITY_ID);
    const char *text = "-";
    if (id == INVALID_ENTITY_ID && !body)
    {
        return (BindingValue){.type = BIND_STRING, .as.s = text};
    }
    const SpriteComponent *sprite = (id != INVALID_ENTITY_ID) ? EntityRegistry_GetSprite(id) : NULL;
    const bool matter = id != INVALID_ENTITY_ID && EntityRegistry_GetMatter(id) != NULL;
    const MeshComponent *mesh = (body && id != INVALID_ENTITY_ID) ? EntityRegistry_GetMesh(id) : NULL;
    const bool meshed = MeshComponent_HasMesh(mesh);
    if (key == 0)
    {
        text = SpriteComponent_HasTexture(sprite) ? "Sprite"
               : matter                           ? "Matter cells"
               : meshed                           ? "Mesh"
               : body                             ? "Collider pieces"
               : EntityRegistry_GetExtrusion(id)  ? "Outline (extruded)"
                                                  : "Outline";
    }
    else if (body)
    {
        bool fitted = meshed;
        for (int p = 0; fitted && p < body->piece_count; p++)
        {
            fitted = body->pieces[p].follows_segment;
        }
        text = matter ? "From matter cells" : fitted ? "Fitted to mesh" : meshed ? "Custom" : "Pieces (also the look)";
    }
    else
    {
        text = EntityRegistry_GetMatter(id) ? "From matter cells"
               : entity->collider.custom    ? "Custom"
                                            : "Fitted to outline";
    }
    return (BindingValue){.type = BIND_STRING, .as.s = text};
}

// Resolve data bindings for the state-manager fields.
// STAGE 1: field values stay driven by the per-frame C refresh (RefreshPhysView etc.), so no
// field value is bound here yet. Returns UI_BIND_SRC_NONE for every name. Stage 2 fills this
// in (query + optional write) for entity.* / world.* / cell.* names.
static UIBinding StateManager_ResolveBinding(const char *binding_string, UILoaderContext *ctx)
{
    (void)ctx;

    if (!binding_string)
    {
        return (UIBinding){ .kind = UI_BIND_SRC_NONE };
    }

    // Ancestry view read-only labels: each maps to a BIND_STRING query source over the ancestry
    // shims. A header, a relation summary, and
    // six line slots keyed 0..5 by the trailing digit.
    if (!strcmp(binding_string, "ancestry.selected"))
    {
        return (UIBinding){
            .kind = UI_BIND_SRC_QUERY,
            .query = StateManager_QueryAncestrySelected,
            .query_key = 0,
            .value_type = BIND_STRING,
        };
    }
    if (!strcmp(binding_string, "ancestry.relation"))
    {
        return (UIBinding){
            .kind = UI_BIND_SRC_QUERY,
            .query = StateManager_QueryAncestryRelation,
            .query_key = 0,
            .value_type = BIND_STRING,
        };
    }
    if (!strncmp(binding_string, "ancestry.line", 13))
    {
        // Parse the trailing digit into a line slot index, keeping one shim for all six lines
        // (keyed by query_key). Only a single in-range digit resolves; anything else is unknown.
        const char *digits = binding_string + 13;
        if (digits[0] >= '0' && digits[0] <= '9' && digits[1] == '\0')
        {
            int line_key = digits[0] - '0';
            if (line_key >= 0 && line_key < STATE_MANAGER_ANCESTRY_LINE_COUNT)
            {
                return (UIBinding){
                    .kind = UI_BIND_SRC_QUERY,
                    .query = StateManager_QueryAncestryLine,
                    .query_key = line_key,
                    .value_type = BIND_STRING,
                };
            }
        }
        // Malformed ancestry.lineN name -> unresolved (loader warns).
        return (UIBinding){ .kind = UI_BIND_SRC_NONE };
    }

    // Entity Manager header: read-only title / sub-line chosen by the current selection.
    if (!strcmp(binding_string, "sm.header.title") || !strcmp(binding_string, "sm.header.sub"))
    {
        return (UIBinding){
            .kind = UI_BIND_SRC_QUERY,
            .query = StateManager_QueryHeader,
            .query_key = !strcmp(binding_string, "sm.header.sub") ? 1 : 0, // HEADER_KEY_SUB / _TITLE
            .value_type = BIND_STRING,
        };
    }

    // LOOK / COLLIDER tabs: what the selection is drawn as, and where its collider comes from (read-only lines).
    if (!strcmp(binding_string, "sm.look.source") || !strcmp(binding_string, "sm.collider.source"))
    {
        return (UIBinding){
            .kind = UI_BIND_SRC_QUERY,
            .query = StateManager_QuerySource,
            .query_key = !strcmp(binding_string, "sm.collider.source") ? 1 : 0,
            .value_type = BIND_STRING,
        };
    }

    // The 3D Body card (sm.body.*): the selected 3D body's fields (body3d_fields.c).
    if (!strncmp(binding_string, "sm.body.", 8))
    {
        return Body3dFields_ResolveBinding(binding_string);
    }
    // The SHAPE view's 2D Collider pieces card (sm.piece2d.*): the selected entity's chosen piece (collider2d_fields.c).
    if (!strncmp(binding_string, "sm.piece2d.", 11))
    {
        return Collider2dFields_ResolveBinding(binding_string);
    }
    // The COMP MESH card (sm.mesh.*): the selected 3D body's render mesh (mesh_fields.c).
    if (!strncmp(binding_string, "sm.mesh.", 8))
    {
        return MeshFields_ResolveBinding(binding_string);
    }
    // The COMP MATTER card (sm.matter.*): the selected 3D body's matter cells and substance (matter_fields.c).
    if (!strncmp(binding_string, "sm.matter.", 10))
    {
        return MatterFields_ResolveBinding(binding_string);
    }

    // The Prefab card (sm.prefab.*): the name typed for SAVE AS PREFAB (prefab_fields.c).
    if (!strncmp(binding_string, "sm.prefab.", 10))
    {
        return PrefabFields_ResolveBinding(binding_string);
    }
    // STAGE 1: all other field values stay driven by the per-frame C refresh (RefreshPhysView
    // etc.), so no field value is bound here yet.
    return (UIBinding){ .kind = UI_BIND_SRC_NONE };
}

// ============================================================================
// Refresh Invalidation
// ============================================================================

// Mark the State Manager for a refresh on its next draw.
void MarkStateManagerRefreshDirty(void)
{
    state_manager_refresh_dirty = true;
}

// Selection callback.
static void HandleSelectionChanged(EntityId selected_object_id,
                                   const Newtonoid2d *selected_object,
                                   const Cell *selected_cell,
                                   int selected_cell_index,
                                   void *user_data)
{
    (void)selected_object_id;
    (void)selected_object;
    (void)selected_cell;
    (void)selected_cell_index;
    (void)user_data;

    if (!state_manager_panel)
    {
        return;
    }

    // Selection transitions mark the state-manager UI dirty and defer refresh to draw.
    MarkStateManagerRefreshDirty();
}

// ============================================================================
// Selection helpers and dynamic portal bindings (selection policy lives here, not in the generic core)
// ============================================================================

// DYNAMIC bindings below share two selection helpers; the clear-when-none policy lives here, so
// the generic binding core never learns what "selected" means.

// The primary selected entity (the last ENTITY member of the SelectionSet), or NULL when no valid
// entity is selected. Re-resolved on every call so a stale ref is never dereferenced.
static Newtonoid2d *StateManager_SelectedObject(void)
{
    TargetRef ref;
    if (!PanelShared_PrimaryOfKind(TARGET_KIND_ENTITY, &ref))
    {
        return NULL;
    }
    Newtonoid2d *object = PanelShared_ResolveEntityRef(ref);
    return (object && object->id != INVALID_ENTITY_ID) ? object : NULL;
}

// The id of an ENTITY ref when it names a live 2D entity or a live 3D body (Universe_FindObject), else
// INVALID_ENTITY_ID. The COMP view works on ids (components are keyed by id), so it serves both kinds.
static EntityId StateManager_LiveEntityId(TargetRef ref)
{
    return (ref.kind == TARGET_KIND_ENTITY && Universe_FindObject(&G_Universe, ref.as.entity, NULL)) ? ref.as.entity
                                                                                                    : INVALID_ENTITY_ID;
}

// The id of the primary selected entity or 3D body (StateManager_LiveEntityId), or INVALID_ENTITY_ID.
static EntityId StateManager_SelectedId(void)
{
    TargetRef ref;
    return PanelShared_PrimaryOfKind(TARGET_KIND_ENTITY, &ref) ? StateManager_LiveEntityId(ref) : INVALID_ENTITY_ID;
}
// The selected object's attached portal, or NULL when there is no selection or no portal. The
// portal can go stale (selection changes, portal detaches), so it is re-resolved every call
// rather than address-bound.
static PortalComponent *StateManager_SelectedPortal(void)
{
    EntityId id = StateManager_SelectedId(); // A 2D entity or a 3D body
    return (id != INVALID_ENTITY_ID) ? EntityRegistry_GetPortal(id) : NULL;
}

// Portal field keys for the shared portal query/write pair below.
enum
{
    PORTAL_FIELD_COOLDOWN = 0,    // Configured cooldown_frames (NOT the live cooldown_frames_remaining counter).
    PORTAL_FIELD_DESTINATION = 1, // portal_destination_id
};

// DYNAMIC read for one INT field of the selected object's portal. Returns BIND_NONE when there
// is no selection or no portal.
static BindingValue StateManager_QueryPortalField(int key)
{
    PortalComponent *portal = StateManager_SelectedPortal();
    if (!portal)
    {
        return (BindingValue){ .type = BIND_NONE };
    }
    int field = (key == PORTAL_FIELD_DESTINATION) ? (int)portal->portal_destination_id
                                                  : portal->cooldown_frames;
    return (BindingValue){ .type = BIND_INT, .as.i = field };
}

// DYNAMIC write: store a committed INT into one field of the selected object's portal. Rejects
// (false, caller reverts) when there is no selection/portal, the value is the wrong type, or the
// value is negative (both fields must stay >= 0, per PortalComponent_IsValid). Only the configured
// cooldown_frames is written; the runtime cooldown_frames_remaining counter is owned by the portal
// system and left untouched.
static bool StateManager_WritePortalField(int key, BindingValue value)
{
    PortalComponent *portal = StateManager_SelectedPortal();
    if (!portal || value.type != BIND_INT || value.as.i < 0)
    {
        return false;
    }
    if (key == PORTAL_FIELD_DESTINATION)
    {
        portal->portal_destination_id = value.as.i;
    }
    else
    {
        portal->cooldown_frames = value.as.i;
    }
    return true;
}

// The selected object's attached launcher, or NULL when there is no selection or no launcher.
// Re-resolved every call: Launcher attach/remove invalidates the pointer.
static LauncherComponent *StateManager_SelectedLauncher(void)
{
    EntityId id = StateManager_SelectedId(); // A 2D entity or a 3D body
    return (id != INVALID_ENTITY_ID) ? EntityRegistry_GetLauncher(id) : NULL;
}

// Launcher field keys for the shared launcher query/write pair below.
enum
{
    LAUNCHER_FIELD_ANGLE = 0,    // aim_angle (rad)
    LAUNCHER_FIELD_MUZZLE = 1,   // muzzle_distance (0 = automatic)
    LAUNCHER_FIELD_COOLDOWN = 2, // configured cooldown (s), NOT the runtime cooldown_remaining
    LAUNCHER_FIELD_TEMPLATE = 3, // projectile_type
    LAUNCHER_FIELD_TARGET = 4,   // target_id
    LAUNCHER_FIELD_RECOIL = 5,   // recoil_factor [0, 1]
    LAUNCHER_FIELD_ENERGY = 6,   // muzzle_energy (J, > 0)
    LAUNCHER_FIELD_SPEED = 7,    // derived launch speed sqrt(2E / m) of the current template (read-only)
    LAUNCHER_FIELD_TEMPLATE_NAME = 8, // name of the current template (read-only text)
    LAUNCHER_FIELD_ELEVATION = 9, // elevation, shown in degrees (stored in radians), 0 .. LAUNCHER_MAX_ELEVATION
};

// DYNAMIC read for one field of the selected object's launcher. Returns BIND_NONE when there is no
// selection or no launcher.
static BindingValue StateManager_QueryLauncherField(int key)
{
    const LauncherComponent *launcher = StateManager_SelectedLauncher();
    if (!launcher)
    {
        return (BindingValue){ .type = BIND_NONE };
    }

    switch (key)
    {
    case LAUNCHER_FIELD_ANGLE:
        return (BindingValue){ .type = BIND_FLOAT, .as.f = launcher->aim_angle };
    case LAUNCHER_FIELD_MUZZLE:
        return (BindingValue){ .type = BIND_FLOAT, .as.f = launcher->muzzle_distance };
    case LAUNCHER_FIELD_COOLDOWN:
        return (BindingValue){ .type = BIND_FLOAT, .as.f = launcher->cooldown };
    case LAUNCHER_FIELD_RECOIL:
        return (BindingValue){ .type = BIND_FLOAT, .as.f = launcher->recoil_factor };
    case LAUNCHER_FIELD_ENERGY:
        return (BindingValue){ .type = BIND_FLOAT, .as.f = launcher->muzzle_energy };
    case LAUNCHER_FIELD_SPEED:
        // Derived every pull from the live energy and template, so editing either updates it at once.
        return (BindingValue){ .type = BIND_FLOAT,
                               .as.f = Projectile_LaunchSpeed(Projectile_GetDefinition(launcher->projectile_type),
                                                              launcher->muzzle_energy) };
    case LAUNCHER_FIELD_TEMPLATE:
        return (BindingValue){ .type = BIND_INT, .as.i = (int)launcher->projectile_type };
    case LAUNCHER_FIELD_TEMPLATE_NAME:
        // Non-owning pointer into the template table, which stays valid for the whole run.
        return (BindingValue){ .type = BIND_STRING, .as.s = Projectile_TemplateName(launcher->projectile_type) };
    case LAUNCHER_FIELD_TARGET:
        return (BindingValue){ .type = BIND_INT, .as.i = (int)launcher->target_id };
    case LAUNCHER_FIELD_ELEVATION:
        return (BindingValue){ .type = BIND_FLOAT, .as.f = launcher->elevation * (180.0f / 3.14159265358979f) };
    default:
        return (BindingValue){ .type = BIND_NONE };
    }
}

// DYNAMIC write: validate and store a committed value into one field of the selected object's
// launcher. Rejects (false, caller reverts) when there is no launcher, the value has the wrong type
// or is not finite, the muzzle or cooldown is negative, or the energy is not positive. The speed field is read-only
// (default case: reject). The template is clamped into the valid
// range and the recoil factor into [0, 1]. A negative target means "none". Lowering the cooldown also caps the live countdown so a
// shorter cooldown takes effect at once.
static bool StateManager_WriteLauncherField(int key, BindingValue value)
{
    LauncherComponent *launcher = StateManager_SelectedLauncher();
    if (!launcher)
    {
        return false;
    }

    switch (key)
    {
    case LAUNCHER_FIELD_ANGLE:
        if (value.type != BIND_FLOAT || !isfinite(value.as.f))
        {
            return false;
        }
        launcher->aim_angle = value.as.f;
        return true;
    case LAUNCHER_FIELD_MUZZLE:
        if (value.type != BIND_FLOAT || !isfinite(value.as.f) || value.as.f < 0.0f)
        {
            return false;
        }
        launcher->muzzle_distance = value.as.f;
        return true;
    case LAUNCHER_FIELD_COOLDOWN:
        if (value.type != BIND_FLOAT || !isfinite(value.as.f) || value.as.f < 0.0f)
        {
            return false;
        }
        launcher->cooldown = value.as.f;
        launcher->cooldown_remaining = fminf(launcher->cooldown_remaining, launcher->cooldown);
        return true;
    case LAUNCHER_FIELD_RECOIL:
        // Clamped into [0, 1]: a factor above 1 would create momentum. Non-finite input reverts.
        if (value.type != BIND_FLOAT || !isfinite(value.as.f))
        {
            return false;
        }
        launcher->recoil_factor = fminf(fmaxf(value.as.f, 0.0f), 1.0f);
        return true;
    case LAUNCHER_FIELD_ENERGY:
        // Launch speed is sqrt(2E / m), so zero, negative or non-finite energy has no valid speed: revert.
        if (value.type != BIND_FLOAT || !isfinite(value.as.f) || value.as.f <= 0.0f)
        {
            return false;
        }
        launcher->muzzle_energy = value.as.f;
        return true;
    case LAUNCHER_FIELD_TEMPLATE:
        if (value.type != BIND_INT)
        {
            return false;
        }
        int template_index = value.as.i;
        template_index = (template_index < 0) ? 0 : template_index;
        template_index = (template_index > Projectile_TemplateCount() - 1) ? Projectile_TemplateCount() - 1 : template_index;
        launcher->projectile_type = (ProjectileType)template_index;
        return true;
    case LAUNCHER_FIELD_TARGET:
        if (value.type != BIND_INT)
        {
            return false;
        }
        launcher->target_id = (value.as.i < 0) ? INVALID_ENTITY_ID : (EntityId)value.as.i;
        return true;
    case LAUNCHER_FIELD_ELEVATION:
    {
        // Entered in degrees and clamped into the valid range (0 = a flat shot); non-finite input reverts.
        if (value.type != BIND_FLOAT || !isfinite(value.as.f))
        {
            return false;
        }
        float elevation = value.as.f * (3.14159265358979f / 180.0f);
        launcher->elevation = fminf(fmaxf(elevation, 0.0f), LAUNCHER_MAX_ELEVATION);
        return true;
    }
    default:
        return false;
    }
}

// DYNAMIC read of the selected projectile's template name (key unused). Returns BIND_NONE when there is no
// selection or no projectile component. The string points into the template table (valid for the run).
static BindingValue StateManager_QueryProjectileTemplate(int key)
{
    (void)key;
    EntityId id = StateManager_SelectedId();
    const ProjectileComponent *projectile = (id != INVALID_ENTITY_ID) ? EntityRegistry_GetProjectile(id) : NULL;
    if (!projectile)
    {
        return (BindingValue){ .type = BIND_NONE };
    }
    return (BindingValue){ .type = BIND_STRING, .as.s = Projectile_TemplateName(projectile->template_id) };
}

// DYNAMIC read for one aim-mode chip (key = LauncherAimMode): 1 when the primary entity's launcher
// uses that mode, else 0 (also 0 with no selection or no launcher), so the active chip is amber.
static BindingValue StateManager_QueryLauncherMode(int mode_key)
{
    const LauncherComponent *launcher = StateManager_SelectedLauncher();
    return (BindingValue){ .type = BIND_INT, .as.i = (launcher && (int)launcher->aim_mode == mode_key) ? 1 : 0 };
}

// Click on an aim-mode chip: set that mode on every selected entity that has a launcher (bulk edit,
// like the flag chips). The mode arrives through interaction_user_data.
static void HandleLauncherModeClick(UIElement *button)
{
    if (!button)
    {
        return;
    }

    LauncherAimMode mode = (LauncherAimMode)(intptr_t)button->interaction_user_data;
    if (mode < 0 || mode >= LAUNCHER_AIM_MODE_COUNT)
    {
        return;
    }

    int count = SelectionSet_Count();
    for (int i = 0; i < count; i++)
    {
        TargetRef ref;
        if (!SelectionSet_Get(i, &ref) || ref.kind != TARGET_KIND_ENTITY)
        {
            continue;
        }
        // By id, so a 3D body's component is edited as a 2D entity's is.
        EntityId id = StateManager_LiveEntityId(ref);
        LauncherComponent *launcher = (id != INVALID_ENTITY_ID) ? EntityRegistry_GetLauncher(id) : NULL;
        if (launcher)
        {
            launcher->aim_mode = mode;
        }
    }
}
// Key of each 2.5D vector field of the PHYS / TRANSFORM cards: a 2D plane vector plus the height axis, which the
// body stores as a separate float (so no contiguous Vector3d exists to bind by pointer).
enum
{
    SPACE_FIELD_VELOCITY = 0, // velocity (x, y) with the vertical speed vz as z
    SPACE_FIELD_POSITION = 1, // anchor_position (x, y) with the height z above the ground as z
};
// DYNAMIC read for one 2.5D vector field of the selected 2D entity: the plane vector and its height-axis float
// composed into one (x, y, z). Reads "-" (the no-value text) when no 2D entity is selected.
static BindingValue StateManager_QuerySpaceField(int key)
{
    const Newtonoid2d *object = StateManager_SelectedObject();
    if (!object)
    {
        return (BindingValue){ .type = BIND_STRING, .as.s = UI_NO_VALUE_TEXT };
    }
    if (key == SPACE_FIELD_VELOCITY)
    {
        return (BindingValue){ .type = BIND_VECTOR3D, .as.v3 = { object->velocity.x, object->velocity.y, object->vz } };
    }
    return (BindingValue){ .type = BIND_VECTOR3D,
                           .as.v3 = { object->anchor_position.x, object->anchor_position.y, object->z } };
}
// DYNAMIC write: split a committed (x, y, z) back into the plane vector and the height-axis float, exactly the two
// members the separate rows wrote before. Rejects (false, the caller reverts) with no 2D entity or a non-finite value.
static bool StateManager_WriteSpaceField(int key, BindingValue value)
{
    Newtonoid2d *object = StateManager_SelectedObject();
    if (!object || value.type != BIND_VECTOR3D || !isfinite(value.as.v3.x) || !isfinite(value.as.v3.y) ||
        !isfinite(value.as.v3.z))
    {
        return false;
    }
    if (key == SPACE_FIELD_VELOCITY)
    {
        object->velocity = (Vector2d){ value.as.v3.x, value.as.v3.y };
        object->vz = value.as.v3.z;
    }
    else
    {
        object->anchor_position = (Vector2d){ value.as.v3.x, value.as.v3.y };
        object->z = value.as.v3.z;
    }
    return true;
}
// The selected object's attached sprite, or NULL when there is no selection or no sprite.
// Re-resolved every call: Sprite attach/remove invalidates the pointer.
static SpriteComponent *StateManager_SelectedSprite(void)
{
    EntityId id = StateManager_SelectedId(); // A 2D entity or a 3D body
    return (id != INVALID_ENTITY_ID) ? EntityRegistry_GetSprite(id) : NULL;
}

// Sprite field keys for the shared sprite query/write pair below.
enum
{
    SPRITE_FIELD_SIZE = 0,      // size (world units, both > 0)
    SPRITE_FIELD_OFFSET = 1,    // offset from the anchor (world units)
    SPRITE_FIELD_TEXTURE = 2,   // texture path ("" = none)
};

// DYNAMIC read for one field of the selected object's sprite. BIND_NONE when there is no sprite.
static BindingValue StateManager_QuerySpriteField(int key)
{
    const SpriteComponent *sprite = StateManager_SelectedSprite();
    if (!sprite)
    {
        return (BindingValue){ .type = BIND_NONE };
    }
    switch (key)
    {
    case SPRITE_FIELD_SIZE:
        return (BindingValue){ .type = BIND_VECTOR2D, .as.v = sprite->size };
    case SPRITE_FIELD_OFFSET:
        return (BindingValue){ .type = BIND_VECTOR2D, .as.v = sprite->offset };
    case SPRITE_FIELD_TEXTURE:
    {
        // The registry owns the path string; a sprite with no texture shows an empty field.
        const char *path = TextureRegistry_GetPath(sprite->texture_id);
        return (BindingValue){ .type = BIND_STRING, .as.s = path ? path : "" };
    }
    default:
        return (BindingValue){ .type = BIND_NONE };
    }
}

// DYNAMIC write: validate and store a committed sprite field. Rejects (false, the caller reverts) when there is no
// sprite or the value would make the sprite invalid: a non-finite vector, a size with a non-positive side, or a texture
// path that cannot be loaded. An empty path removes the texture, so the entity goes
// back to drawing its polygon.
static bool StateManager_WriteSpriteField(int key, BindingValue value)
{
    SpriteComponent *sprite = StateManager_SelectedSprite();
    if (!sprite)
    {
        return false;
    }
    switch (key)
    {
    case SPRITE_FIELD_SIZE:
    case SPRITE_FIELD_OFFSET:
        if (value.type != BIND_VECTOR2D || !isfinite(value.as.v.x) || !isfinite(value.as.v.y))
        {
            return false;
        }
        if (key == SPRITE_FIELD_OFFSET)
        {
            sprite->offset = value.as.v;
            return true;
        }
        if (value.as.v.x <= 0.0f || value.as.v.y <= 0.0f)
        {
            return false;
        }
        sprite->size = value.as.v;
        return true;
    case SPRITE_FIELD_TEXTURE:
    {
        if (value.type != BIND_STRING || !value.as.s)
        {
            return false;
        }
        if (value.as.s[0] == '\0')
        {
            sprite->texture_id = INVALID_TEXTURE_ID;
            return true;
        }
        // Load-once through the registry (which logs a failure); a path that does not load is rejected.
        TextureId texture_id = TextureRegistry_LoadOrGet(value.as.s);
        if (texture_id == INVALID_TEXTURE_ID)
        {
            return false;
        }
        sprite->texture_id = texture_id;
        return true;
    }
    default:
        return false;
    }
}

// ============================================================================
// MATERIAL section: slot fields, chips and the add / remove buttons
// ============================================================================
// Every slot control carries a key packing its slot index and what it edits: key = slot * 16 + item. The fields and
// chips edit the PRIMARY entity's material only (slots differ per entity, so a bulk edit has no clear meaning); the
// fields lock in multi-select like every other value field.

// What a slot key's low nibble names.
enum
{
    MAT_ITEM_TEXTURE = 0,   // Texture path field
    MAT_ITEM_TILE_SIZE = 1, // Tile size field
    MAT_ITEM_WALLS = 2,     // Walls field
    MAT_ITEM_STRETCH = 3,   // Mapping chips: STRETCH, TILE, WRAP (in MaterialMapping order)
    MAT_ITEM_TILE = 4,
    MAT_ITEM_WRAP = 5,
    MAT_ITEM_TOP = 6,       // Coverage chips
    MAT_ITEM_ALL_WALLS = 7,
    MAT_ITEM_COLOUR = 8,    // Flat colour field (empty = none)
    MAT_ITEM_TINT = 9,      // Texture tint field
};
#define MAT_KEY(slot, item) (((slot) * 16) + (item))

// The primary entity's material, or NULL when there is no selection or no material.
static MaterialComponent *StateManager_SelectedMaterial(void)
{
    EntityId id = StateManager_SelectedId(); // A 2D entity or a 3D body
    return (id != INVALID_ENTITY_ID) ? EntityRegistry_GetMaterial(id) : NULL;
}

// The slot a key addresses on the primary entity's material, or NULL when that slot does not exist.
static MaterialSlot *StateManager_MaterialSlotForKey(int key)
{
    MaterialComponent *material = StateManager_SelectedMaterial();
    int slot = key / 16;
    return (material && slot >= 0 && slot < material->slot_count) ? &material->slots[slot] : NULL;
}

// Display text of each slot's Walls field. The binding core copies a string value straight away, so one static buffer
// per slot is enough for the non-owning string the query returns.
static char s_sm_material_walls_text[MATERIAL_MAX_SLOTS][64];
// Display text of each slot's Colour and Tint fields (same reasoning as the Walls text).
static char s_sm_material_colour_text[MATERIAL_MAX_SLOTS][2][16];

// DYNAMIC read for one slot field. BIND_NONE when the slot does not exist.
static BindingValue StateManager_QueryMaterialField(int key)
{
    const MaterialSlot *slot = StateManager_MaterialSlotForKey(key);
    if (!slot)
    {
        return (BindingValue){ .type = BIND_NONE };
    }
    switch (key % 16)
    {
    case MAT_ITEM_TEXTURE:
    {
        // The registry owns the path string; a slot with no texture shows an empty field.
        const char *path = TextureRegistry_GetPath(slot->texture_id);
        return (BindingValue){ .type = BIND_STRING, .as.s = path ? path : "" };
    }
    case MAT_ITEM_TILE_SIZE:
        return (BindingValue){ .type = BIND_FLOAT, .as.f = slot->tile_size };
    case MAT_ITEM_WALLS:
    {
        char *text = s_sm_material_walls_text[key / 16];
        Material_FormatWalls(slot->walls, text, sizeof s_sm_material_walls_text[0]);
        return (BindingValue){ .type = BIND_STRING, .as.s = text };
    }
    case MAT_ITEM_COLOUR:
    case MAT_ITEM_TINT:
    {
        // A slot colour with no alpha is "none" (the LOOK fill shows), shown as an empty field.
        bool is_colour = (key % 16) == MAT_ITEM_COLOUR;
        char *text = s_sm_material_colour_text[key / 16][is_colour ? 0 : 1];
        ColourRgba value = is_colour ? slot->colour : slot->tint;
        if (is_colour && value.a == 0)
        {
            text[0] = '\0';
        }
        else
        {
            Colour_FormatText(value, text, sizeof s_sm_material_colour_text[0][0]);
        }
        return (BindingValue){ .type = BIND_STRING, .as.s = text };
    }
    default:
        return (BindingValue){ .type = BIND_NONE };
    }
}

// DYNAMIC write for one slot field. Rejects (false, the field reverts) a texture path that cannot be loaded, a tile size
// that is not positive and finite, or wall text that does not parse ("0, 2-3"). An empty texture path clears the
// texture, so the slot's surfaces go back to the fill colour.
static bool StateManager_WriteMaterialField(int key, BindingValue value)
{
    MaterialSlot *slot = StateManager_MaterialSlotForKey(key);
    if (!slot)
    {
        return false;
    }
    switch (key % 16)
    {
    case MAT_ITEM_TEXTURE:
    {
        if (value.type != BIND_STRING || !value.as.s)
        {
            return false;
        }
        if (value.as.s[0] == '\0')
        {
            slot->texture_id = INVALID_TEXTURE_ID;
            return true;
        }
        TextureId texture_id = TextureRegistry_LoadOrGet(value.as.s); // Logs a failure itself
        if (texture_id == INVALID_TEXTURE_ID)
        {
            return false;
        }
        slot->texture_id = texture_id;
        return true;
    }
    case MAT_ITEM_TILE_SIZE:
        if (value.type != BIND_FLOAT || !isfinite(value.as.f) || value.as.f <= 0.0f)
        {
            return false;
        }
        slot->tile_size = value.as.f;
        return true;
    case MAT_ITEM_WALLS:
    {
        uint64_t walls = 0;
        if (value.type != BIND_STRING || !Material_ParseWalls(value.as.s, &walls))
        {
            return false;
        }
        slot->walls = walls;
        return true;
    }
    case MAT_ITEM_COLOUR:
    case MAT_ITEM_TINT:
    {
        if (value.type != BIND_STRING || !value.as.s)
        {
            return false;
        }
        bool is_colour = (key % 16) == MAT_ITEM_COLOUR;
        // An empty Colour (or "none") clears it, so the surfaces show the LOOK fill again; Tint always needs a colour.
        const char *text = value.as.s;
        while (*text == ' ')
        {
            text++;
        }
        if (is_colour && (text[0] == '\0' || strcmp(text, "none") == 0))
        {
            slot->colour = (ColourRgba){0, 0, 0, 0};
            return true;
        }
        ColourRgba parsed;
        if (!Colour_ParseText(text, &parsed))
        {
            return false;
        }
        if (is_colour)
        {
            slot->colour = parsed;
        }
        else
        {
            slot->tint = parsed;
        }
        return true;
    }
    default:
        return false;
    }
}

// LOOK field keys: the entity's base colours.
enum
{
    LOOK_FIELD_FILL = 0,
    LOOK_FIELD_LINE = 1,
};

// Display text of the LOOK fields (the binding core copies a string value straight away).
static char s_sm_look_text[2][16];

// DYNAMIC read of a base colour of the selected entity, as "#RRGGBB" (or "#RRGGBBAA"). BIND_NONE with no selection.
static BindingValue StateManager_QueryLookField(int key)
{
    Newtonoid2d *object = StateManager_SelectedObject();
    if (!object || key < LOOK_FIELD_FILL || key > LOOK_FIELD_LINE)
    {
        return (BindingValue){ .type = BIND_NONE };
    }
    Colour_FormatText(key == LOOK_FIELD_FILL ? object->fill_colour : object->line_colour, s_sm_look_text[key],
                      sizeof s_sm_look_text[0]);
    return (BindingValue){ .type = BIND_STRING, .as.s = s_sm_look_text[key] };
}

// DYNAMIC write of a base colour. Accepts "#RRGGBB", "#RRGGBBAA" or a palette name; anything else is refused and the
// field reverts.
static bool StateManager_WriteLookField(int key, BindingValue value)
{
    Newtonoid2d *object = StateManager_SelectedObject();
    ColourRgba parsed;
    if (!object || value.type != BIND_STRING || !Colour_ParseText(value.as.s, &parsed))
    {
        return false;
    }
    if (key == LOOK_FIELD_FILL)
    {
        object->fill_colour = parsed;
    }
    else if (key == LOOK_FIELD_LINE)
    {
        object->line_colour = parsed;
    }
    else
    {
        return false;
    }
    return true;
}

// Keys of the LOOK number fields.
enum
{
    LOOK_NUMBER_LINE_WIDTH = 0, // Outline width (pixels)
    LOOK_NUMBER_EMISSIVE = 1,   // Emissive brightness (0 = lit as usual)
};

// DYNAMIC read of a LOOK number of the selected entity (key = LOOK_NUMBER_*). BIND_NONE with no selection.
static BindingValue StateManager_QueryLookNumber(int key)
{
    Newtonoid2d *object = StateManager_SelectedObject();
    if (!object)
    {
        return (BindingValue){ .type = BIND_NONE };
    }
    return (BindingValue){ .type = BIND_FLOAT,
                           .as.f = (key == LOOK_NUMBER_EMISSIVE) ? object->emissive : object->line_width };
}

// DYNAMIC write of a LOOK number: the outline width clamped to [0, NEWTONOID_MAX_LINE_WIDTH], the emissive brightness to
// [0, NEWTONOID_MAX_EMISSIVE] (the field re-reads the clamped value); anything that is not a number is refused and the
// field reverts.
static bool StateManager_WriteLookNumber(int key, BindingValue value)
{
    Newtonoid2d *object = StateManager_SelectedObject();
    if (!object || value.type != BIND_FLOAT || !isfinite(value.as.f))
    {
        return false;
    }
    if (key == LOOK_NUMBER_EMISSIVE)
    {
        object->emissive = Newtonoid_ClampEmissive(value.as.f);
    }
    else
    {
        object->line_width = Newtonoid_ClampLineWidth(value.as.f);
    }
    return true;
}

// DYNAMIC read for one slot chip: 1 (amber) when the slot uses that mapping or has that coverage flag, else 0.
static BindingValue StateManager_QueryMaterialChip(int key)
{
    const MaterialSlot *slot = StateManager_MaterialSlotForKey(key);
    int item = key % 16;
    bool on = false;
    if (slot && item >= MAT_ITEM_STRETCH && item <= MAT_ITEM_WRAP)
    {
        on = slot->mapping == (uint8_t)(item - MAT_ITEM_STRETCH);
    }
    else if (slot && item == MAT_ITEM_TOP)
    {
        on = (slot->covers & MATERIAL_COVERS_TOP) != 0;
    }
    else if (slot && item == MAT_ITEM_ALL_WALLS)
    {
        on = (slot->covers & MATERIAL_COVERS_ALL_WALLS) != 0;
    }
    return (BindingValue){ .type = BIND_INT, .as.i = on ? 1 : 0 };
}

// Click on a slot chip: a mapping chip selects that mapping; a coverage chip toggles its flag. The packed key arrives
// through interaction_user_data.
static void HandleMaterialChipClick(UIElement *button)
{
    if (!button)
    {
        return;
    }
    int key = (int)(intptr_t)button->interaction_user_data;
    MaterialSlot *slot = StateManager_MaterialSlotForKey(key);
    int item = key % 16;
    if (!slot)
    {
        return;
    }
    if (item >= MAT_ITEM_STRETCH && item <= MAT_ITEM_WRAP)
    {
        slot->mapping = (uint8_t)(item - MAT_ITEM_STRETCH);
    }
    else if (item == MAT_ITEM_TOP)
    {
        slot->covers ^= MATERIAL_COVERS_TOP;
    }
    else if (item == MAT_ITEM_ALL_WALLS)
    {
        slot->covers ^= MATERIAL_COVERS_ALL_WALLS;
    }
}

// Click on a slot's REMOVE: drop that slot from the primary entity's material, moving the later slots up one place
// (so their order, and which one wins an overlap, is kept). The slot index arrives through interaction_user_data.
static void HandleMaterialRemoveSlotClick(UIElement *button)
{
    MaterialComponent *material = StateManager_SelectedMaterial();
    if (!button || !material)
    {
        return;
    }
    int slot = (int)(intptr_t)button->interaction_user_data;
    if (slot < 0 || slot >= material->slot_count)
    {
        return;
    }
    for (int i = slot; i + 1 < material->slot_count; i++)
    {
        material->slots[i] = material->slots[i + 1];
    }
    material->slot_count--;
    material->slots[material->slot_count] = (MaterialSlot){0};
}

// Click on ADD SLOT: append a blank slot (no texture, covering TOP and ALL WALLS) to the primary entity's material, up
// to MATERIAL_MAX_SLOTS. Being last, it wins every surface it covers until it is narrowed down.
static void HandleMaterialAddSlotClick(UIElement *button)
{
    (void)button;
    MaterialComponent *material = StateManager_SelectedMaterial();
    if (!material || material->slot_count >= MATERIAL_MAX_SLOTS)
    {
        return;
    }
    MaterialSlotParams params = MaterialSlot_DefaultParams();
    if (MaterialSlot_Initialise(&material->slots[material->slot_count], &params, NULL))
    {
        material->slot_count++;
    }
}

// The selected object's attached extrusion, or NULL when there is no selection or no extrusion.
static ExtrusionComponent *StateManager_SelectedExtrusion(void)
{
    EntityId id = StateManager_SelectedId(); // A 2D entity or a 3D body
    return (id != INVALID_ENTITY_ID) ? EntityRegistry_GetExtrusion(id) : NULL;
}

// Extrusion field keys for the shared query/write pair below.
enum
{
    EXTRUSION_FIELD_HEIGHT = 0,    // world units, > 0
    EXTRUSION_FIELD_TOP_SCALE = 1, // TAPER: 0 .. 1
    EXTRUSION_FIELD_SEGMENTS = 2,  // DOME / SPHERE: EXTRUSION_MIN_SEGMENTS .. EXTRUSION_MAX_SEGMENTS
};

// DYNAMIC read for one extrusion field. BIND_NONE when there is no extrusion.
static BindingValue StateManager_QueryExtrusionField(int key)
{
    const ExtrusionComponent *extrusion = StateManager_SelectedExtrusion();
    if (!extrusion)
    {
        return (BindingValue){ .type = BIND_NONE };
    }
    switch (key)
    {
    case EXTRUSION_FIELD_HEIGHT:
        return (BindingValue){ .type = BIND_FLOAT, .as.f = extrusion->height };
    case EXTRUSION_FIELD_TOP_SCALE:
        return (BindingValue){ .type = BIND_FLOAT, .as.f = extrusion->top_scale };
    case EXTRUSION_FIELD_SEGMENTS:
        return (BindingValue){ .type = BIND_INT, .as.i = extrusion->segments };
    default:
        return (BindingValue){ .type = BIND_NONE };
    }
}

// DYNAMIC write for one extrusion field. Rejects (false, the field reverts) anything ExtrusionComponent_IsValid would
// refuse: a height that is not finite and positive, a top scale outside 0 .. 1, or a segment count out of range.
static bool StateManager_WriteExtrusionField(int key, BindingValue value)
{
    ExtrusionComponent *extrusion = StateManager_SelectedExtrusion();
    if (!extrusion)
    {
        return false;
    }
    switch (key)
    {
    case EXTRUSION_FIELD_HEIGHT:
        if (value.type != BIND_FLOAT || !isfinite(value.as.f) || value.as.f <= 0.0f)
        {
            return false;
        }
        extrusion->height = value.as.f;
        return true;
    case EXTRUSION_FIELD_TOP_SCALE:
        if (value.type != BIND_FLOAT || !isfinite(value.as.f) || value.as.f < 0.0f || value.as.f > 1.0f)
        {
            return false;
        }
        extrusion->top_scale = value.as.f;
        return true;
    case EXTRUSION_FIELD_SEGMENTS:
        if (value.type != BIND_INT || value.as.i < EXTRUSION_MIN_SEGMENTS || value.as.i > EXTRUSION_MAX_SEGMENTS)
        {
            return false;
        }
        extrusion->segments = (uint8_t)value.as.i;
        return true;
    default:
        return false;
    }
}

// DYNAMIC read for one profile chip (key = ExtrusionProfile): 1 (amber) when the primary entity's extrusion uses it.
static BindingValue StateManager_QueryExtrusionProfile(int profile_key)
{
    const ExtrusionComponent *extrusion = StateManager_SelectedExtrusion();
    return (BindingValue){ .type = BIND_INT, .as.i = (extrusion && (int)extrusion->profile == profile_key) ? 1 : 0 };
}

// Click on a profile chip: set that profile on every selected entity that has an extrusion (a bulk edit, like the
// aim-mode chips). The profile arrives through interaction_user_data.
static void HandleExtrusionProfileClick(UIElement *button)
{
    if (!button)
    {
        return;
    }
    int profile = (int)(intptr_t)button->interaction_user_data;
    if (profile < 0 || profile >= EXTRUSION_PROFILE_COUNT)
    {
        return;
    }
    int count = SelectionSet_Count();
    for (int i = 0; i < count; i++)
    {
        TargetRef ref;
        if (!SelectionSet_Get(i, &ref) || ref.kind != TARGET_KIND_ENTITY)
        {
            continue;
        }
        // By id, so a 3D body's component is edited as a 2D entity's is.
        EntityId id = StateManager_LiveEntityId(ref);
        ExtrusionComponent *extrusion = (id != INVALID_ENTITY_ID) ? EntityRegistry_GetExtrusion(id) : NULL;
        if (extrusion)
        {
            extrusion->profile = (uint8_t)profile;
        }
    }
}

// The id the shared component cards act on in this panel: the primary selected entity (INVALID_ENTITY_ID with none).
static EntityId StateManager_CardTarget(void)
{
    return StateManager_SelectedId();
}
// DYNAMIC read for the MESH card's Y UP chip: 1 while the selected body's mesh is y-up (amber), else 0.
static BindingValue StateManager_QueryMeshYUp(int unused_key)
{
    return (BindingValue){.type = BIND_INT, .as.i = MeshFields_QueryYUp(unused_key)};
}

// Click on the Y UP chip: flip the selected body's mesh between y-up and z-up files.
static void HandleMeshYUpClick(UIElement *button)
{
    (void)button;
    MeshFields_ToggleYUp();
}

// DYNAMIC read for the MESH card's PLAY chip: 1 while the selected body's clip is playing (amber), else 0.
static BindingValue StateManager_QueryMeshPlaying(int unused_key)
{
    return (BindingValue){.type = BIND_INT, .as.i = MeshFields_QueryPlaying(unused_key)};
}

// Click on the PLAY chip: pause the selected body's clip, or play it.
static void HandleMeshPlayClick(UIElement *button)
{
    (void)button;
    MeshFields_TogglePlaying();
}

// DYNAMIC read for piece chip `index`: 1 (amber) while it is the selected body's chosen piece.
static BindingValue StateManager_QueryPieceChip(int index)
{
    const Body3d *body = Body3dFields_SelectedBody();
    return (BindingValue){.type = BIND_INT, .as.i = (body && Body3dFields_SelectedPiece(body) == index) ? 1 : 0};
}

// DYNAMIC read for shape chip `shape`: 1 (amber) while the chosen piece has that shape.
static BindingValue StateManager_QueryPieceShapeChip(int shape)
{
    const Body3d *body = Body3dFields_SelectedBody();
    return (BindingValue){.type = BIND_INT,
                          .as.i = (body && (int)body->pieces[Body3dFields_SelectedPiece(body)].shape == shape) ? 1 : 0};
}

// Click on a piece chip: choose that piece (its index rides in interaction_user_data).
static void HandlePieceChipClick(UIElement *button)
{
    Body3dFields_SelectPiece((int)(intptr_t)button->interaction_user_data);
}

// Click on a shape chip: change the chosen piece to that shape (the shape rides in interaction_user_data).
static void HandlePieceShapeClick(UIElement *button)
{
    Body3dFields_SetPieceShape((Body3dShape)(intptr_t)button->interaction_user_data);
}

// Click on + ADD CORNER / REMOVE CORNER (a convex chosen piece's).
static void HandleCornerAddClick(UIElement *button)
{
    (void)button;
    Body3dFields_AddCorner();
}
static void HandleCornerRemoveClick(UIElement *button)
{
    (void)button;
    Body3dFields_RemoveCorner();
}

// Click on + ADD PIECE / REMOVE PIECE.
static void HandlePieceAddClick(UIElement *button)
{
    (void)button;
    Body3dFields_AddPiece();
}
static void HandlePieceRemoveClick(UIElement *button)
{
    (void)button;
    Body3dFields_RemovePiece();
}

// DYNAMIC read for 2D piece chip `index`: 1 (amber) while it is the selected entity's chosen piece.
static BindingValue StateManager_QueryPiece2dChip(int index)
{
    const Newtonoid2d *entity = Collider2dFields_SelectedEntity();
    return (BindingValue){.type = BIND_INT, .as.i = (entity && Collider2dFields_SelectedPiece(entity) == index) ? 1 : 0};
}

// DYNAMIC read for 2D shape chip `shape`: 1 (amber) while the chosen piece has that shape.
static BindingValue StateManager_QueryPiece2dShapeChip(int shape)
{
    const Newtonoid2d *entity = Collider2dFields_SelectedEntity();
    const bool chosen = entity && entity->collider.piece_count > 0 &&
                        (int)entity->collider.pieces[Collider2dFields_SelectedPiece(entity)].shape == shape;
    return (BindingValue){.type = BIND_INT, .as.i = chosen ? 1 : 0};
}

// Click on a 2D piece chip: choose that piece (its index rides in interaction_user_data).
static void HandlePiece2dChipClick(UIElement *button)
{
    Collider2dFields_SelectPiece((int)(intptr_t)button->interaction_user_data);
}

// Click on a 2D shape chip: change the chosen piece to that shape (the shape rides in interaction_user_data).
static void HandlePiece2dShapeClick(UIElement *button)
{
    Collider2dFields_SetPieceShape((Piece2dShape)(intptr_t)button->interaction_user_data);
}

// Click on the 2D card's + ADD PIECE / REMOVE PIECE / FIT PIECES TO OUTLINE.
static void HandlePiece2dAddClick(UIElement *button)
{
    (void)button;
    Collider2dFields_AddPiece();
}
static void HandlePiece2dRemoveClick(UIElement *button)
{
    (void)button;
    Collider2dFields_RemovePiece();
}
static void HandlePiece2dFitClick(UIElement *button)
{
    (void)button;
    Collider2dFields_FitToOutline();
}

// Click on the MESH card's FIT button: fit the selected body's pieces to its mesh (MeshFields_FitBody).
static void HandleMeshFitClick(UIElement *button)
{
    (void)button;
    MeshFields_FitBody();
}
// Clicks on the MATTER card's material buttons: step the active material, add one, remove the active one, fill with it.
static void HandleMatterMaterialPrevClick(UIElement *button)
{
    (void)button;
    MatterFields_StepMaterial(-1);
}
static void HandleMatterMaterialNextClick(UIElement *button)
{
    (void)button;
    MatterFields_StepMaterial(1);
}
static void HandleMatterMaterialAddClick(UIElement *button)
{
    (void)button;
    MatterFields_AddMaterial();
}
static void HandleMatterMaterialRemoveClick(UIElement *button)
{
    (void)button;
    MatterFields_RemoveMaterial();
}
static void HandleMatterMaterialFillClick(UIElement *button)
{
    (void)button;
    MatterFields_FillAll();
}

// DYNAMIC read for the UPRIGHT chip: 1 when the primary entity's sprite stands up, else 0 (also 0 with
// no selection or no sprite), so the chip is amber while it is on.
static BindingValue StateManager_QuerySpriteUpright(int unused_key)
{
    (void)unused_key;
    const SpriteComponent *sprite = StateManager_SelectedSprite();
    return (BindingValue){ .type = BIND_INT, .as.i = (sprite && sprite->upright) ? 1 : 0 };
}

// Click on the UPRIGHT chip: a bulk edit over the selected entities that have a sprite. If every one
// is already upright it switches them all off; otherwise it switches them all on.
static void HandleSpriteUprightClick(UIElement *button)
{
    (void)button;
    int with_sprite = 0;
    int already_upright = 0;
    int count = SelectionSet_Count();
    for (int pass = 0; pass < 2; pass++)
    {
        bool make_upright = (already_upright != with_sprite);
        for (int i = 0; i < count; i++)
        {
            TargetRef ref;
            if (!SelectionSet_Get(i, &ref) || ref.kind != TARGET_KIND_ENTITY)
            {
                continue;
            }
            // By id, so a 3D body's component is edited as a 2D entity's is.
            EntityId id = StateManager_LiveEntityId(ref);
            SpriteComponent *sprite = (id != INVALID_ENTITY_ID) ? EntityRegistry_GetSprite(id) : NULL;
            if (!sprite)
            {
                continue;
            }
            if (pass == 0)
            {
                with_sprite++;
                already_upright += sprite->upright ? 1 : 0;
            }
            else
            {
                sprite->upright = make_upright;
            }
        }
    }
}

// Resolve an ENTITY ref to a live entity with a valid id (the stricter guard the component
// handlers use), or NULL.
static Newtonoid2d *StateManager_ResolveLiveEntity(TargetRef ref)
{
    Newtonoid2d *o = PanelShared_ResolveEntityRef(ref);
    return (o && o->id != INVALID_ENTITY_ID) ? o : NULL;
}

// Count the selected live entities (applicable) and those carrying `type` (on).
static FlagTally StateManager_TallyComponent(EntityComponentType type)
{
    FlagTally tally = {0};
    int count = SelectionSet_Count();
    for (int i = 0; i < count; i++)
    {
        TargetRef ref;
        if (!SelectionSet_Get(i, &ref))
        {
            continue;
        }
        EntityId id = StateManager_LiveEntityId(ref); // A 2D entity or a 3D body
        // Only objects the type applies to count (a body takes no ROTOR, GEAR or EXTRUSION): the cards and the bulk
        // ADD / REMOVE both follow this tally, so neither offers a component to an object that cannot take it.
        if (id == INVALID_ENTITY_ID || !(EntityComponent_AppliesTo(type) & EntityRegistry_TargetOf(id)))
        {
            continue;
        }
        tally.applicable++;
        if (EntityRegistry_HasComponent(id, type))
        {
            tally.on++;
        }
    }
    return tally;
}

// Backing buffers for the header title / sub-line (module-owned so the returned pointers outlive
// the call). Widest title "EDITING 12 SELECTED"; the sub-line carries slot/gen/world numbers.
static char state_manager_header_title_text[48];
static char state_manager_header_sub_text[64];

// Header query keys: which line of the always-shown header a shim call produces.
enum
{
    HEADER_KEY_TITLE = 0,
    HEADER_KEY_SUB = 1,
};

// Query for the Entity Manager header (key HEADER_KEY_TITLE or HEADER_KEY_SUB). The entity members
// of the selection decide the text: none, several (bulk edit) or the single entity. Always returns
// BIND_STRING (never BIND_NONE) so stale text is cleared. Stale or unresolvable refs print "-"
// rather than being dereferenced.
static BindingValue StateManager_QueryHeader(int key)
{
    bool want_sub = (key == HEADER_KEY_SUB);
    char *out = want_sub ? state_manager_header_sub_text : state_manager_header_title_text;
    size_t out_bytes = want_sub ? sizeof(state_manager_header_sub_text)
                                : sizeof(state_manager_header_title_text);
    out[0] = '\0';

    int entity_count = PanelShared_CountKind(TARGET_KIND_ENTITY);
    TargetRef ref = { .kind = TARGET_KIND_NONE };

    // A lone 3D body: named as such, with its slot and world.
    World2d *body_world = NULL;
    if (entity_count == 1 && PanelShared_PrimaryOfKind(TARGET_KIND_ENTITY, &ref) && World3d_BodyOfId(ref.as.entity, &body_world))
    {
        if (want_sub)
        {
            snprintf(out, out_bytes, "SLOT %u GEN %u WORLD %u", (unsigned)EntityId_GetSlotIndex(ref.as.entity),
                     (unsigned)EntityId_GetGeneration(ref.as.entity),
                     (unsigned)EntityId_GetSlotIndex(body_world->grid_space.object.id));
        }
        else
        {
            snprintf(out, out_bytes, "3D BODY #%d", (int)ref.as.entity);
        }
        return (BindingValue){ .type = BIND_STRING, .as.s = out };
    }

    // A lone stale ref (entity deleted or destroyed) counts as no selection, like the field refresh.
    if (entity_count <= 0 || !PanelShared_PrimaryOfKind(TARGET_KIND_ENTITY, &ref) ||
        (entity_count == 1 && !StateManager_SelectedObject()))
    {
        snprintf(out, out_bytes, "%s", want_sub ? "click an entity" : "NO ENTITY SELECTED");
    }
    else if (entity_count > 1)
    {
        // The sub-line also carries the "values come from the primary" note (the PHYS note it replaces),
        // by naming the primary entity whose values the read-only fields show.
        if (want_sub)
        {
            snprintf(out, out_bytes, "%d SELECTED  PRIMARY #%d", entity_count, (int)ref.as.entity);
        }
        else
        {
            snprintf(out, out_bytes, "MULTIPLE");
        }
    }
    else if (!want_sub)
    {
        snprintf(out, out_bytes, "ENTITY #%d", (int)ref.as.entity);
    }
    else
    {
        // The owning world comes from the universe lookup and is labelled like the TREE view:
        // ROOT for the root world, else its registry slot number.
        EntityId owner_world_id = INVALID_ENTITY_ID;
        Newtonoid2d *o = Universe_GetEntityByID(&G_Universe, ref.as.entity, &owner_world_id);
        if (o)
        {
            char world_label[16];
            if (Universe_IsRootWorldId(&G_Universe, owner_world_id))
            {
                snprintf(world_label, sizeof(world_label), "ROOT");
            }
            else
            {
                snprintf(world_label, sizeof(world_label), "%u", (unsigned)EntityId_GetSlotIndex(owner_world_id));
            }
            snprintf(out, out_bytes, "SLOT %u GEN %u WORLD %s",
                     (unsigned)EntityId_GetSlotIndex(ref.as.entity),
                     (unsigned)EntityId_GetGeneration(ref.as.entity), world_label);
        }
        else
        {
            snprintf(out, out_bytes, "-");
        }
    }

    return (BindingValue){ .type = BIND_STRING, .as.s = out };
}

// ============================================================================
// DELETE
// ============================================================================

// Delete the primary ENTITY of the selection through the deferred command queue. The shared submit
// handler reads the single-select primary, which is empty when the set's primary is a world or
// cell, so the Entity Manager resolves its own primary entity here.
static void HandleEntityDeleteClick(UIElement *button)
{
    (void)button;
    TargetRef ref;
    if (PanelShared_PrimaryOfKind(TARGET_KIND_ENTITY, &ref))
    {
        EnqueueDeleteEntity(ref.as.entity);
    }
}
// SAVE AS PREFAB: write the primary selected 3D body or 2D entity to the prefab folder (prefab_fields.c reports the result).
static void HandleSavePrefabClick(UIElement *button)
{
    (void)button;
    PrefabFields_SaveSelected();
}
// Make `type` present (true) or absent (false) on every selected entity that differs. Only
// enqueues for entities that need a change (the pre-check is the dedupe; the registry also
// rejects duplicates). Enqueue only appends to the command queue, so nothing mutates mid-walk.
static void StateManager_ApplyComponentToSelection(EntityComponentType type, bool present)
{
    // Build the defaults once; the queue copies the component by value so reuse is safe.
    EntityComponent comp = {0};
    if (present && !ComponentCards_BuildDefault(type, &comp))
    {
        return;
    }

    int count = SelectionSet_Count();
    for (int i = 0; i < count; i++)
    {
        TargetRef ref;
        if (!SelectionSet_Get(i, &ref))
        {
            continue;
        }
        EntityId id = StateManager_LiveEntityId(ref); // A 2D entity or a 3D body
        if (id == INVALID_ENTITY_ID || !(EntityComponent_AppliesTo(type) & EntityRegistry_TargetOf(id)) ||
            EntityRegistry_HasComponent(id, type) == present)
        {
            continue; // Stale, not applicable to this object's kind (as StateManager_TallyComponent), or already so
        }
        if (present)
        {
            // A new sprite covers its entity: its size is the entity's bounds, so a texture entered later fits the shape.
            EntityComponent entity_comp = comp;
            Newtonoid2d *o = StateManager_ResolveLiveEntity(ref);
            if (type == ENTITY_COMPONENT_SPRITE && o && o->bounds_size.x > 0.0f && o->bounds_size.y > 0.0f)
            {
                entity_comp.data.sprite.size = o->bounds_size;
            }
            EnqueueAttachComponent(id, &entity_comp);
        }
        else
        {
            EnqueueRemoveComponent(id, type);
        }
    }
}

// Click on a COMP action button (header REMOVE/ADD or Available ADD). Applies the bulk rule: ADD to
// the selected entities lacking the component unless every one already has it, in which case REMOVE
// from all. It reads the live tally (the same one the label is drawn from), so the click always
// does what the button says. The section arrives through interaction_user_data.
static void HandleComponentActionClick(UIElement *button)
{
    if (!button || !button->interaction_user_data)
    {
        return;
    }

    const StateManagerComponentSection *section = (const StateManagerComponentSection *)button->interaction_user_data;
    // MATTER is converted and baked from the selected body (it needs the chosen cell size and the body itself, which
    // the component command queue does not carry): the card's REMOVE bakes, the Available row's button converts.
    if (section->type == ENTITY_COMPONENT_MATTER)
    {
        if (MatterFields_SelectedIsMatter())
        {
            MatterFields_BakeSelected();
        }
        else
        {
            MatterFields_ConvertSelected();
        }
        return;
    }
    FlagTally tally = StateManager_TallyComponent(section->type);
    if (tally.applicable == 0)
    {
        return;
    }
    // value = (on != applicable): not on everywhere -> add to those lacking; else remove from all.
    StateManager_ApplyComponentToSelection(section->type, tally.on != tally.applicable);
}

// Click on a header's toggle Button: expand or collapse that component type's body. Ignored when the
// type has no fields or the primary entity lacks the component (nothing to show). Clicks do not
// bubble, so the action button and the body's TextFields can never reach this handler.
static void HandleComponentToggleClick(UIElement *button)
{
    if (!button || !button->interaction_user_data)
    {
        return;
    }

    StateManagerComponentSection *section = (StateManagerComponentSection *)button->interaction_user_data;
    EntityId primary = StateManager_SelectedId();
    if (!section->body || primary == INVALID_ENTITY_ID || !EntityRegistry_HasComponent(primary, section->type))
    {
        return;
    }
    section->expanded = !section->expanded;
}
// ============================================================================
// Element id-registration + wiring (post-load)
// ============================================================================

// Look up an element by id in the loaded tree, logging (and tolerating) a miss. The Refresh*
// helpers null-guard every pointer, so a missing id degrades to an inert field, not a crash.
static UIElement *StateManager_Find(UIElement *root, const char *id)
{
    return PanelShared_Find(root, "StateManager", id);
}

// Find an element whose id is "<prefix><key>" (for example "comp_sec_" + "portal"), logging a miss.
static UIElement *StateManager_FindComponentElement(UIElement *root, const char *prefix, const char *key)
{
    char id[48];
    snprintf(id, sizeof(id), "%s%s", prefix, key);
    return StateManager_Find(root, id);
}

// Acquire and wire the COMP view. One table row per attachable type, in the markup order PORTAL,
// ROTOR, GEAR, HEALTH, DAMAGE, PROJECTILE, LAUNCHER; every id is "comp_<role>_<key>". A type with data fields sets has_fields and
// gains a comp_body_<key> and comp_note_<key> in the markup; ROTOR and GEAR have none yet, so their
// body stays NULL and the section shows no arrow (the refresh derives "has fields" from the body).
static void StateManager_RegisterComponentSections(UIElement *root)
{
    static const struct
    {
        EntityComponentType type;
        const char *key;
        bool has_fields;
    } s_comp_ids[SM_COMP_SECTION_COUNT] = {
        {ENTITY_COMPONENT_PORTAL, "portal", true},
        {ENTITY_COMPONENT_ROTOR, "rotor", false}, // ROTOR fields will go here: set has_fields once the markup has a body
        {ENTITY_COMPONENT_GEAR, "gear", false},   // GEAR fields will go here: set has_fields once the markup has a body
        {ENTITY_COMPONENT_HEALTH, "health", true},
        {ENTITY_COMPONENT_DAMAGE, "damage", true},
        {ENTITY_COMPONENT_PROJECTILE, "projectile", true},
        {ENTITY_COMPONENT_LAUNCHER, "launcher", true},
        {ENTITY_COMPONENT_SPRITE, "sprite", true},
        {ENTITY_COMPONENT_EXTRUSION, "extrusion", true},
        {ENTITY_COMPONENT_LIGHT, "light", true},
        {ENTITY_COMPONENT_MATERIAL, "material", true},
        {ENTITY_COMPONENT_MESH, "mesh", true},
        {ENTITY_COMPONENT_MATTER, "matter", true},
    };

    s_sm_ui.comp_attached_empty = StateManager_Find(root, "comp_attached_empty");
    s_sm_ui.comp_avail_empty = StateManager_Find(root, "comp_avail_empty");

    for (size_t i = 0; i < ARRAY_COUNT(s_comp_ids); i++)
    {
        StateManagerComponentSection *section = &s_sm_ui.comp_sections[i];
        const char *key = s_comp_ids[i].key;
        section->type = s_comp_ids[i].type;
        section->section = StateManager_FindComponentElement(root, "comp_sec_", key);
        section->avail_row = StateManager_FindComponentElement(root, "comp_avail_", key);
        section->header.lead = StateManager_FindComponentElement(root, "comp_tgl_", key);
        section->header.button = StateManager_FindComponentElement(root, "comp_btn_", key);
        section->avail_button = StateManager_FindComponentElement(root, "comp_avail_btn_", key);
        if (s_comp_ids[i].has_fields)
        {
            section->body = StateManager_FindComponentElement(root, "comp_body_", key);
            section->note = StateManager_FindComponentElement(root, "comp_note_", key);
            PanelShared_SetNoteText(section->note);
        }

        // Every button carries its section so one handler per role serves all four types.
        UIElement *buttons[] = {section->header.button, section->avail_button};
        for (size_t b = 0; b < ARRAY_COUNT(buttons); b++)
        {
            if (buttons[b])
            {
                buttons[b]->on_click = HandleComponentActionClick;
                buttons[b]->interaction_user_data = (void *)section;
            }
        }

        UIElement *toggle = section->header.lead;
        if (toggle)
        {
            toggle->on_click = HandleComponentToggleClick;
            toggle->interaction_user_data = (void *)section;
            // Header caption: left-aligned and flush with the card's inner edge (the markup has no
            // alignment or padding attribute for a Button).
            SetUIElementTextHorizontalAlignment(toggle, UI_TEXT_ALIGN_LEFT);
            toggle->padding = ZERO_VECTOR_2D;
        }
    }
}

// Re-acquire every UIElement* the per-frame C refresh and the C click handlers need, from the
// loaded tree, and wire the C-owned clicks (flags / component toggles / DELETE). Any id that
// fails to resolve is logged and left NULL; the Refresh* helpers null-guard every pointer.
static void StateManager_RegisterElements(UIElement *root)
{
    // --- Header (title / sub-line / tint box) and tab row ---
    PanelShared_HeaderBind(&s_sm_ui.header, root, state_manager_panel->palette, "entity_header", "sm_header_title", "sm_header_sub");
    // --- PHYS view cards (the 3D Body card replaces the other two for a 3D body), and its float fields' precision ---
    s_sm_physics_card = StateManager_Find(root, "physics");
    s_sm_transform_card = StateManager_Find(root, "transform");
    s_sm_body3d_card = StateManager_Find(root, "body3d");
    s_sm_look_card = StateManager_Find(root, "comp_look");
    static const char *const s_body_float_ids[7] = {"sm_body_mass",     "sm_body_restitution",   "sm_body_friction",
                                                    "sm_body_emissive", "sm_body_gravity_scale", "sm_body_line_width",
                                                    "sm_mesh_speed"};
    for (int i = 0; i < 7; i++)
    {
        UIElement *field = StateManager_Find(root, s_body_float_ids[i]);
        if (field && field->data.textbox.binding)
        {
            field->data.textbox.binding->precision = 2; // The loader's default 0 would show whole numbers
        }
    }
    // The MATTER card's float fields: the cell sizes need three decimals (0.01 is the smallest), the rest two.
    static const struct
    {
        const char *id;
        int precision;
    } s_matter_float_ids[] = {{"sm_matter_cell_size", 3},   {"sm_matter_new_cell_size", 3}, {"sm_matter_density", 2},
                              {"sm_matter_hardness", 2},    {"sm_matter_brittleness", 2},   {"sm_matter_cohesion", 2},
                              {"sm_matter_melting_point", 2}, {"sm_matter_variation", 2}, {"sm_matter_look_variety", 2},
                                                                 {"sm_matter_grip", 2}, {"sm_matter_bounce", 2}};
    for (size_t i = 0; i < ARRAY_COUNT(s_matter_float_ids); i++)
    {
        UIElement *field = StateManager_Find(root, s_matter_float_ids[i].id);
        if (field && field->data.textbox.binding)
        {
            field->data.textbox.binding->precision = s_matter_float_ids[i].precision;
        }
    }
    static const char *const s_body_field_ids[STATE_MANAGER_BODY3D_FIELD_COUNT] = {
        "sm_body_size", "sm_body_pos", "sm_body_turn", "sm_body_vel", "sm_body_spin", "sm_body_mass",
        "sm_body_restitution", "sm_body_friction", "sm_body_fill", "sm_body_line", "sm_body_emissive",
        "sm_body_gravity_scale", "sm_body_line_width", "sm_mesh_path", "sm_mesh_scale", "sm_mesh_offset",
        "sm_mesh_tint", "sm_mesh_clip", "sm_mesh_speed", "sm_body_piece_size", "sm_body_piece_offset",
        "sm_body_piece_turn"};
    for (int i = 0; i < STATE_MANAGER_BODY3D_FIELD_COUNT; i++)
    {
        s_sm_ui.body_fields[i] = StateManager_Find(root, s_body_field_ids[i]);
    }
    // --- Physics / geometry / gameplay textboxes (ALL re-acquired in Stage 1) ---
    s_sm_ui.mass_tbox                 = StateManager_Find(root, "sm_mass");
    s_sm_ui.restitution_tbox          = StateManager_Find(root, "sm_restitution");
    s_sm_ui.friction_tbox             = StateManager_Find(root, "sm_friction");
    // Position and Velocity are (x, y, z) vectors over two body members each, so they bind dynamically.
    s_sm_ui.pos_c_tbox                = StateManager_Find(root, "sm_anchor");
    s_sm_ui.vel_tbox                  = StateManager_Find(root, "sm_vel");
    if (s_sm_ui.pos_c_tbox)
    {
        BindTextboxDynamic(s_sm_ui.pos_c_tbox, BIND_VECTOR3D, 2, StateManager_QuerySpaceField,
                           StateManager_WriteSpaceField, SPACE_FIELD_POSITION);
    }
    if (s_sm_ui.vel_tbox)
    {
        BindTextboxDynamic(s_sm_ui.vel_tbox, BIND_VECTOR3D, 2, StateManager_QuerySpaceField,
                           StateManager_WriteSpaceField, SPACE_FIELD_VELOCITY);
    }
    s_sm_ui.accel_tbox                = StateManager_Find(root, "sm_accel");
    s_sm_ui.moment_tbox               = StateManager_Find(root, "sm_moment");
    s_sm_ui.angular_velocity_tbox     = StateManager_Find(root, "sm_angvel");
    s_sm_ui.gravity_scale_tbox        = StateManager_Find(root, "sm_gravity_scale");
    s_sm_ui.angular_acceleration_tbox = StateManager_Find(root, "sm_angaccel");

    s_sm_ui.pos_tl_tbox          = StateManager_Find(root, "sm_bounds_min");
    s_sm_ui.geometry_center_tbox = StateManager_Find(root, "sm_geo_center");
    s_sm_ui.rotation_tbox        = StateManager_Find(root, "sm_rotation");
    s_sm_ui.basis_u_tbox         = StateManager_Find(root, "sm_basis_u");
    s_sm_ui.basis_v_tbox         = StateManager_Find(root, "sm_basis_v");

    s_sm_ui.health_tbox     = StateManager_Find(root, "sm_health");
    s_sm_ui.max_health_tbox = StateManager_Find(root, "sm_max_health");

    s_sm_ui.damage_tbox = StateManager_Find(root, "sm_damage");
    s_sm_ui.projectile_owner_tbox = StateManager_Find(root, "sm_projectile_owner");
    s_sm_ui.projectile_pierce_tbox = StateManager_Find(root, "sm_projectile_pierce");
    s_sm_ui.projectile_lifetime_tbox = StateManager_Find(root, "sm_projectile_lifetime");
    // Read-only template name: a dynamic string query with no sink, so it cannot be edited.
    s_sm_ui.projectile_template_tbox = StateManager_Find(root, "sm_projectile_template");
    BindTextboxDynamic(s_sm_ui.projectile_template_tbox, BIND_STRING, 0, StateManager_QueryProjectileTemplate, NULL, 0);

    // Launcher fields: dynamic query/write pairs (the launcher is re-resolved from the selection on
    // every call, and the writes validate), so the binding owns the displayed value.
    static const struct
    {
        UIElement **tbox;
        const char *id;
        BindingValueType type;
        int precision;
        int key;
    } s_launcher_fields[] = {
        {&s_sm_ui.launcher_angle_tbox, "sm_launcher_angle", BIND_FLOAT, 3, LAUNCHER_FIELD_ANGLE},
        {&s_sm_ui.launcher_muzzle_tbox, "sm_launcher_muzzle", BIND_FLOAT, 2, LAUNCHER_FIELD_MUZZLE},
        {&s_sm_ui.launcher_cooldown_tbox, "sm_launcher_cooldown", BIND_FLOAT, 2, LAUNCHER_FIELD_COOLDOWN},
        {&s_sm_ui.launcher_recoil_tbox, "sm_launcher_recoil", BIND_FLOAT, 2, LAUNCHER_FIELD_RECOIL},
        {&s_sm_ui.launcher_energy_tbox, "sm_launcher_energy", BIND_FLOAT, 2, LAUNCHER_FIELD_ENERGY},
        {&s_sm_ui.launcher_speed_tbox, "sm_launcher_speed", BIND_FLOAT, 2, LAUNCHER_FIELD_SPEED},
        {&s_sm_ui.launcher_template_tbox, "sm_launcher_template", BIND_INT, 0, LAUNCHER_FIELD_TEMPLATE},
        {&s_sm_ui.launcher_template_name_tbox, "sm_launcher_template_name", BIND_STRING, 0, LAUNCHER_FIELD_TEMPLATE_NAME},
        {&s_sm_ui.launcher_target_tbox, "sm_launcher_target", BIND_INT, 0, LAUNCHER_FIELD_TARGET},
        {&s_sm_ui.launcher_elevation_tbox, "sm_launcher_elevation", BIND_FLOAT, 1, LAUNCHER_FIELD_ELEVATION},
    };
    for (size_t i = 0; i < ARRAY_COUNT(s_launcher_fields); i++)
    {
        *s_launcher_fields[i].tbox = StateManager_Find(root, s_launcher_fields[i].id);
        if (*s_launcher_fields[i].tbox)
        {
            BindTextboxDynamic(*s_launcher_fields[i].tbox, s_launcher_fields[i].type, s_launcher_fields[i].precision,
                               StateManager_QueryLauncherField, StateManager_WriteLauncherField,
                               s_launcher_fields[i].key);
        }
    }

    // Sprite fields: vector2 query/write pairs over the selected object's sprite (size and offset).
    s_sm_ui.sprite_size_tbox = StateManager_Find(root, "sm_sprite_size");
    if (s_sm_ui.sprite_size_tbox)
    {
        BindTextboxDynamic(s_sm_ui.sprite_size_tbox, BIND_VECTOR2D, 2,
                           StateManager_QuerySpriteField, StateManager_WriteSpriteField, SPRITE_FIELD_SIZE);
    }
    s_sm_ui.sprite_offset_tbox = StateManager_Find(root, "sm_sprite_offset");
    if (s_sm_ui.sprite_offset_tbox)
    {
        BindTextboxDynamic(s_sm_ui.sprite_offset_tbox, BIND_VECTOR2D, 2,
                           StateManager_QuerySpriteField, StateManager_WriteSpriteField, SPRITE_FIELD_OFFSET);
    }
    s_sm_ui.sprite_texture_tbox = StateManager_Find(root, "sm_sprite_texture");
    if (s_sm_ui.sprite_texture_tbox)
    {
        BindTextboxDynamic(s_sm_ui.sprite_texture_tbox, BIND_STRING, 0,
                           StateManager_QuerySpriteField, StateManager_WriteSpriteField, SPRITE_FIELD_TEXTURE);
    }

    // Material slots: per slot, three dynamic fields, five chips and a REMOVE button, all keyed MAT_KEY(slot, item).
    for (int slot = 0; slot < MATERIAL_MAX_SLOTS; slot++)
    {
        char id[48];
        snprintf(id, sizeof id, "sm_mat_slot%d", slot);
        s_sm_ui.material_slot[slot] = StateManager_Find(root, id);

        static const struct
        {
            const char *suffix;
            BindingValueType type;
            int precision;
            int item;
        } s_fields[] = {
            {"texture", BIND_STRING, 0, MAT_ITEM_TEXTURE},
            {"tile_size", BIND_FLOAT, 2, MAT_ITEM_TILE_SIZE},
            {"walls", BIND_STRING, 0, MAT_ITEM_WALLS},
            {"colour", BIND_STRING, 0, MAT_ITEM_COLOUR},
            {"tint", BIND_STRING, 0, MAT_ITEM_TINT},
        };
        UIElement **field_slots[] = {&s_sm_ui.material_texture_tbox[slot], &s_sm_ui.material_tile_size_tbox[slot],
                                     &s_sm_ui.material_walls_tbox[slot], &s_sm_ui.material_colour_tbox[slot],
                                     &s_sm_ui.material_tint_tbox[slot]};
        for (size_t f = 0; f < ARRAY_COUNT(s_fields); f++)
        {
            snprintf(id, sizeof id, "sm_mat_slot%d_%s", slot, s_fields[f].suffix);
            *field_slots[f] = StateManager_Find(root, id);
            if (*field_slots[f])
            {
                BindTextboxDynamic(*field_slots[f], s_fields[f].type, s_fields[f].precision,
                                   StateManager_QueryMaterialField, StateManager_WriteMaterialField,
                                   MAT_KEY(slot, s_fields[f].item));
            }
        }

        static const struct
        {
            const char *suffix;
            int item;
        } s_chips[] = {
            {"stretch", MAT_ITEM_STRETCH}, {"tile", MAT_ITEM_TILE}, {"wrap", MAT_ITEM_WRAP},
            {"top", MAT_ITEM_TOP},         {"all_walls", MAT_ITEM_ALL_WALLS},
        };
        for (size_t c = 0; c < ARRAY_COUNT(s_chips); c++)
        {
            snprintf(id, sizeof id, "sm_mat_slot%d_%s", slot, s_chips[c].suffix);
            UIElement *chip = StateManager_Find(root, id);
            if (!chip)
            {
                continue;
            }
            chip->on_click = HandleMaterialChipClick;
            chip->interaction_user_data = (void *)(intptr_t)MAT_KEY(slot, s_chips[c].item);
            Binding binding = {
                .source = { .kind = BIND_SRC_QUERY, .value_type = BIND_INT,
                            .query = StateManager_QueryMaterialChip, .query_key = MAT_KEY(slot, s_chips[c].item)},
            };
            chip->data.button.binding = Binding_Create(binding);
        }

        snprintf(id, sizeof id, "sm_mat_slot%d_remove", slot);
        UIElement *remove = StateManager_Find(root, id);
        if (remove)
        {
            remove->on_click = HandleMaterialRemoveSlotClick;
            remove->interaction_user_data = (void *)(intptr_t)slot;
        }
    }
    // LOOK: the entity's base fill and outline colours (colour text fields).
    s_sm_ui.look_fill_tbox = StateManager_Find(root, "sm_look_fill");
    s_sm_ui.look_line_tbox = StateManager_Find(root, "sm_look_line");
    BindTextboxDynamic(s_sm_ui.look_fill_tbox, BIND_STRING, 0, StateManager_QueryLookField, StateManager_WriteLookField,
                       LOOK_FIELD_FILL);
    BindTextboxDynamic(s_sm_ui.look_line_tbox, BIND_STRING, 0, StateManager_QueryLookField, StateManager_WriteLookField,
                       LOOK_FIELD_LINE);
    s_sm_ui.look_line_width_tbox = StateManager_Find(root, "sm_look_line_width");
    BindTextboxDynamic(s_sm_ui.look_line_width_tbox, BIND_FLOAT, 1, StateManager_QueryLookNumber,
                       StateManager_WriteLookNumber, LOOK_NUMBER_LINE_WIDTH);
    s_sm_ui.look_emissive_tbox = StateManager_Find(root, "sm_look_emissive");
    BindTextboxDynamic(s_sm_ui.look_emissive_tbox, BIND_FLOAT, 2, StateManager_QueryLookNumber,
                       StateManager_WriteLookNumber, LOOK_NUMBER_EMISSIVE);

    s_sm_ui.material_add_button = StateManager_Find(root, "sm_mat_add_slot");
    if (s_sm_ui.material_add_button)
    {
        s_sm_ui.material_add_button->on_click = HandleMaterialAddSlotClick;
    }
    // The LIGHT card (a point light): its chips and fields act on the selected entity.
    ComponentCards_BindLight(root, "StateManager", "sm_light_", ComponentCards_AddTarget(StateManager_CardTarget),
                             s_sm_ui.light_fields);
    // Extrusion fields: query/write pairs over the selected object's extrusion (height, top scale, segments).
    static const struct
    {
        UIElement **tbox;
        const char *id;
        BindingValueType type;
        int precision;
        int key;
    } s_extrusion_fields[] = {
        {&s_sm_ui.extrusion_height_tbox, "sm_extrusion_height", BIND_FLOAT, 2, EXTRUSION_FIELD_HEIGHT},
        {&s_sm_ui.extrusion_top_scale_tbox, "sm_extrusion_top_scale", BIND_FLOAT, 2, EXTRUSION_FIELD_TOP_SCALE},
        {&s_sm_ui.extrusion_segments_tbox, "sm_extrusion_segments", BIND_INT, 0, EXTRUSION_FIELD_SEGMENTS},
    };
    for (size_t i = 0; i < ARRAY_COUNT(s_extrusion_fields); i++)
    {
        *s_extrusion_fields[i].tbox = StateManager_Find(root, s_extrusion_fields[i].id);
        if (*s_extrusion_fields[i].tbox)
        {
            BindTextboxDynamic(*s_extrusion_fields[i].tbox, s_extrusion_fields[i].type, s_extrusion_fields[i].precision,
                               StateManager_QueryExtrusionField, StateManager_WriteExtrusionField,
                               s_extrusion_fields[i].key);
        }
    }

    // Profile chips: the profile rides in interaction_user_data and keys the query, like the aim-mode chips.
    static const struct
    {
        const char *id;
        ExtrusionProfile profile;
    } s_profile_chips[] = {
        {"sm_extrusion_box", EXTRUSION_PROFILE_BOX},
        {"sm_extrusion_taper", EXTRUSION_PROFILE_TAPER},
        {"sm_extrusion_dome", EXTRUSION_PROFILE_DOME},
        {"sm_extrusion_sphere", EXTRUSION_PROFILE_SPHERE},
    };
    for (size_t i = 0; i < ARRAY_COUNT(s_profile_chips); i++)
    {
        UIElement *chip = StateManager_Find(root, s_profile_chips[i].id);
        if (!chip)
        {
            continue;
        }
        chip->on_click = HandleExtrusionProfileClick;
        chip->interaction_user_data = (void *)(intptr_t)s_profile_chips[i].profile;
        Binding binding = {
            .source = { .kind = BIND_SRC_QUERY, .value_type = BIND_INT,
                        .query = StateManager_QueryExtrusionProfile, .query_key = (int)s_profile_chips[i].profile},
        };
        chip->data.button.binding = Binding_Create(binding);
    }

    // UPRIGHT chip: amber while the primary entity's sprite stands up (query source); the click
    // handler owns the write, exactly like the aim-mode chips.
    UIElement *upright_chip = StateManager_Find(root, "sm_sprite_upright");
    if (upright_chip)
    {
        upright_chip->on_click = HandleSpriteUprightClick;
        Binding binding = {
            .source = { .kind = BIND_SRC_QUERY, .value_type = BIND_INT,
                        .query = StateManager_QuerySpriteUpright, .query_key = 0},
        };
        upright_chip->data.button.binding = Binding_Create(binding);
    }

    // MESH card: the Y UP chip (amber while the mesh is y-up, the click flips it, as the UPRIGHT chip) and FIT.
    UIElement *y_up_chip = StateManager_Find(root, "sm_mesh_y_up");
    if (y_up_chip)
    {
        y_up_chip->on_click = HandleMeshYUpClick;
        Binding binding = {
            .source = { .kind = BIND_SRC_QUERY, .value_type = BIND_INT,
                        .query = StateManager_QueryMeshYUp, .query_key = 0},
        };
        y_up_chip->data.button.binding = Binding_Create(binding);
    }
    // SHAPE view: the Pieces card's chips (chosen piece, its shape; amber from query sources, the clicks own the
    // writes) and its ADD / REMOVE buttons.
    s_sm_pieces_card = StateManager_Find(root, "sm_pieces");
    for (int i = 0; i < BODY3D_MAX_EDIT_PIECES; i++)
    {
        char id[24];
        snprintf(id, sizeof id, "sm_piece_chip%d", i);
        UIElement *chip = StateManager_Find(root, id);
        s_sm_piece_chips[i] = chip;
        if (chip)
        {
            chip->on_click = HandlePieceChipClick;
            chip->interaction_user_data = (void *)(intptr_t)i;
            Binding binding = {.source = {.kind = BIND_SRC_QUERY, .value_type = BIND_INT,
                                          .query = StateManager_QueryPieceChip, .query_key = i}};
            chip->data.button.binding = Binding_Create(binding);
        }
    }
    static const struct
    {
        const char *id;
        Body3dShape shape;
    } s_piece_shape_chips[] = {
        {"sm_piece_shape_sphere", BODY3D_SHAPE_SPHERE},
        {"sm_piece_shape_box", BODY3D_SHAPE_BOX},
        {"sm_piece_shape_hull", BODY3D_SHAPE_HULL},
        {"sm_piece_shape_convex", BODY3D_SHAPE_CONVEX},
    };
    for (size_t i = 0; i < ARRAY_COUNT(s_piece_shape_chips); i++)
    {
        UIElement *chip = StateManager_Find(root, s_piece_shape_chips[i].id);
        if (chip)
        {
            chip->on_click = HandlePieceShapeClick;
            chip->interaction_user_data = (void *)(intptr_t)s_piece_shape_chips[i].shape;
            Binding binding = {.source = {.kind = BIND_SRC_QUERY, .value_type = BIND_INT,
                                          .query = StateManager_QueryPieceShapeChip,
                                          .query_key = (int)s_piece_shape_chips[i].shape}};
            chip->data.button.binding = Binding_Create(binding);
        }
    }
    // The Corners card: its rows (bound by name, sm.body.cornerN, with a vector's usual two decimals) and buttons.
    s_sm_corners_card = StateManager_Find(root, "sm_corners");
    s_sm_vertices_card = StateManager_Find(root, "col_corners");
    s_sm_geo_summary_card = StateManager_Find(root, "geo_summary");
    s_sm_look_vertices_card = StateManager_Find(root, "geo_vertices");
    for (int i = 0; i < BODY3D_MAX_CONVEX_POINTS; i++)
    {
        char id[24];
        snprintf(id, sizeof id, "sm_corner%d", i);
        s_sm_corner_rows[i] = StateManager_Find(root, id);
    }
    UIElement *add_corner = StateManager_Find(root, "sm_corner_add");
    if (add_corner)
    {
        add_corner->on_click = HandleCornerAddClick;
    }
    UIElement *remove_corner = StateManager_Find(root, "sm_corner_remove");
    if (remove_corner)
    {
        remove_corner->on_click = HandleCornerRemoveClick;
    }
    UIElement *add_piece = StateManager_Find(root, "sm_piece_add");
    if (add_piece)
    {
        add_piece->on_click = HandlePieceAddClick;
    }
    UIElement *remove_piece = StateManager_Find(root, "sm_piece_remove");
    if (remove_piece)
    {
        remove_piece->on_click = HandlePieceRemoveClick;
    }

    // The 2D Collider pieces card: its chips, shape chips, buttons and the three fields to lock.
    s_sm_pieces2d_card = StateManager_Find(root, "sm_pieces2d");
    for (int i = 0; i < MAX_COLLIDER_PIECES; i++)
    {
        char id[28];
        snprintf(id, sizeof id, "sm_piece2d_chip%d", i);
        UIElement *chip = StateManager_Find(root, id);
        s_sm_piece2d_chips[i] = chip;
        if (chip)
        {
            chip->on_click = HandlePiece2dChipClick;
            chip->interaction_user_data = (void *)(intptr_t)i;
            Binding binding = {.source = {.kind = BIND_SRC_QUERY, .value_type = BIND_INT,
                                          .query = StateManager_QueryPiece2dChip, .query_key = i}};
            chip->data.button.binding = Binding_Create(binding);
        }
    }
    static const struct
    {
        const char *id;
        Piece2dShape shape;
    } s_piece2d_shape_chips[] = {
        {"sm_piece2d_shape_box", PIECE2D_BOX},
        {"sm_piece2d_shape_circle", PIECE2D_CIRCLE},
        {"sm_piece2d_shape_polygon", PIECE2D_POLYGON},
    };
    for (size_t i = 0; i < ARRAY_COUNT(s_piece2d_shape_chips); i++)
    {
        UIElement *chip = StateManager_Find(root, s_piece2d_shape_chips[i].id);
        if (chip)
        {
            chip->on_click = HandlePiece2dShapeClick;
            chip->interaction_user_data = (void *)(intptr_t)s_piece2d_shape_chips[i].shape;
            Binding binding = {.source = {.kind = BIND_SRC_QUERY, .value_type = BIND_INT,
                                          .query = StateManager_QueryPiece2dShapeChip,
                                          .query_key = (int)s_piece2d_shape_chips[i].shape}};
            chip->data.button.binding = Binding_Create(binding);
        }
    }
    static const struct
    {
        const char *id;
        void (*on_click)(UIElement *);
    } s_piece2d_buttons[] = {
        {"sm_piece2d_add", HandlePiece2dAddClick},
        {"sm_piece2d_remove", HandlePiece2dRemoveClick},
        {"sm_piece2d_fit", HandlePiece2dFitClick},
    };
    for (size_t i = 0; i < ARRAY_COUNT(s_piece2d_buttons); i++)
    {
        UIElement *button = StateManager_Find(root, s_piece2d_buttons[i].id);
        if (button)
        {
            button->on_click = s_piece2d_buttons[i].on_click;
        }
    }
    s_sm_piece2d_fields[0] = StateManager_Find(root, "sm_piece2d_size");
    s_sm_piece2d_fields[1] = StateManager_Find(root, "sm_piece2d_offset");
    s_sm_piece2d_fields[2] = StateManager_Find(root, "sm_piece2d_turn");

    UIElement *play_chip = StateManager_Find(root, "sm_mesh_play");
    if (play_chip)
    {
        play_chip->on_click = HandleMeshPlayClick;
        Binding binding = {
            .source = { .kind = BIND_SRC_QUERY, .value_type = BIND_INT,
                        .query = StateManager_QueryMeshPlaying, .query_key = 0},
        };
        play_chip->data.button.binding = Binding_Create(binding);
    }
    // The COMP MATTER card's material buttons (matter_fields.h).
    static const struct
    {
        const char *id;
        void (*on_click)(UIElement *);
    } s_matter_material_buttons[] = {
        {"sm_matter_material_prev", HandleMatterMaterialPrevClick},
        {"sm_matter_material_next", HandleMatterMaterialNextClick},
        {"sm_matter_material_add", HandleMatterMaterialAddClick},
        {"sm_matter_material_remove", HandleMatterMaterialRemoveClick},
        {"sm_matter_material_fill", HandleMatterMaterialFillClick},
    };
    for (size_t i = 0; i < ARRAY_COUNT(s_matter_material_buttons); i++)
    {
        UIElement *button = StateManager_Find(root, s_matter_material_buttons[i].id);
        if (button)
        {
            button->on_click = s_matter_material_buttons[i].on_click;
        }
    }
    UIElement *fit_button = StateManager_Find(root, "sm_mesh_fit");
    if (fit_button)
    {
        fit_button->on_click = HandleMeshFitClick;
    }
    // The COLLIDER view's copy of the same FIT (shown with a mesh), so the collider can be refitted where it is edited.
    s_sm_piece_fit_mesh_button = StateManager_Find(root, "sm_piece_fit_mesh");
    if (s_sm_piece_fit_mesh_button)
    {
        s_sm_piece_fit_mesh_button->on_click = HandleMeshFitClick;
    }

    // Aim-mode chips: the mode rides in interaction_user_data and a query source (keyed on the mode)
    // colours the active chip amber, exactly as the flag chips do (the click handler owns the write).
    static const struct
    {
        const char *id;
        LauncherAimMode mode;
    } s_launcher_mode_chips[] = {
        {"sm_launcher_mode_local", LAUNCHER_AIM_LOCAL},
        {"sm_launcher_mode_cursor", LAUNCHER_AIM_CURSOR},
        {"sm_launcher_mode_target", LAUNCHER_AIM_TARGET},
    };
    for (size_t i = 0; i < ARRAY_COUNT(s_launcher_mode_chips); i++)
    {
        UIElement *chip = StateManager_Find(root, s_launcher_mode_chips[i].id);
        if (!chip)
        {
            continue;
        }
        chip->on_click = HandleLauncherModeClick;
        chip->interaction_user_data = (void *)(intptr_t)s_launcher_mode_chips[i].mode;
        Binding binding = {
            .source = { .kind = BIND_SRC_QUERY, .value_type = BIND_INT,
                        .query = StateManager_QueryLauncherMode,
                        .query_key = (int)s_launcher_mode_chips[i].mode},
        };
        chip->data.button.binding = Binding_Create(binding);
    }

    // --- Component property textboxes + their String64 display buffers ---
    // The String64 is the inline data.textbox.text buffer the field draws; the former
    // field-spec out-param captured exactly that address.
    // Portal cooldown is EDITABLE (io="safe" in the markup): bind it dynamically with a
    // query SOURCE + write SINK, so commits write back to the
    // selected object's portal->cooldown_frames. The target is reached via the selection ->
    // attached portal (can go stale), so a dynamic query/write pair is used rather than an
    // address binding. The binding owns the displayed value, so the per-frame refresh never blits it.
    s_sm_ui.comp_portal_cooldown_tbox = StateManager_Find(root, "sm_portal_cooldown");
    if (s_sm_ui.comp_portal_cooldown_tbox)
    {
        BindTextboxDynamic(s_sm_ui.comp_portal_cooldown_tbox, BIND_INT, 0,
                           StateManager_QueryPortalField, StateManager_WritePortalField, PORTAL_FIELD_COOLDOWN);
    }

    // Portal Dest. is EDITABLE (io="safe"): same dynamic query/write pattern as cooldown. The
    // query reads portal->portal_destination_id and the write commits the entered entity id to
    // the selected object's portal. Binding-owned display, so no String64 and no refresh blit.
    s_sm_ui.comp_portal_target_tbox = StateManager_Find(root, "sm_portal_target_id");
    if (s_sm_ui.comp_portal_target_tbox)
    {
        BindTextboxDynamic(s_sm_ui.comp_portal_target_tbox, BIND_INT, 0,
                           StateManager_QueryPortalField, StateManager_WritePortalField, PORTAL_FIELD_DESTINATION);
    }
    s_sm_ui.comp_portal_entrant_roles_tbox = StateManager_Find(root, "sm_portal_roles");
    if (s_sm_ui.comp_portal_entrant_roles_tbox)
    {
        s_sm_ui.comp_portal_entrant_roles_str = &s_sm_ui.comp_portal_entrant_roles_tbox->data.textbox.text;
    }
    s_sm_ui.comp_relation_type_tbox = StateManager_Find(root, "sm_relation_type");
    if (s_sm_ui.comp_relation_type_tbox)
    {
        s_sm_ui.comp_relation_type_str = &s_sm_ui.comp_relation_type_tbox->data.textbox.text;
    }

    // --- COMP view: sections, bodies and Available rows, found through the id family table ---
    StateManager_RegisterComponentSections(root);

    // --- Flag buttons: acquire + wire handler + user_data + query SOURCE per family ---
    PanelShared_WireFlags(root, s_sm_flags.entity_role, ARRAY_COUNT(s_sm_flags.entity_role), FLAG_FAMILY_ROLE);
    PanelShared_WireFlags(root, s_sm_flags.entity_capability, ARRAY_COUNT(s_sm_flags.entity_capability), FLAG_FAMILY_CAPABILITY);
    PanelShared_WireFlags(root, s_sm_flags.entity_constraint, ARRAY_COUNT(s_sm_flags.entity_constraint), FLAG_FAMILY_CONSTRAINT);
    PanelShared_WireFlags(root, s_sm_flags.entity_status, ARRAY_COUNT(s_sm_flags.entity_status), FLAG_FAMILY_STATUS);
    PanelShared_WireFlags(root, s_sm_flags.collision_role_mask, ARRAY_COUNT(s_sm_flags.collision_role_mask), FLAG_FAMILY_COLLISION_MASK);

    // --- DELETE: C-wired (deferred command-queue delete of the primary entity); no action= in the XML ---
    s_sm_ui.delete_button = StateManager_Find(root, "sm_delete");
    if (s_sm_ui.delete_button)
    {
        s_sm_ui.delete_button->on_click = HandleEntityDeleteClick;
    }

    // --- SAVE AS PREFAB: C-wired like DELETE; the card is shown while something is selected ---
    s_sm_ui.prefab_card = StateManager_Find(root, "prefab_card");
    s_sm_ui.prefab_save_button = StateManager_Find(root, "sm_prefab_save");
    if (s_sm_ui.prefab_save_button)
    {
        s_sm_ui.prefab_save_button->on_click = HandleSavePrefabClick;
    }
    // --- GEOMETRY view: vertex-count readout + fixed vertex-row pool. The row ids are a dense
    //     "geo_vertexN" sequence, so format them in a loop with a small stack buffer rather than a
    //     64-entry id table. Every pointer is null-guarded by RefreshGeometryView. ---
    s_sm_ui.geo_vertex_count_tbox = StateManager_Find(root, "geo_vertex_count");
    for (int i = 0; i < STATE_MANAGER_GEOMETRY_ROW_COUNT; i++)
    {
        char id[24];
        snprintf(id, sizeof(id), "geo_vertex%d", i);
        s_sm_ui.geo_vertex_tbox[i] = StateManager_Find(root, id); // COLLIDER view: the chosen piece's corners
        snprintf(id, sizeof(id), "look_vertex%d", i);
        s_sm_ui.look_vertex_tbox[i] = StateManager_Find(root, id); // LOOK view: the outline
    }
    // --- ANCESTRY view: the dense "ancestry_lineN" slot pool, enabled per chain length. ---
    for (int i = 0; i < STATE_MANAGER_ANCESTRY_LINE_COUNT; i++)
    {
        char id[24];
        snprintf(id, sizeof(id), "ancestry_line%d", i);
        s_sm_ui.ancestry_line_tbox[i] = StateManager_Find(root, id);
    }
}

// ============================================================================
// View Refresh
// ============================================================================
// (The views come from state_manager.xml; the pointers/handlers are re-acquired in
// StateManager_RegisterElements.)

// Populate the portal and relation value fields from the primary entity. Portal field visibility is
// owned by the PORTAL body of the COMP view; the relation line (TREE view) hides itself when absent.
static void RefreshComponentsSection(const Newtonoid2d *object)
{
    bool is_valid = (object != NULL && object->id != INVALID_ENTITY_ID);

    if (!is_valid)
    {
        ClearString64(s_sm_ui.comp_portal_entrant_roles_str);
        ClearString64(s_sm_ui.comp_relation_type_str);
        // The TREE "Relation: -" line covers the empty state, so hide the relation row.
        SetParentEnabledState(s_sm_ui.comp_relation_type_tbox, false);
        return; // No components to populate.
    }

    EntityDescription desc = EntityRegistry_Describe(object);

    // Populate portal component fields if attached.
    PortalComponent *portal = (PortalComponent *)desc.components[ENTITY_COMPONENT_PORTAL];
    if (portal)
    {
        if (s_sm_ui.comp_portal_entrant_roles_str)
        {
            UpdateString64(s_sm_ui.comp_portal_entrant_roles_str->string, "%d", portal->entrant_roles);
        }
    }
    else
    {
        ClearString64(s_sm_ui.comp_portal_entrant_roles_str);
    }

    // Toggle Relation property field row visibility
    bool has_relation = (desc.components[ENTITY_COMPONENT_RELATION] != NULL);
    SetParentEnabledState(s_sm_ui.comp_relation_type_tbox, has_relation);

    // Populate relation component fields if attached.
    RelationComponent *relation = (RelationComponent *)desc.components[ENTITY_COMPONENT_RELATION];
    if (relation)
    {
        if (s_sm_ui.comp_relation_type_str)
        {
            UpdateString64(s_sm_ui.comp_relation_type_str->string, "%s", RelationType_ToString(relation->type));
        }
    }
    else
    {
        ClearString64(s_sm_ui.comp_relation_type_str);
    }
}

// Refresh the PHYS/SHAPE/COMP value fields: physics, transform, geometry readouts, gameplay and
// component data. (Header identity is bound separately.)
static void RefreshPhysView(Newtonoid2d *object)
{
    // (Identity now lives in the header, resolved by StateManager_QueryHeader.)
    // The component fields follow the selected id, which is also a 3D body's (its components are keyed by id).
    const EntityId component_id = StateManager_SelectedId();
    HealthComponent *health = (component_id != INVALID_ENTITY_ID) ? EntityRegistry_GetHealth(component_id) : NULL;
    DamageComponent *damage = (component_id != INVALID_ENTITY_ID) ? EntityRegistry_GetDamage(component_id) : NULL;
    ProjectileComponent *projectile = (component_id != INVALID_ENTITY_ID) ? EntityRegistry_GetProjectile(component_id) : NULL;

    // Refresh physics and gameplay numerical fields.
    TextboxField state_fields[] = {
        {s_sm_ui.mass_tbox, FLOAT, object ? (void *)&object->mass : NULL, 2, UI_NO_VALUE_TEXT},
        {s_sm_ui.restitution_tbox, FLOAT, object ? (void *)&object->restitution : NULL, 2, UI_NO_VALUE_TEXT},
        {s_sm_ui.friction_tbox, FLOAT, object ? (void *)&object->friction : NULL, 2, UI_NO_VALUE_TEXT},
        {s_sm_ui.pos_tl_tbox, VECTOR2D, object ? (void *)&object->bounds_origin : NULL, 0, UI_NO_VALUE_TEXT},
        {s_sm_ui.accel_tbox, VECTOR2D, object ? (void *)&object->acceleration : NULL, 0, UI_NO_VALUE_TEXT},
        {s_sm_ui.moment_tbox, VECTOR2D, object ? (void *)&object->momentum : NULL, 0, UI_NO_VALUE_TEXT},
        {s_sm_ui.angular_velocity_tbox, FLOAT, object ? (void *)&object->angular_velocity : NULL, 2, UI_NO_VALUE_TEXT},
        {s_sm_ui.gravity_scale_tbox, FLOAT, object ? (void *)&object->gravity_scale : NULL, 2, UI_NO_VALUE_TEXT},
        {s_sm_ui.angular_acceleration_tbox, FLOAT, object ? (void *)&object->angular_acceleration : NULL, 2, UI_NO_VALUE_TEXT},

        {s_sm_ui.health_tbox, FLOAT, health ? (void *)&health->current_health : NULL, 2, UI_NO_VALUE_TEXT},
        {s_sm_ui.max_health_tbox, FLOAT, health ? (void *)&health->max_health : NULL, 2, UI_NO_VALUE_TEXT},
        {s_sm_ui.damage_tbox, FLOAT, damage ? (void *)&damage->amount : NULL, 2, UI_NO_VALUE_TEXT},
        {s_sm_ui.projectile_owner_tbox, INT, projectile ? (void *)&projectile->owner_id : NULL, 0, UI_NO_VALUE_TEXT},
        {s_sm_ui.projectile_pierce_tbox, INT, projectile ? (void *)&projectile->pierce_remaining : NULL, 0, UI_NO_VALUE_TEXT},
        {s_sm_ui.projectile_lifetime_tbox, FLOAT, projectile ? (void *)&projectile->lifetime_remaining : NULL, 2, UI_NO_VALUE_TEXT},
    };
    RefreshTextboxFields(state_fields, ARRAY_COUNT(state_fields));

    // Refresh geometry fields, synchronising object rotation when valid. With no object every
    // field gets a NULL source and shows the "-" placeholder. The rotation field keeps precision 0 in that case,
    // as before.
    if (object)
    {
        SyncNewtonoidRotation(object);
    }
    TextboxField geometry_fields[] = {
        {s_sm_ui.rotation_tbox, FLOAT, object ? (void *)&object->rotation : NULL, object ? 3 : 0, UI_NO_VALUE_TEXT},
        {s_sm_ui.basis_u_tbox, VECTOR2D, object ? (void *)&object->local_axis_x : NULL, 0, UI_NO_VALUE_TEXT},
        {s_sm_ui.basis_v_tbox, VECTOR2D, object ? (void *)&object->local_axis_y : NULL, 0, UI_NO_VALUE_TEXT},
        {s_sm_ui.geometry_center_tbox, VECTOR2D, object ? (void *)&object->local_geometry_center : NULL, 0, UI_NO_VALUE_TEXT},
    };
    RefreshTextboxFields(geometry_fields, ARRAY_COUNT(geometry_fields));

    // The dynamically bound fields (portal cooldown / destination, launcher fields) keep their last value
    // when the binding query returns nothing, so write the placeholder by hand while nothing is
    // selected. They are locked then, so no edit can be in progress; the binding pull restores the
    // real value as soon as an entity (with that component) is selected.
    if (component_id == INVALID_ENTITY_ID)
    {
        WriteTextboxText(s_sm_ui.comp_portal_cooldown_tbox, UI_NO_VALUE_TEXT);
        WriteTextboxText(s_sm_ui.comp_portal_target_tbox, UI_NO_VALUE_TEXT);
        WriteTextboxText(s_sm_ui.projectile_template_tbox, UI_NO_VALUE_TEXT);
        UIElement *launcher_fields[] = {
            s_sm_ui.launcher_angle_tbox, s_sm_ui.launcher_muzzle_tbox, s_sm_ui.launcher_cooldown_tbox,
            s_sm_ui.launcher_recoil_tbox, s_sm_ui.launcher_energy_tbox, s_sm_ui.launcher_speed_tbox,
            s_sm_ui.launcher_template_tbox, s_sm_ui.launcher_template_name_tbox, s_sm_ui.launcher_target_tbox,
            s_sm_ui.launcher_elevation_tbox};
        for (size_t i = 0; i < ARRAY_COUNT(launcher_fields); i++)
        {
            WriteTextboxText(launcher_fields[i], UI_NO_VALUE_TEXT);
        }
        WriteTextboxText(s_sm_ui.sprite_size_tbox, UI_NO_VALUE_TEXT);
        WriteTextboxText(s_sm_ui.sprite_offset_tbox, UI_NO_VALUE_TEXT);
        WriteTextboxText(s_sm_ui.sprite_texture_tbox, UI_NO_VALUE_TEXT);
        for (int slot = 0; slot < MATERIAL_MAX_SLOTS; slot++)
        {
            WriteTextboxText(s_sm_ui.material_texture_tbox[slot], UI_NO_VALUE_TEXT);
            WriteTextboxText(s_sm_ui.material_tile_size_tbox[slot], UI_NO_VALUE_TEXT);
            WriteTextboxText(s_sm_ui.material_walls_tbox[slot], UI_NO_VALUE_TEXT);
            WriteTextboxText(s_sm_ui.material_colour_tbox[slot], UI_NO_VALUE_TEXT);
            WriteTextboxText(s_sm_ui.material_tint_tbox[slot], UI_NO_VALUE_TEXT);
        }
        WriteTextboxText(s_sm_ui.look_fill_tbox, UI_NO_VALUE_TEXT);
        WriteTextboxText(s_sm_ui.look_line_tbox, UI_NO_VALUE_TEXT);
        WriteTextboxText(s_sm_ui.look_line_width_tbox, UI_NO_VALUE_TEXT);
        WriteTextboxText(s_sm_ui.look_emissive_tbox, UI_NO_VALUE_TEXT);
        WriteTextboxText(s_sm_ui.extrusion_height_tbox, UI_NO_VALUE_TEXT);
        WriteTextboxText(s_sm_ui.extrusion_top_scale_tbox, UI_NO_VALUE_TEXT);
        WriteTextboxText(s_sm_ui.extrusion_segments_tbox, UI_NO_VALUE_TEXT);
        for (int i = 0; i < COMPONENT_CARD_LIGHT_FIELDS; i++)
        {
            WriteTextboxText(s_sm_ui.light_fields[i], UI_NO_VALUE_TEXT);
        }
    }

    // Material: show one card per existing slot, and ADD SLOT while there is room for another.
    const MaterialComponent *material = (component_id != INVALID_ENTITY_ID) ? EntityRegistry_GetMaterial(component_id) : NULL;
    int material_slots = material ? material->slot_count : 0;
    for (int slot = 0; slot < MATERIAL_MAX_SLOTS; slot++)
    {
        SetEnabledState(s_sm_ui.material_slot[slot], slot < material_slots);
    }
    SetEnabledState(s_sm_ui.material_add_button, material && material_slots < MATERIAL_MAX_SLOTS);

    // Refresh the component value fields (portal, relation).
    RefreshComponentsSection(object);
}

// (The ATTRI view needs no refresh function: its flag-button ON/OFF labels are driven entirely by
// the generic refresh walk via each button's query-source Binding.)

// Show a header action pair as ADD (amber) or REMOVE (danger): caption, palette colours and the
// caption-derived button width (the toggle to its left fills the rest of the row). Colours come from the shared palette,
// never literals. A no-op when the state is unchanged, so nothing is rewritten per frame.
static void StateManager_SetActionState(StateManagerActionPair *pair, bool remove)
{
    int wanted = remove ? SM_ACTION_REMOVE : SM_ACTION_ADD;
    if (!pair->button || pair->state == wanted)
    {
        return;
    }
    pair->state = wanted;

    PanelShared_SetButtonText(pair->button, remove ? "REMOVE" : "ADD");
    // The button takes the whole DANGER (REMOVE) or ACTIVE (ADD) role: fill, border and paired text.
    UIElement_ApplyRoleColours(pair->button, state_manager_panel->palette,
                               remove ? UI_ROLE_DANGER : UI_ROLE_ACTIVE);

    float action_width = remove ? UI_ACTION_REMOVE_WIDTH_PX : UI_ACTION_ADD_WIDTH_PX;
    pair->button->size.dimensions.x = action_width;
}

// Show or hide a section's body (and its "values: primary only" note, which only multi-select needs).
// When a body that was showing disappears, drop input focus and any half-typed edit so a hidden field
// cannot keep receiving keys.
static void StateManager_ShowSectionBody(StateManagerComponentSection *section, bool visible, bool show_note)
{
    SetEnabledState(section->body, visible);
    SetEnabledState(section->note, visible && show_note);
    if (section->body_was_shown && !visible)
    {
        ResetUIInputState();
    }
    section->body_was_shown = visible;
}

// Refresh the COMP view: the four attachable components in two fixed halves (Attached, Available).
// Every type has a card in both halves in the markup; this only enables one of the two.
//  * Membership is read live from the tally each frame (ATTACHED when any selected entity has the
//    type), so ADD / REMOVE moves the card between halves at once, in the same fixed slot.
//  * The attached card's caption, count, arrow, action button and body visibility come from the same
//    tally, so the button always tells the truth about the next click.
// With no entity selected every card is hidden and both empty-state lines are shown.
static void RefreshComponentsView(EntityId object_id)
{
    if (object_id == INVALID_ENTITY_ID)
    {
        for (size_t i = 0; i < ARRAY_COUNT(s_sm_ui.comp_sections); i++)
        {
            StateManagerComponentSection *section = &s_sm_ui.comp_sections[i];
            SetEnabledState(section->section, false);
            SetEnabledState(section->avail_row, false);
            if (section->body)
            {
                StateManager_ShowSectionBody(section, false, false);
            }
        }
        // Both halves show their empty-state lines; no card means no ADD / REMOVE button either.
        SetEnabledState(s_sm_ui.comp_attached_empty, true);
        SetEnabledState(s_sm_ui.comp_avail_empty, true);
        return;
    }

    int attached_count = 0;
    int available_count = 0;
    for (size_t i = 0; i < ARRAY_COUNT(s_sm_ui.comp_sections); i++)
    {
        StateManagerComponentSection *section = &s_sm_ui.comp_sections[i];

        // Live state: the same tally and predicate the click handler uses (all on -> REMOVE).
        FlagTally tally = StateManager_TallyComponent(section->type);
        bool attached = tally.on > 0;
        bool all_on = (PanelShared_TriState(tally.applicable, tally.on) == 1);
        bool multi = tally.applicable > 1;
        // A type that applies to none of the selection (a ROTOR for a lone 3D body) shows neither card.
        bool applicable = tally.applicable > 0;

        // Exactly one of the two cards is shown for each applicable type.
        SetEnabledState(section->section, attached);
        SetEnabledState(section->avail_row, applicable && !attached);
        available_count += (applicable && !attached) ? 1 : 0;

        if (!attached)
        {
            if (section->body)
            {
                StateManager_ShowSectionBody(section, false, false);
            }
            continue;
        }
        attached_count++;

        // ATTACHED: header row, plus the body when it has fields, the primary has the component and
        // the card is expanded. Values shown in the body are the primary's.
        bool expandable = section->body && EntityRegistry_HasComponent(object_id, section->type);
        // The fold mark is drawn (ui_icons.c) in the caption's first two character cells, left free by its two
        // leading spaces; a card with nothing to show has no mark.
        const char *arrow = "  ";
        if (section->header.lead)
        {
            section->header.lead->on_draw =
                !expandable ? NULL : (section->expanded ? UIIcon_DrawFoldOpen : UIIcon_DrawFoldClosed);
        }
        char caption[48];
        if (multi)
        {
            snprintf(caption, sizeof(caption), "%s%s %d/%d", arrow, ComponentCards_TypeName(section->type),
                     tally.on, tally.applicable);
        }
        else
        {
            snprintf(caption, sizeof(caption), "%s%s", arrow, ComponentCards_TypeName(section->type));
        }
        PanelShared_SetButtonText(section->header.lead, caption);
        StateManager_SetActionState(&section->header, all_on);

        if (section->body)
        {
            StateManager_ShowSectionBody(section, expandable && section->expanded, multi);
        }
    }

    // Empty-state lines for a half with no cards.
    SetEnabledState(s_sm_ui.comp_attached_empty, attached_count == 0);
    SetEnabledState(s_sm_ui.comp_avail_empty, available_count == 0);
}
// Show `shown` (clamped to the pool) of a vector2 row pool `rows` with the values `verts` (NULL: none shown), and
// hide the rest. `rows_enabled` remembers how many may be shown, so only rows shown last frame are disabled again.
// Each row binds to its vector's address, so `verts` must outlive the frame.
static void RefreshVertexRows(UIElement *const *rows, int *rows_enabled, const Vector2d *verts, int shown)
{
    shown = (shown > STATE_MANAGER_GEOMETRY_ROW_COUNT) ? STATE_MANAGER_GEOMETRY_ROW_COUNT : (shown < 0 ? 0 : shown);
    for (int i = 0; i < STATE_MANAGER_GEOMETRY_ROW_COUNT; i++)
    {
        UIElement *row = rows[i];
        if (!row)
        {
            continue;
        }
        if (i < shown && verts)
        {
            TextboxField f[] = {
                {row, VECTOR2D, (void *)&verts[i], 0, NULL},
            };
            RefreshTextboxFields(f, ARRAY_COUNT(f));
            SetParentEnabledState(row, true);
        }
        else if (i < *rows_enabled)
        {
            // Only a row that was shown last frame needs disabling now; the rest already are.
            SetParentEnabledState(row, false);
        }
    }
    *rows_enabled = verts ? shown : 0;
}

// Refresh the LOOK view: the Look card (what the entity is drawn as, a bound readout) and, for a 2D entity, its
// outline: the surface-vector count and each LOCAL vertex (surface.surface_vectors, the same LArray the in-world
// editor drags while this tab is open). A 3D body has no outline to list, so the Surface and Vertices cards hide.
static void RefreshLookView(const Newtonoid2d *object)
{
    const bool outline = !Body3dFields_SelectedBody() && object != NULL && object->id != INVALID_ENTITY_ID;
    SetEnabledState(s_sm_geo_summary_card, outline);
    SetEnabledState(s_sm_look_vertices_card, outline);
    int count = outline ? (int)object->surface.surface_vectors.count : 0;
    TextboxField count_field[] = {
        {s_sm_ui.geo_vertex_count_tbox, INT, outline ? (void *)&count : NULL, 0, UI_NO_VALUE_TEXT},
    };
    RefreshTextboxFields(count_field, ARRAY_COUNT(count_field));
    RefreshVertexRows(s_sm_ui.look_vertex_tbox, &s_sm_look_rows_enabled,
                      outline ? (const Vector2d *)object->surface.surface_vectors.items : NULL, count);
}

// Refresh the COLLIDER view: the selected 3D body's Collider pieces card or the 2D entity's, with only as many piece
// chips as it has pieces, and the chosen piece's corners: a convex piece's 3D corners (Corners card), else the Piece
// corners card lists a 3D box / hull piece's footprint (Body3d_PieceFootprint, the piece's own x, y) or a 2D POLYGON
// piece's corners (its own axes, from its centre); a piece without outline corners (a sphere, a circle, a box in 2D)
// hides it.
static void RefreshColliderView(const Newtonoid2d *object)
{
    const Body3d *body = Body3dFields_SelectedBody();
    // The Pieces card and only as many piece chips as the body has; its FIT button only with a render mesh.
    SetEnabledState(s_sm_pieces_card, body != NULL);
    for (int i = 0; body && i < BODY3D_MAX_EDIT_PIECES; i++)
    {
        SetEnabledState(s_sm_piece_chips[i], i < body->piece_count);
    }
    const MeshComponent *mesh = (body && body->id != INVALID_ENTITY_ID) ? EntityRegistry_GetMesh(body->id) : NULL;
    SetEnabledState(s_sm_piece_fit_mesh_button, MeshComponent_HasMesh(mesh));
    // A selected 2D entity shows its Collider pieces card and only as many chips as it has pieces. While its chosen
    // piece is a POLYGON, the vertex rows list that piece's corners (its own axes, from its centre) in place of the
    // outline, as a 3D body's rows list its chosen piece's footprint.
    const bool has_pieces2d = !body && object != NULL && object->id != INVALID_ENTITY_ID && object->collider.piece_count > 0;
    SetEnabledState(s_sm_pieces2d_card, has_pieces2d);
    for (int i = 0; has_pieces2d && i < MAX_COLLIDER_PIECES; i++)
    {
        SetEnabledState(s_sm_piece2d_chips[i], i < object->collider.piece_count);
    }
    const Piece2d *chosen2d = has_pieces2d ? &object->collider.pieces[Collider2dFields_SelectedPiece(object)] : NULL;
    const Vector2d *piece_corners = (chosen2d && chosen2d->shape == PIECE2D_POLYGON && chosen2d->first >= 0 &&
                                     chosen2d->first + chosen2d->count <= object->collider.point_count)
                                        ? &object->collider.points[chosen2d->first]
                                        : NULL;
    // A convex chosen piece lists its 3D corners (Corners card) instead of an outline (Vertices card).
    const Body3dPiece *chosen = body ? &body->pieces[Body3dFields_SelectedPiece(body)] : NULL;
    const bool convex = chosen && chosen->shape == BODY3D_SHAPE_CONVEX;
    SetEnabledState(s_sm_corners_card, convex);
    for (int i = 0; convex && i < BODY3D_MAX_CONVEX_POINTS; i++)
    {
        const Body3dConvex *solid = Body3dConvex_Get(chosen->convex); // Its shared solid (body3d.h)
        SetParentEnabledState(s_sm_corner_rows[i], solid && i < solid->point_count);
    }
    // Static: the rows bind to their vector's address (BindTextboxData), so it must outlive this call.
    static Vector2d footprint[BODY3D_MAX_HULL_POINTS];
    const int footprint_count =
        (body && !convex) ? Body3d_PieceFootprint(&body->pieces[Body3dFields_SelectedPiece(body)], footprint) : 0;
    const Vector2d *verts = (footprint_count > 0) ? footprint : piece_corners;
    const int shown = (footprint_count > 0) ? footprint_count : (piece_corners ? chosen2d->count : 0);
    SetEnabledState(s_sm_vertices_card, verts != NULL);
    RefreshVertexRows(s_sm_ui.geo_vertex_tbox, &s_sm_geometry_rows_enabled, verts, shown);
}

// ============================================================================
// Selection-driven layout (header tint, tab row, per-entity views, field lock)
// ============================================================================
// The panel shows the ENTITY members of the SelectionSet only (worlds and cells are edited in the
// World Manager). One entity gets the five-tab row; several get a bulk-edit layout with the
// single-entity tabs hidden; none gets an empty view area. The panel never modifies the set.

// View indices in markup order; option index == view index, which the selector relies on.
enum
{
    SM_VIEW_PHYS = 0,
    SM_VIEW_FLAGS,
    SM_VIEW_COMP,
    SM_VIEW_LOOK,
    SM_VIEW_COLLIDER,
    SM_VIEW_TREE,
};

// Selector callback. Runs for user tab clicks (and the layout's own SelectView, which restores the
// remembered tab afterwards): records the tab and keeps the active-view code in step.
static void StateManager_OnViewSelected(View *view)
{
    ViewHostSystem_HandleViewSelected(view);
    if (s_sm_selector)
    {
        s_sm_entity_tab = (int)s_sm_selector->active_index;
        s_sm_shown_view = s_sm_entity_tab;
    }
}

// Apply everything the entity selection decides: header tint, tab row and shown view, the field
// lock (multi-select or nothing selected) and DELETE's visibility and label. With nothing selected
// the panel keeps its full structure (tabs, views) with "-" placeholders and locked read-only
// fields. Called at the top of every refresh.
static void StateManager_ApplyLayout(void)
{
    if (!state_manager_panel || !s_sm_selector || s_sm_selector->count <= SM_VIEW_TREE)
    {
        return;
    }

    int entity_count = PanelShared_CountKind(TARGET_KIND_ENTITY);
    bool multi = entity_count > 1;
    // A live primary entity exists: a stale ref (deleted or destroyed entity) counts as none.
    bool has_target = StateManager_SelectedId() != INVALID_ENTITY_ID; // A 2D entity or a 3D body
    bool body = has_target && Body3dFields_SelectedBody() != NULL;

    // Re-apply only when an input changed (this runs every frame while an entity is selected, and
    // the layout does string formatting and several enable/disable calls).
    TargetRef primary_ref;
    StateManagerLayoutSignature signature;
    memset(&signature, 0, sizeof(signature)); // Zero the padding too, so the memcmp below is exact.
    signature.entity_count = entity_count;
    signature.primary = PanelShared_PrimaryOfKind(TARGET_KIND_ENTITY, &primary_ref) ? primary_ref.as.entity
                                                                                    : INVALID_ENTITY_ID;
    signature.has_target = has_target;
    if (s_sm_layout_signature_valid && memcmp(&signature, &s_sm_layout_signature, sizeof(signature)) == 0)
    {
        return;
    }
    s_sm_layout_signature = signature;
    s_sm_layout_signature_valid = true;

    // Header tint: amber while several entities are being edited together.
    PanelShared_HeaderSetTint(&s_sm_ui.header, multi);

    // Tab row: always shown. In multi-select the LOOK, COLLIDER and TREE tabs are hidden (single-entity views). The
    // COLLIDER tab edits the pieces an entity or body collides as. A body's FLAGS are the same sets as an entity's.
    (void)body;
    SetEnabledState(s_sm_selector->buttons[SM_VIEW_FLAGS], true);
    SetEnabledState(s_sm_selector->buttons[SM_VIEW_LOOK], !multi);
    SetEnabledState(s_sm_selector->buttons[SM_VIEW_COLLIDER], !multi);
    SetEnabledState(s_sm_selector->buttons[SM_VIEW_TREE], !multi);

    // Shown view: the remembered tab, clamped to the bulk-capable tabs in multi-select.
    int desired = s_sm_entity_tab;
    if (multi && desired > SM_VIEW_COMP)
    {
        desired = SM_VIEW_PHYS;
    }
    if (desired != s_sm_shown_view)
    {
        PanelShared_SelectViewKeepingTab(s_sm_selector, (size_t)desired, &s_sm_entity_tab);
        s_sm_shown_view = desired;
    }

    // Value fields are read-only in multi-select (the header sub-line names the primary they show)
    // and while nothing is selected (they show the "-" placeholder and have no target to write to).
    UIElement *fields[] = {
        s_sm_ui.mass_tbox, s_sm_ui.restitution_tbox, s_sm_ui.friction_tbox, s_sm_ui.pos_c_tbox,
        s_sm_ui.vel_tbox, s_sm_ui.accel_tbox, s_sm_ui.moment_tbox, s_sm_ui.angular_velocity_tbox,
        s_sm_ui.gravity_scale_tbox,
        s_sm_ui.rotation_tbox, s_sm_ui.basis_u_tbox, s_sm_ui.basis_v_tbox,
        s_sm_ui.health_tbox, s_sm_ui.max_health_tbox, s_sm_ui.damage_tbox,
        s_sm_ui.projectile_owner_tbox, s_sm_ui.projectile_pierce_tbox, s_sm_ui.projectile_lifetime_tbox,
        s_sm_ui.comp_portal_cooldown_tbox, s_sm_ui.comp_portal_target_tbox,
        s_sm_ui.launcher_angle_tbox, s_sm_ui.launcher_muzzle_tbox, s_sm_ui.launcher_cooldown_tbox,
        s_sm_ui.launcher_recoil_tbox, s_sm_ui.launcher_energy_tbox, s_sm_ui.launcher_speed_tbox,
        s_sm_ui.launcher_template_tbox, s_sm_ui.launcher_target_tbox, s_sm_ui.launcher_elevation_tbox,
        s_sm_ui.sprite_size_tbox, s_sm_ui.sprite_offset_tbox, s_sm_ui.sprite_texture_tbox,
        s_sm_ui.material_texture_tbox[0], s_sm_ui.material_texture_tbox[1], s_sm_ui.material_texture_tbox[2],
        s_sm_ui.material_texture_tbox[3], s_sm_ui.material_tile_size_tbox[0], s_sm_ui.material_tile_size_tbox[1],
        s_sm_ui.material_tile_size_tbox[2], s_sm_ui.material_tile_size_tbox[3], s_sm_ui.material_walls_tbox[0],
        s_sm_ui.material_walls_tbox[1], s_sm_ui.material_walls_tbox[2], s_sm_ui.material_walls_tbox[3],
        s_sm_ui.material_colour_tbox[0], s_sm_ui.material_colour_tbox[1], s_sm_ui.material_colour_tbox[2],
        s_sm_ui.material_colour_tbox[3], s_sm_ui.material_tint_tbox[0], s_sm_ui.material_tint_tbox[1],
        s_sm_ui.material_tint_tbox[2], s_sm_ui.material_tint_tbox[3], s_sm_ui.look_fill_tbox, s_sm_ui.look_line_tbox,
        s_sm_ui.look_line_width_tbox, s_sm_ui.look_emissive_tbox,
        s_sm_ui.extrusion_height_tbox, s_sm_ui.extrusion_top_scale_tbox, s_sm_ui.extrusion_segments_tbox,
        s_sm_ui.light_fields[0], s_sm_ui.light_fields[1], s_sm_ui.light_fields[2], s_sm_ui.light_fields[3],
        s_sm_ui.light_fields[4],
        // The 3D Body card follows the same rule: it shows the primary body, named in the header.
        s_sm_ui.body_fields[0], s_sm_ui.body_fields[1], s_sm_ui.body_fields[2], s_sm_ui.body_fields[3],
        s_sm_ui.body_fields[4], s_sm_ui.body_fields[5], s_sm_ui.body_fields[6], s_sm_ui.body_fields[7],
        s_sm_ui.body_fields[8], s_sm_ui.body_fields[9], s_sm_ui.body_fields[10], s_sm_ui.body_fields[11],
        s_sm_ui.body_fields[12], s_sm_ui.body_fields[13], s_sm_ui.body_fields[14], s_sm_ui.body_fields[15],
        s_sm_ui.body_fields[16], s_sm_ui.body_fields[17], s_sm_ui.body_fields[18], s_sm_ui.body_fields[19],
        s_sm_ui.body_fields[20], s_sm_ui.body_fields[21],
        // The 2D Collider pieces card's fields follow the same rule.
        s_sm_piece2d_fields[0], s_sm_piece2d_fields[1], s_sm_piece2d_fields[2],
    };
    _Static_assert(COMPONENT_CARD_LIGHT_FIELDS == 5, "List every LIGHT card field above");
    _Static_assert(STATE_MANAGER_BODY3D_FIELD_COUNT == 22, "List every 3D Body card and MESH field above");
    // (The template name fields are always read-only, so they are deliberately not in this list.)
    PanelShared_SetFieldsLocked(fields, ARRAY_COUNT(fields), &s_sm_fields_locked, multi || !has_target);

    // DELETE has nothing to act on without a target, so it is hidden (a disabled element takes no space).
    SetEnabledState(s_sm_ui.delete_button, has_target);
    SetEnabledState(s_sm_ui.prefab_card, has_target); // Same rule as DELETE: it acts on the primary
    // DELETE acts on the primary entity only, so the multi-select label says so.
    if (s_sm_ui.delete_button)
    {
        if (multi && signature.primary != INVALID_ENTITY_ID)
        {
            char label[32];
            snprintf(label, sizeof(label), "DELETE PRIMARY #%d", (int)signature.primary);
            PanelShared_SetButtonText(s_sm_ui.delete_button, label);
        }
        else
        {
            PanelShared_SetButtonText(s_sm_ui.delete_button, "DELETE");
        }
    }
}

/**
 * Enable only the ancestry line slots the selected node's chain actually fills. Disabled rows take
 * no layout space, so unused slots no longer show as blank read-only fields (the same approach the
 * SHAPE view uses for unused vertex rows). The text itself still comes from the binding shim.
 */
static void RefreshAncestryView(void)
{
    int count = 0;
    EntityId root = StateManager_AncestryRootId();
    if (root != INVALID_ENTITY_ID)
    {
        // Same walk as StateManager_QueryAncestryLine so the visible rows match its text.
        EntityId chain[STATE_MANAGER_ANCESTRY_LINE_COUNT];
        count = Ancestry_WalkUp(root, STATE_MANAGER_ANCESTRY_LINE_COUNT - 1, chain,
                                STATE_MANAGER_ANCESTRY_LINE_COUNT);
    }
    for (int i = 0; i < STATE_MANAGER_ANCESTRY_LINE_COUNT; i++)
    {
        SetEnabledState(s_sm_ui.ancestry_line_tbox[i], i < count);
    }
}
// Push the primary selected entity and its capability state into the UI views.
void UpdateStateManagerSelectedObject(void)
{
    StateManager_ApplyLayout();

    Newtonoid2d *object = StateManager_SelectedObject();

    // A 3D body shows its own card in place of the 2D Physics and Transform cards (its fields refresh through their
    // bindings).
    bool body = Body3dFields_SelectedBody() != NULL;
    SetEnabledState(s_sm_body3d_card, body);
    SetEnabledState(s_sm_physics_card, !body);
    SetEnabledState(s_sm_transform_card, !body);
    SetEnabledState(s_sm_look_card, !body);

    RefreshPhysView(object);
    RefreshComponentsView(StateManager_SelectedId()); // A 2D entity or a 3D body
    // The Target field only means something in TARGET aim mode, so it is shown only then.
    const LauncherComponent *launcher = StateManager_SelectedLauncher(); // A 2D entity's or a 3D body's
    SetParentEnabledState(s_sm_ui.launcher_target_tbox, launcher && launcher->aim_mode == LAUNCHER_AIM_TARGET);
    RefreshLookView(object);
    RefreshColliderView(object);
    RefreshAncestryView();
}
// ============================================================================
// Module Lifecycle
// ============================================================================

// Build the Entity Mgmt panel: load state_manager.xml, build its host on the former left-panel
// viewport slot (&state_manager_viewport) through the shared panel builder, re-acquire every element by id
// and wire the C-owned behaviour, then lay the panel out over the valid viewport space.
void InitStateManagerSystem(void)
{
    // Tab state is reset first: the selection callback fires while the builder shows the initial view.
    s_sm_entity_tab = 0;
    s_sm_shown_view = SM_SHOWN_UNKNOWN;

    const PanelMarkupDesc desc = {
        .file = UI_COMPONENTS_DIR "/state_manager.xml",
        .viewport = &state_manager_viewport,
        .host_padding = {5.0f, 5.0f},
        .resolve_binding = StateManager_ResolveBinding,
        .resolve_command = StateManager_ResolveCommand,
        .resolve_view_type = StateManager_ResolveViewType,
        .on_view_selected = StateManager_OnViewSelected,   // records the chosen tab
    };
    UIElement *root = NULL;
    state_manager_panel = PanelShared_BuildFromMarkup(&desc, &s_sm_selector, &root);
    if (!state_manager_panel)
    {
        return;
    }

    // ID-REGISTRATION + WIRING PASS: re-acquire every pointer the C refresh/handlers need.
    // (Scrolling is authored declaratively via scroll= on each <View> in the markup.)
    StateManager_RegisterElements(root);

    // Subscribe once so selection transitions can proactively refresh this panel.
    UIState_SetSelectionChangedCallback(HandleSelectionChanged, NULL);

    // First frame should always render initialised state-manager values; final layout update.
    s_sm_layout_signature_valid = false;
    s_sm_geometry_rows_enabled = STATE_MANAGER_GEOMETRY_ROW_COUNT;
    s_sm_look_rows_enabled = STATE_MANAGER_GEOMETRY_ROW_COUNT;
    MarkStateManagerRefreshDirty();
    UpdateUISpace(state_manager_panel->root, state_manager_panel->seed_box);
}
void DrawStateManagerSystem(void)
{
    if (state_manager_panel)
    {
        // The primary's id, a 2D entity's or a 3D body's: the panel follows ids (components are keyed by id), so a body
        // refreshes exactly as an entity does.
        EntityId primary_entity = StateManager_SelectedId();

        // The layout (tabs, field lock, DELETE label) is a function of how many entities are selected
        // and which one is primary. SelectionSet_Add does not fire the selection callback, so detect
        // those changes here and mark dirty.
        static int last_entity_count = -1;
        static EntityId last_primary_entity = INVALID_ENTITY_ID;
        int entity_count = PanelShared_CountKind(TARGET_KIND_ENTITY);
        if (entity_count != last_entity_count || primary_entity != last_primary_entity)
        {
            last_entity_count = entity_count;
            last_primary_entity = primary_entity;
            MarkStateManagerRefreshDirty();
        }

        // Dynamic entities update continuously; otherwise update when state is marked dirty.
        if (primary_entity != INVALID_ENTITY_ID || state_manager_refresh_dirty)
        {
            UpdateStateManagerSelectedObject();
            state_manager_refresh_dirty = false;
        }
        ViewHostSystem_Draw(state_manager_panel);
    }
}

// Debug-basis hooks: expose the panel host's coordinate space to the diagnostics basis editor.
Frame2d *GetStateManagerSpaceFrame(void)
{
    return ViewHostSystem_GetSpaceFrame(state_manager_panel);
}

bool SetStateManagerSpaceBasis(Vector2d basis_u, Vector2d basis_v)
{
    return ViewHostSystem_SetSpaceBasis(state_manager_panel, basis_u, basis_v);
}

void ResetStateManagerSpaceBasis(void)
{
    ViewHostSystem_ResetSpaceBasis(state_manager_panel);
}

UIElement *GetStateManagerRoot(void)
{
    return state_manager_panel ? state_manager_panel->root : NULL;
}

bool StateManager_IsColliderViewActive(void)
{
    const View *view = state_manager_panel ? ViewHostSystem_GetActiveView(state_manager_panel) : NULL;
    return view && view->type == STATE_MANAGER_COLLIDER_VIEW;
}

// Destroy the state-manager panel and clear its cached UI references.
void DestroyStateManagerSystem(void)
{
    UIState_SetSelectionChangedCallback(NULL, NULL);

    ViewHostSystem *panel = state_manager_panel;
    state_manager_panel = NULL;
    ViewHostSystem_Destroy(panel);

    state_manager_refresh_dirty = true;
    PanelShared_ResetFlagButtons(s_sm_flags.entity_role, ARRAY_COUNT(s_sm_flags.entity_role));
    PanelShared_ResetFlagButtons(s_sm_flags.entity_capability, ARRAY_COUNT(s_sm_flags.entity_capability));
    PanelShared_ResetFlagButtons(s_sm_flags.entity_constraint, ARRAY_COUNT(s_sm_flags.entity_constraint));
    PanelShared_ResetFlagButtons(s_sm_flags.entity_status, ARRAY_COUNT(s_sm_flags.entity_status));
    PanelShared_ResetFlagButtons(s_sm_flags.collision_role_mask, ARRAY_COUNT(s_sm_flags.collision_role_mask));
    memset(&s_sm_ui, 0, sizeof(s_sm_ui));
    s_sm_selector = NULL; // Freed by ViewHostSystem_Destroy with the panel.
    s_sm_entity_tab = 0;
    s_sm_shown_view = SM_SHOWN_UNKNOWN;
    s_sm_fields_locked = false;
    s_sm_layout_signature_valid = false;
    s_sm_geometry_rows_enabled = STATE_MANAGER_GEOMETRY_ROW_COUNT;
    s_sm_look_rows_enabled = STATE_MANAGER_GEOMETRY_ROW_COUNT;
}
