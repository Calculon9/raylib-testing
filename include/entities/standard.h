#ifndef STANDARD_ENTITY_H
#define STANDARD_ENTITY_H

#include "physics/body2d.h"

// Create an allocated ordinary entity from the supplied creation parameters.
Body2d *StandardEntity_Create(const Body2dParams *params);

#endif
