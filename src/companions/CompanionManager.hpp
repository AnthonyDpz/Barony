#pragma once

#include "CompanionTypes.hpp"

namespace Companions
{

bool isFeatureEnabled();
void setFeatureEnabled(bool enabled);

void resetStartingCompanions();
bool setStartingCompanion(int index, const Definition& definition);
const Definition* getStartingCompanion(int index);

bool spawnStartingCompanionsForPlayer(int player);

}
