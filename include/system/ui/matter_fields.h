/**********************************************************************************************
*
MATTER FIELDS MODULE
*
The fields of the COMP MATTER card (state_manager.xml, card "comp_sec_matter"): the selected 3D body's MatterComponent,
bound by name ("sm.matter.<field>") as query sources and write callbacks in the same way as the COMP MESH card
(mesh_fields.h). Every edit notes an undo step first (Undo_NoteEdit), is validated, and is refused (the field reverts)
when the value is out of range or the change cannot be made. The cell size is changed on the fly
(MatterBody_SetCellSize); a substance field is written and the body rebuilt (MatterBody_Rebuild: the density sets the
mass). CONVERT (the Available card's button) and BAKE (the card's REMOVE) are wired by the panel
(MatterFields_ConvertSelected / MatterFields_BakeSelected), since a conversion needs the body and the chosen cell size,
which the component command queue does not carry.
*
**********************************************************************************************/
#ifndef MATTER_FIELDS_H
#define MATTER_FIELDS_H
#include <stdbool.h>
#include "system/ui/ui_loader.h" // UIBinding
// Resolve a "sm.matter.*" binding name: cells (read-only: "N cells"), cell_size, density, hardness,
// brittleness, cohesion, melting_point, and new_cell_size (the cell size the next conversion uses; not part of any
// body, so it needs no selected matter body and is not an undo step). Any other name is UI_BIND_SRC_NONE.
UIBinding MatterFields_ResolveBinding(const char *binding_string);
// Pieces to Matter: convert the selected 3D body at the "new cell size" value (MatterBody_Convert), as one undo step.
// False (nothing changed) without a selected Pieces body, or when the conversion is refused.
bool MatterFields_ConvertSelected(void);
// Matter to Pieces: bake the selected matter body's cells into ordinary fixed pieces (MatterBody_BakeToPieces), as one
// undo step. False without a selected matter body.
bool MatterFields_BakeSelected(void);
// Whether the selected 3D body is a matter body (the panel's click handler chooses CONVERT or BAKE from this).
bool MatterFields_SelectedIsMatter(void);
#endif // MATTER_FIELDS_H
