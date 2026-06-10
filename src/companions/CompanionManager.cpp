#include "CompanionManager.hpp"

#include "../main.hpp"
#include "../game.hpp"
#include "../monster.hpp"
#include "../player.hpp"
#include "../stat.hpp"
#include "../items.hpp"

#include <cstring>

namespace Companions
{

namespace
{
	bool featureEnabled = true;
	Definition startingCompanions[kMaxCompanions] = {
		Definition()
	};
	bool startingCompanionEnabled[kMaxCompanions] = {
		true
	};
	bool startingCompanionsSpawned[MAXPLAYERS] = {};

	Monster monsterTypeForDefinition(const Definition& definition)
	{
		(void)definition;
		return HUMAN;
	}

	int countFollowers(const Stat& leaderStats)
	{
		int count = 0;
		for ( node_t* node = leaderStats.FOLLOWERS.first; node != nullptr; node = node->next )
		{
			if ( node->element )
			{
				++count;
			}
		}
		return count;
	}

	void applyDefinitionMetadata(Stat& companionStats, const Definition& definition)
	{
		companionStats.playerRace = definition.playerRace;
		companionStats.allyClass = ALLY_CLASS_MIXED;
		companionStats.setAttribute("barony_companion", "1");
		companionStats.setAttribute("barony_companion_class", std::to_string(definition.playerClass));
		companionStats.setAttribute("barony_companion_race", std::to_string(definition.playerRace));
		companionStats.setAttribute("barony_companion_role", roleToString(definition.role));
		snprintf(companionStats.name, sizeof(companionStats.name), "%s", definition.name[0] ? definition.name : "Companion Healer");
	}

	void replaceEquippedItem(Item*& slot, ItemType type, Status status, int beatitude, int count, int appearance)
	{
		if ( slot )
		{
			free(slot);
			slot = nullptr;
		}
		slot = newItem(type, status, beatitude, count, appearance, true, nullptr);
	}

	void applyHealerLoadout(Stat& companionStats)
	{
		replaceEquippedItem(companionStats.weapon, QUARTERSTAFF, SERVICABLE, 0, 1, 0);
		replaceEquippedItem(companionStats.helmet, HAT_PHRYGIAN, SERVICABLE, 0, 1, 0);
		replaceEquippedItem(companionStats.breastplate, HEALER_DOUBLET, SERVICABLE, 0, 1, 2);
		replaceEquippedItem(companionStats.cloak, CLOAK, SERVICABLE, 0, 1, 2);

		newItem(FOOD_FISH, EXCELLENT, 0, 1, 0, true, &companionStats.inventory);
		newItem(POTION_EXTRAHEALING, EXCELLENT, 0, 3, 6, true, &companionStats.inventory);
		newItem(SPELLBOOK_CUREAILMENT, EXCELLENT, 0, 1, 1, true, &companionStats.inventory);
		newItem(SPELLBOOK_HEALING, EXCELLENT, 0, 1, 2, true, &companionStats.inventory);
	}

	void applyClassLoadout(Stat& companionStats, const Definition& definition)
	{
		initClassStats(definition.playerClass, &companionStats);

		switch ( definition.playerClass )
		{
			case CLASS_HEALER:
				applyHealerLoadout(companionStats);
				break;
			default:
				break;
		}
	}

	bool spawnCompanionForPlayer(int player, const Definition& definition)
	{
		if ( player < 0 || player >= MAXPLAYERS || !players[player] || !players[player]->entity )
		{
			return false;
		}

		Entity& leader = *players[player]->entity;
		Stat* leaderStats = leader.getStats();
		if ( !leaderStats )
		{
			printlog("[Companions] Player %d has no stats for starting companion.", player);
			return false;
		}

		Entity* companion = summonMonster(monsterTypeForDefinition(definition), leader.x + 24, leader.y, false);
		if ( !companion )
		{
			printlog("[Companions] Failed to spawn starting companion for player %d.", player);
			return false;
		}

		// Keep actMonster from replacing our tailored stats before its first full update.
		companion->skill[3] = 1;

		Stat* companionStats = companion->getStats();
		if ( !companionStats )
		{
			printlog("[Companions] Starting companion for player %d spawned without stats.", player);
			return false;
		}

		applyDefinitionMetadata(*companionStats, definition);
		applyClassLoadout(*companionStats, definition);
		companion->monsterAllyClass = companionStats->allyClass;
		companion->monsterAllyPickupItems = ALLY_PICKUP_NONE;
		companionStats->allyItemPickup = companion->monsterAllyPickupItems;
		companion->monsterState = MONSTER_STATE_WAIT;
		companion->monsterTarget = 0;
		companion->monsterAllyState = ALLY_STATE_DEFAULT;

		if ( !forceFollower(leader, *companion) )
		{
			printlog("[Companions] Failed to attach starting companion to player %d.", player);
			return false;
		}

		companion->monsterAllyIndex = player;
		companionStats->leader_uid = leader.getUID();
		companion->flags[USERFLAG2] = true;
		printlog("[Companions] Spawned starting companion '%s' for player %d (leader_uid=%u, followers=%d).",
			companionStats->name, player, companionStats->leader_uid, countFollowers(*leaderStats));
		return true;
	}
}

const char* roleToString(Role role)
{
	switch ( role )
	{
		case Role::Follow:
			return "follow";
		case Role::Fighter:
			return "fighter";
		case Role::Ranged:
			return "ranged";
		case Role::Healer:
			return "healer";
		case Role::Caster:
			return "caster";
		case Role::Buffer:
			return "buffer";
		default:
			return "unknown";
	}
}

bool isFeatureEnabled()
{
	return featureEnabled;
}

void setFeatureEnabled(bool enabled)
{
	featureEnabled = enabled;
}

void resetStartingCompanions()
{
	for ( int i = 0; i < kMaxCompanions; ++i )
	{
		startingCompanions[i] = Definition();
		startingCompanionEnabled[i] = false;
	}
	for ( int i = 0; i < MAXPLAYERS; ++i )
	{
		startingCompanionsSpawned[i] = false;
	}
}

bool setStartingCompanion(int index, const Definition& definition)
{
	if ( index < 0 || index >= kMaxCompanions )
	{
		return false;
	}

	startingCompanions[index] = definition;
	startingCompanionEnabled[index] = true;
	return true;
}

const Definition* getStartingCompanion(int index)
{
	if ( index < 0 || index >= kMaxCompanions )
	{
		return nullptr;
	}
	if ( !startingCompanionEnabled[index] )
	{
		return nullptr;
	}
	return &startingCompanions[index];
}

bool spawnStartingCompanionsForPlayer(int player)
{
	if ( !featureEnabled )
	{
		return false;
	}
	if ( player < 0 || player >= MAXPLAYERS || startingCompanionsSpawned[player] )
	{
		return false;
	}
	if ( multiplayer != SINGLE || splitscreen || currentlevel != 0 || strcmp(map.name, "Start Map") )
	{
		return false;
	}

	bool spawnedAny = false;
	for ( int i = 0; i < kMaxCompanions; ++i )
	{
		const Definition* definition = getStartingCompanion(i);
		if ( !definition )
		{
			continue;
		}
		spawnedAny = spawnCompanionForPlayer(player, *definition) || spawnedAny;
	}

	if ( spawnedAny )
	{
		startingCompanionsSpawned[player] = true;
	}
	return spawnedAny;
}

}
