#pragma once

#include "CompanionTypes.hpp"

namespace Companions::AIParty
{

constexpr int kMaxMembers = kMaxCompanions;
constexpr int kFirstPlayerSlot = 1;

enum class SlotState
{
	Disabled,
	Configured,
	Spawned
};

struct MemberDefinition
{
	Definition character;
	int playerSlot = -1;
	unsigned int spawnedEntityUid = 0;
	SlotState state = SlotState::Disabled;
};

const char* slotStateToString(SlotState state);

}
