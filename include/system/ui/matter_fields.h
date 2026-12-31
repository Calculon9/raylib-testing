/**********************************************************************************************
*
MATTER FIELDS MODULE
*
The fields of the COMP MATTER card (state_manager.xml, card "comp_sec_matter"): the selected 3D body's MatterComponent,
bound by name ("sm.matter.<field>") as query sources and write callbacks in the same way as the COMP MESH card
(mesh_fields.h). Every edit notes an undo step first (Undo_NoteEdit), is validated, and is refused (the field reverts)
when the value is out of range or the change cannot be made. The cell size is changed on the fly
(MatterBody3d_SetCellSize); a substance field is written and the body rebuilt (MatterBody3d_Rebuild: the density sets the
mass). CONVERT (the Available card's button) and BAKE (the card's REMOVE) are wired by the panel
(MatterFields_ConvertSelected / MatterFields_BakeSelected), since a conversion needs the body and the chosen cell size,
which the component command queue does not carry.
*
**********************************************************************************************/
#ifndef MATTER_FIELDS_H
#define MATTER_FIELDS_H
#include <stdbool.h>
#include "entities/entity_id.h"  // EntityId
#include "system/ui/ui_loader.h" // UIBinding
// Resolve a "sm.matter.*" binding name: cells (read-only: "N cells"), cell_size, density, hardness,
// brittleness, cohesion, variation, look_*, grip, bounce, and new_cell_size (the cell size the next conversion uses; not part of any
// body, so it needs no selected matter body and is not an undo step). Any other name is UI_BIND_SRC_NONE.
UIBinding MatterFields_ResolveBinding(const char *binding_string);
// Pieces to Matter: convert the selected 3D body at the "new cell size" value (MatterBody3d_Convert), as one undo step.
// False (nothing changed) without a selected Pieces body, or when the conversion is refused.
bool MatterFields_ConvertSelected(void);
// Matter to Pieces: bake the selected matter body's cells into ordinary fixed pieces (MatterBody3d_BakeToPieces), as one
// undo step. False without a selected matter body.
bool MatterFields_BakeSelected(void);
// Whether the selected 3D body is a matter body (the panel's click handler chooses CONVERT or BAKE from this).
bool MatterFields_SelectedIsMatter(void);
// SUBSTANCE PRESETS (entities/substance_catalogue.h), picked from the card's dropdown.
// The name of the preset the active material's substance equals, or "custom" for none; NULL without a selected matter object.
const char *MatterFields_PresetName(void);
// Copy the named preset over the active material's substance (the body is rebuilt: the density sets the mass), as one
// undo step. False (nothing changed) for an unknown name or no matter object.
bool MatterFields_ApplyPreset(const char *name);
// The active material's look texture as stored ("" for none, "@cell:edge" and so on), or NULL without a selected matter
// object. Borrowed: valid until the next call. For the card's texture dropdown.
const char *MatterFields_LookTexture(void);
// Set the active material's look texture ("" for none), as one undo step. False (nothing changed) when the texture cannot
// be loaded or there is no matter object.
bool MatterFields_ApplyLookTexture(const char *path);
// MATERIALS. The card has an ACTIVE material (panel state: the one MATTER PAINT paints and the substance fields edit),
// read clamped to the object's palette, and buttons to step it, add a material, remove the active one and fill the
// whole object with it.
// The active material of matter object `id` (1 .. its palette's count), or 0 when `id` is not matter.
int MatterFields_ActiveMaterial(EntityId id);
// Step the active material by `delta` within the selected object's palette (wrapping). Panel state: no undo step.
void MatterFields_StepMaterial(int delta);
// Add a material to the selected object's palette (a copy of the active one, which it then becomes), as one undo
// step. False without a selected matter object or with a full palette (MATTER_MAX_MATERIALS).
bool MatterFields_AddMaterial(void);
// Remove the active material, as one undo step: its cells become material 1 (or the old material 2, when material 1
// goes) and later materials move down one. False without a selected matter object or when it has one material.
bool MatterFields_RemoveMaterial(void);
// Give every cell of the selected object the active material, as one undo step. False without a selected matter object.
bool MatterFields_FillAll(void);
#endif // MATTER_FIELDS_H
