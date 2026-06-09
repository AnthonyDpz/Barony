#pragma once

#include "AIPartyTypes.hpp"

namespace Companions::AIParty
{

bool isEnabled();
void setEnabled(bool enabled);

void reset();
bool setMember(int index, const Definition& definition);
bool clearMember(int index);
const MemberDefinition* getMember(int index);
const MemberDefinition* getMemberForPlayerSlot(int playerSlot);
int getConfiguredMemberCount();

bool preparePlayerSlotsForNewGame();
bool usesPlayerSlot(int playerSlot);
bool isAIPlayerSlot(int playerSlot);
bool isSimulatedPlayerSlot(int playerSlot);
bool markSpawnedForPlayerSlot(int playerSlot);
unsigned int getSpawnedEntityUidForPlayerSlot(int playerSlot);

void setDevTestEnemyEnabled(bool enabled);
bool isDevTestEnemyEnabled();

}
