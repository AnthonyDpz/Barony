#include "AIPartyManager.hpp"

#include "../classdescriptions.hpp"
#include "../entity.hpp"
#include "../game.hpp"
#include "../main.hpp"
#include "../player.hpp"
#include "../stat.hpp"

#include <cstring>

namespace Companions::AIParty
{

namespace
{
	bool enabled = false;
	bool devTestEnemyEnabled = false;
	bool aiPlayerSlots[MAXPLAYERS] = {};
	MemberDefinition members[kMaxMembers] = {};

	bool validIndex(int index)
	{
		return index >= 0 && index < kMaxMembers;
	}

	int playerSlotForIndex(int index)
	{
		return kFirstPlayerSlot + index;
	}

	bool validPlayerSlot(int playerSlot)
	{
		return playerSlot > 0 && playerSlot < MAXPLAYERS;
	}

	void setAIPlayerSlot(int playerSlot, bool value)
	{
		if ( validPlayerSlot(playerSlot) )
		{
			aiPlayerSlots[playerSlot] = value;
		}
	}
}

const char* slotStateToString(SlotState state)
{
	switch ( state )
	{
		case SlotState::Disabled:
			return "disabled";
		case SlotState::Configured:
			return "configured";
		case SlotState::Spawned:
			return "spawned";
		default:
			return "unknown";
	}
}

bool isEnabled()
{
	return enabled;
}

void setEnabled(bool value)
{
	enabled = value;
}

void reset()
{
	for ( int i = 0; i < MAXPLAYERS; ++i )
	{
		aiPlayerSlots[i] = false;
	}
	for ( int i = 0; i < kMaxMembers; ++i )
	{
		members[i] = MemberDefinition();
		members[i].playerSlot = playerSlotForIndex(i);
	}
}

bool setMember(int index, const Definition& definition)
{
	if ( !validIndex(index) )
	{
		return false;
	}

	members[index].character = definition;
	members[index].playerSlot = playerSlotForIndex(index);
	members[index].state = SlotState::Configured;
	setAIPlayerSlot(members[index].playerSlot, true);
	return true;
}

bool clearMember(int index)
{
	if ( !validIndex(index) )
	{
		return false;
	}

	setAIPlayerSlot(members[index].playerSlot, false);
	members[index] = MemberDefinition();
	members[index].playerSlot = playerSlotForIndex(index);
	return true;
}

const MemberDefinition* getMember(int index)
{
	if ( !validIndex(index) || members[index].state == SlotState::Disabled )
	{
		return nullptr;
	}
	return &members[index];
}

const MemberDefinition* getMemberForPlayerSlot(int playerSlot)
{
	for ( int i = 0; i < kMaxMembers; ++i )
	{
		if ( members[i].state != SlotState::Disabled && members[i].playerSlot == playerSlot )
		{
			return &members[i];
		}
	}
	return nullptr;
}

int getConfiguredMemberCount()
{
	int count = 0;
	for ( int i = 0; i < kMaxMembers; ++i )
	{
		if ( members[i].state != SlotState::Disabled )
		{
			++count;
		}
	}
	return count;
}

bool preparePlayerSlotsForNewGame()
{
	if ( !enabled )
	{
		return false;
	}

	bool preparedAny = false;
	for ( int i = 0; i < kMaxMembers; ++i )
	{
		const MemberDefinition& member = members[i];
		if ( member.state == SlotState::Disabled )
		{
			continue;
		}

		const int playerSlot = member.playerSlot;
		if ( playerSlot <= 0 || playerSlot >= MAXPLAYERS || !players[playerSlot] || !stats[playerSlot] )
		{
			continue;
		}

		players[playerSlot]->bSplitscreen = false;
		players[playerSlot]->splitScreenType = Player::SPLITSCREEN_DEFAULT;
		client_disconnected[playerSlot] = true;
		setAIPlayerSlot(playerSlot, true);

		stats[playerSlot]->clearStats();
		stats[playerSlot]->playerRace = member.character.playerRace;
		stats[playerSlot]->type = getMonsterFromPlayerRace(member.character.playerRace);
		stats[playerSlot]->sex = MALE;
		stats[playerSlot]->stat_appearance = 0;
		client_classes[playerSlot] = member.character.playerClass;
		initClass(playerSlot);
		stringCopy(stats[playerSlot]->name, member.character.name, sizeof(Stat::name), sizeof(member.character.name));

		printlog("[AIParty] Prepared AI player slot %d from member %d: name='%s' class=%s race=%d role=%s.",
			playerSlot,
			i + 1,
			stats[playerSlot]->name,
			playerClassLangEntry(client_classes[playerSlot], playerSlot),
			stats[playerSlot]->playerRace,
			Companions::roleToString(member.character.role));
		preparedAny = true;
	}

	return preparedAny;
}

bool usesPlayerSlot(int playerSlot)
{
	for ( int i = 0; i < kMaxMembers; ++i )
	{
		if ( members[i].state != SlotState::Disabled && members[i].playerSlot == playerSlot )
		{
			return true;
		}
	}
	return false;
}

bool isAIPlayerSlot(int playerSlot)
{
	return validPlayerSlot(playerSlot) && aiPlayerSlots[playerSlot];
}

bool isSimulatedPlayerSlot(int playerSlot)
{
	return enabled && isAIPlayerSlot(playerSlot);
}

bool markSpawnedForPlayerSlot(int playerSlot)
{
	for ( int i = 0; i < kMaxMembers; ++i )
	{
		if ( members[i].state != SlotState::Disabled && members[i].playerSlot == playerSlot )
		{
			if ( !stats[playerSlot] || strncmp(stats[playerSlot]->name, members[i].character.name, sizeof(members[i].character.name)) )
			{
				return false;
			}
			members[i].state = SlotState::Spawned;
			members[i].spawnedEntityUid = (players[playerSlot] && players[playerSlot]->entity) ? players[playerSlot]->entity->getUID() : 0;
			return true;
		}
	}
	return false;
}

unsigned int getSpawnedEntityUidForPlayerSlot(int playerSlot)
{
	for ( int i = 0; i < kMaxMembers; ++i )
	{
		if ( members[i].state != SlotState::Disabled && members[i].playerSlot == playerSlot )
		{
			return members[i].spawnedEntityUid;
		}
	}
	return 0;
}

void setDevTestEnemyEnabled(bool value)
{
	devTestEnemyEnabled = value;
}

bool isDevTestEnemyEnabled()
{
	return devTestEnemyEnabled;
}

}
