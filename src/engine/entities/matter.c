/**********************************************************************************************
*
MATTER COMPONENT MODULE (implementation)
*
**********************************************************************************************/
#include "entities/matter.h"
bool MatterComponent_IsValid(const MatterComponent *component)
{
    return component && MatterGrid_Get(component->grid) != NULL && Substance_IsValid(&component->substance);
}
