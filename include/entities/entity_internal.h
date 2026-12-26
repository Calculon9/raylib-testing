#ifndef ENTITY_INTERNAL_H
#define ENTITY_INTERNAL_H

#include "physics/body2d.h"

// Validate dimensions shared by every entity constructor.
bool Entity_ValidateDimensions(const Body2dParams *params);

#endif
