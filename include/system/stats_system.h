/**********************************************************************************************
*
STATS SYSTEM MODULE
*
Aggregates entity statistics (counts, vertices, kinetic energy, speeds) over a scope. An entity is a 2D object or a
3D body (a body's speeds are 3D, its vertices the corners of its shape). Pure
computation: no UI, no allocation. Used by the STATS tab of the utility panel.
*
**********************************************************************************************/
#ifndef STATS_SYSTEM_H
#define STATS_SYSTEM_H

// Which entities to aggregate.
typedef enum StatsScope
{
    STATS_SCOPE_CONTEXT_WORLD, // Every entity in the context world (descendant worlds excluded).
    STATS_SCOPE_SELECTION,     // Only the entities in the SelectionSet (they may span several worlds).
} StatsScope;

// Aggregated results. Speed averages are means over every entity in scope (static ones count as 0).
typedef struct StatsResult
{
    int total;                  // Entities in scope.
    int sleeping;               // Entities with the SLEEPING status flag.
    int static_count;           // Entities with no inverse mass or a position lock (static / fixed).
    int dynamic_count;          // total - static_count.
    int vertices;               // Sum of surface vertex counts.
    int awake;                  // Dynamic entities that are not asleep.
    int bodies_2d;              // Entities that are 2D bodies.
    int bodies_3d;              // Entities that are 3D bodies.
    int collider_pieces;        // Collider pieces over every entity (a body's convex parts).
    int max_vertices;           // The most vertices on any one entity.
    int matter_bodies;          // Entities made of matter cells.
    int matter_cells;           // Cells holding matter, over those bodies.
    int matter_box_cells;       // Cells in those bodies' boxes, empty ones included (matter_cells over this: how full).
    int matter_faces;           // Exposed cell faces, over those bodies (as last cached).
    float kinetic_energy;       // Dynamic bodies only: 0.5*m*v^2 + 0.5*I*w^2.
    float avg_linear_speed;     // Mean of |velocity| per entity.
    float avg_angular_speed;    // Mean of |angular velocity| per entity.
    float max_speed;            // Largest |velocity|.
} StatsResult;

// Fill `out` with the statistics of `scope` (zeroed first). One pass over the entities.
void Stats_Compute(StatsScope scope, StatsResult *out);

#endif
