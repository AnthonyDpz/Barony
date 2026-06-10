#include "AIPartyController.hpp"

#include "AIPartyManager.hpp"

#include "../entity.hpp"
#include "../game.hpp"
#include "../main.hpp"
#include "../collision.hpp"
#include "../monster.hpp"
#include "../net.hpp"
#include "../paths.hpp"
#include "../player.hpp"
#include "../items.hpp"
#include "../magic/magic.hpp"
#include "../stat.hpp"

#include "../engine/audio/sound.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <utility>

namespace Companions::AIParty
{

namespace
{
	constexpr real_t kFormationStopDistance = 16.0;
	constexpr real_t kFollowStartDistance   = 20.0; // was 36 - start pathing sooner
	constexpr real_t kFarFollowDistance     = 144.0;
	constexpr real_t kTeleportCatchupDistance = 640.0;
	constexpr real_t kPathNodeReachedDistance = 4.0;
	constexpr real_t kFollowAcceleration    = 0.085; // slightly snappier
	constexpr real_t kFollowMaxSpeed        = 0.60;
	constexpr int kPathRefreshTicks         = TICKS_PER_SECOND / 2; // was 1 s -> 0.5 s
	constexpr int kPathFailBackoffTicks     = TICKS_PER_SECOND / 4;
	constexpr int kHealCooldownTicks = 6 * TICKS_PER_SECOND;
	constexpr int kHealMpCost = 4;
	constexpr int kHealAmount = 8;
	constexpr real_t kHealRange = 128.0;
	constexpr real_t kAssistSearchRange = 192.0;
	constexpr real_t kAssistGiveUpRange = 288.0;
	constexpr real_t kMeleeAttackRange = 30.0;
	constexpr int kAttackCooldownTicks = TICKS_PER_SECOND;
	constexpr real_t kFighterAssistSearchRange = 256.0;
	constexpr real_t kFighterAssistGiveUpRange = 384.0;
	constexpr real_t kFighterAttackRange = 34.0;
	constexpr int kFighterAttackCooldownTicks = TICKS_PER_SECOND * 3 / 4;
	constexpr real_t kRangedAssistSearchRange = 288.0;
	constexpr real_t kRangedAssistGiveUpRange = 384.0;
	constexpr real_t kRangedAttackRange = 144.0;
	constexpr real_t kRangedPreferredMinRange = 72.0;
	constexpr int kRangedAttackCooldownTicks = TICKS_PER_SECOND;
	constexpr Sint32 kRangedPrototypeDamage = 4;
	// Caster (mage/shaman/etc.) constants
	constexpr real_t kCasterAssistSearchRange = 256.0;
	constexpr real_t kCasterAssistGiveUpRange = 384.0;
	constexpr real_t kCasterAttackRange = 192.0;   // spells have long range
	constexpr real_t kCasterPreferredMinRange = 80.0;
	constexpr int kCasterAttackCooldownTicks = TICKS_PER_SECOND * 3 / 2; // 1.5 s - spells are slow
	// Healer only engages melee if enemy is very close.
	constexpr real_t kHealerMeleeEngageRange = 48.0;
	constexpr int kDevTestEnemyCountDefault = 1;
	constexpr int kDevTestEnemyCountWithFighter = 3;
	constexpr real_t kDevTestEnemyRadius = 56.0;
	bool controllerAnnounced[MAXPLAYERS] = {};
	bool devTestEnemySpawned = false;
	bool devTestLeaderDamaged = false;

	enum class ControllerMode
	{
		Follow,
		Assist,
		Heal,
		Urgency  // player 0 dead - find and trigger the exit
	};

	struct ControllerState
	{
		Uint32 leaderUid = 0;
		Uint32 targetUid = 0;
		int targetTileX = -1;
		int targetTileY = -1;
		Uint32 nextPathTick = 0;
		Uint32 nextDebugTick = 0;
		Uint32 nextMovementDebugTick = 0;
		Uint32 nextSupportTick = 0;
		Uint32 nextTargetScanTick = 0;
		Uint32 nextAttackTick = 0;
		Uint32 nextItemScanTick = 0;    // rate-limit ground item scan
		Uint32 nextItemConsumeTick = 0; // rate-limit inventory potion use
		real_t lastX = 0.0;
		real_t lastY = 0.0;
		ControllerMode mode = ControllerMode::Follow;
		int pathFailCount = 0;
		int movementDebugSamples = 0;
		bool formationHoldLogged = false;
		Uint32 urgencyExitUid = 0; // uid of the exit entity we're heading to in urgency mode
	};

	ControllerState controllerStates[MAXPLAYERS] = {};
	bool urgencyAnnounced = false; // printed message to player 0 once per urgency episode

	const char* modeToString(ControllerMode mode)
	{
		switch ( mode )
		{
			case ControllerMode::Follow:
				return "follow";
			case ControllerMode::Assist:
				return "assist";
			case ControllerMode::Heal:
				return "heal";
			case ControllerMode::Urgency:
				return "urgency";
			default:
				return "unknown";
		}
	}

	void setMode(int playerSlot, ControllerState& state, ControllerMode mode)
	{
		if ( state.mode == mode )
		{
			return;
		}
		state.mode = mode;
		printlog("[AIParty] AI player slot %d mode -> %s.", playerSlot, modeToString(mode));
	}

	void dampVelocity(Entity& entity)
	{
		entity.vel_x *= 0.72;
		entity.vel_y *= 0.72;
		if ( fabs(entity.vel_x) < 0.01 )
		{
			entity.vel_x = 0.0;
		}
		if ( fabs(entity.vel_y) < 0.01 )
		{
			entity.vel_y = 0.0;
		}
	}

	void capVelocity(Entity& entity, const real_t maxSpeed)
	{
		const real_t speed = sqrt(entity.vel_x * entity.vel_x + entity.vel_y * entity.vel_y);
		if ( speed > maxSpeed && speed > 0.001 )
		{
			const real_t scale = maxSpeed / speed;
			entity.vel_x *= scale;
			entity.vel_y *= scale;
		}
	}

	void clearPath(Entity& entity)
	{
		if ( entity.path )
		{
			list_FreeAll(entity.path);
			free(entity.path);
			entity.path = nullptr;
		}
	}

	bool isTileWalkable(Entity& entity, int tileX, int tileY)
	{
		if ( tileX < 0 || tileY < 0 || tileX >= map.width || tileY >= map.height )
		{
			return false;
		}
		return !checkObstacle((tileX << 4) + 8, (tileY << 4) + 8, &entity, nullptr);
	}

	std::pair<real_t, real_t> formationOffsetForSlot(int playerSlot)
	{
		switch ( playerSlot )
		{
			case 1:
				return { -48.0, -20.0 };
			case 2:
				return { -48.0, 20.0 };
			case 3:
				return { -72.0, 0.0 };
			default:
				return { -48.0, 0.0 };
		}
	}

	bool getFormationTile(Entity& follower, Entity& leader, int playerSlot, int& outTileX, int& outTileY)
	{
		const auto offset = formationOffsetForSlot(playerSlot);
		const real_t forwardX = cos(leader.yaw);
		const real_t forwardY = sin(leader.yaw);
		const real_t rightX = cos(leader.yaw + PI / 2);
		const real_t rightY = sin(leader.yaw + PI / 2);
		const real_t baseX = leader.x + forwardX * offset.first + rightX * offset.second;
		const real_t baseY = leader.y + forwardY * offset.first + rightY * offset.second;
		const int baseTileX = static_cast<int>(floor(baseX / 16.0));
		const int baseTileY = static_cast<int>(floor(baseY / 16.0));

		// Search for the nearest walkable tile to the ideal formation position.
		// Score by distance to (baseTileX, baseTileY) so we pick the tile closest
		// to where the leader wants us, not where we already happen to be.
		constexpr int kSearchRadius = 3;
		int bestScore = INT_MAX;
		bool found = false;
		for ( int dy = -kSearchRadius; dy <= kSearchRadius; ++dy )
		{
			for ( int dx = -kSearchRadius; dx <= kSearchRadius; ++dx )
			{
				const int x = baseTileX + dx;
				const int y = baseTileY + dy;
				if ( !isTileWalkable(follower, x, y) )
				{
					continue;
				}
				const int score = dx * dx + dy * dy; // distance from ideal position
				if ( score < bestScore )
				{
					outTileX = x;
					outTileY = y;
					bestScore = score;
					found = true;
				}
			}
		}
		return found;
	}

	bool requestPathToFormation(Entity& follower, ControllerState& state, int tileX, int tileY)
	{
		clearPath(follower);
		follower.path = generatePath(
			static_cast<int>(floor(follower.x / 16.0)),
			static_cast<int>(floor(follower.y / 16.0)),
			tileX,
			tileY,
			&follower,
			nullptr,
			GENERATE_PATH_ALLY_FOLLOW);

		if ( follower.path && follower.path->first )
		{
			state.targetTileX = tileX;
			state.targetTileY = tileY;
			state.pathFailCount = std::max(0, state.pathFailCount - 1);
			state.nextPathTick = ticks + kPathRefreshTicks;
			return true;
		}

		clearPath(follower);
		state.pathFailCount = std::min(6, state.pathFailCount + 1);
		state.nextPathTick = ticks + kPathFailBackoffTicks * state.pathFailCount;
		return false;
	}

	bool followCurrentPath(Entity& follower)
	{
		if ( !follower.path || !follower.path->first )
		{
			return false;
		}

		auto pathnode = static_cast<pathnode_t*>(follower.path->first->element);
		const real_t targetX = pathnode->x * 16 + 8;
		const real_t targetY = pathnode->y * 16 + 8;
		const real_t dx = targetX - follower.x;
		const real_t dy = targetY - follower.y;
		const real_t distance = sqrt(dx * dx + dy * dy);
		if ( distance <= kPathNodeReachedDistance )
		{
			list_RemoveNode(follower.path->first);
			if ( !follower.path->first )
			{
				clearPath(follower);
			}
			return true;
		}

		const real_t yaw = atan2(dy, dx);
		follower.yaw = yaw;
		// Direct assignment instead of accumulation: applyControlledMovement zeroes
		// vel after clipMove each tick, so the ramp never builds. Assign full speed directly.
		follower.vel_x = cos(yaw) * kFollowMaxSpeed;
		follower.vel_y = sin(yaw) * kFollowMaxSpeed;
		return true;
	}

	void moveDirectlyToward(Entity& follower, real_t targetX, real_t targetY, real_t distance)
	{
		const real_t yaw = atan2(targetY - follower.y, targetX - follower.x);
		follower.yaw = yaw;
		const real_t speed = distance >= kFarFollowDistance ? kFollowMaxSpeed : kFollowMaxSpeed * 0.72;
		follower.vel_x = cos(yaw) * speed;
		follower.vel_y = sin(yaw) * speed;
	}

	void moveDirectlyAwayFrom(Entity& follower, real_t avoidX, real_t avoidY)
	{
		const real_t yaw = atan2(follower.y - avoidY, follower.x - avoidX);
		follower.yaw = yaw + PI;
		follower.vel_x = cos(yaw) * kFollowMaxSpeed * 0.72;
		follower.vel_y = sin(yaw) * kFollowMaxSpeed * 0.72;
	}

	real_t applyControlledMovement(Entity& follower)
	{
		if ( fabs(follower.vel_x) < 0.001 && fabs(follower.vel_y) < 0.001 )
		{
			return 0.0;
		}
		// Apply movement via clipMove, then zero velocity so actPlayer's own
		// handlePlayerMovement + clipMove (which run unconditionally after our
		// controller returns) don't double-apply the same displacement.
		const real_t dist = clipMove(&follower.x, &follower.y, follower.vel_x, follower.vel_y, &follower);
		follower.vel_x = 0.0;
		follower.vel_y = 0.0;
		return dist;
	}

	void logMovementSample(int playerSlot, Entity& follower, Entity& leader, ControllerState& state, real_t movedDistance)
	{
		if ( state.movementDebugSamples >= 5 || ticks < state.nextMovementDebugTick )
		{
			return;
		}

		const real_t dx = follower.x - state.lastX;
		const real_t dy = follower.y - state.lastY;
		const real_t sinceLastSample = sqrt(dx * dx + dy * dy);
		const real_t leaderDx = leader.x - follower.x;
		const real_t leaderDy = leader.y - follower.y;
		const real_t leaderDistance = sqrt(leaderDx * leaderDx + leaderDy * leaderDy);
		printlog("[AIParty] Movement sample slot %d: moved=%.2f since_last=%.2f pos=(%.1f,%.1f) leader_dist=%.1f vel=(%.2f,%.2f).",
			playerSlot,
			movedDistance,
			sinceLastSample,
			follower.x,
			follower.y,
			leaderDistance,
			follower.vel_x,
			follower.vel_y);
		state.lastX = follower.x;
		state.lastY = follower.y;
		state.nextMovementDebugTick = ticks + 2 * TICKS_PER_SECOND;
		++state.movementDebugSamples;
	}

	void logFormationHold(int playerSlot, Entity& follower, Entity& leader, ControllerState& state, int tileX, int tileY, real_t targetDistance)
	{
		if ( state.formationHoldLogged )
		{
			return;
		}
		const real_t leaderDx = leader.x - follower.x;
		const real_t leaderDy = leader.y - follower.y;
		const real_t leaderDistance = sqrt(leaderDx * leaderDx + leaderDy * leaderDy);
		printlog("[AIParty] AI player slot %d holding formation at tile %d,%d: target_dist=%.1f leader_dist=%.1f pos=(%.1f,%.1f).",
			playerSlot,
			tileX,
			tileY,
			targetDistance,
			leaderDistance,
			follower.x,
			follower.y);
		state.formationHoldLogged = true;
	}

	bool shouldHealTarget(Stat& targetStats, int percentThreshold)
	{
		if ( targetStats.MAXHP <= 0 || targetStats.HP <= 0 )
		{
			return false;
		}
		return targetStats.HP * 100 <= targetStats.MAXHP * percentThreshold;
	}

	int healthPercent(Stat& targetStats)
	{
		if ( targetStats.MAXHP <= 0 )
		{
			return 100;
		}
		return static_cast<int>(targetStats.HP * 100 / targetStats.MAXHP);
	}

	real_t entityDistance(Entity& a, Entity& b)
	{
		const real_t dx = a.x - b.x;
		const real_t dy = a.y - b.y;
		return sqrt(dx * dx + dy * dy);
	}

	bool hasAIPlayerRole(Role role)
	{
		for ( int slot = kFirstPlayerSlot; slot < MAXPLAYERS; ++slot )
		{
			const MemberDefinition* member = getMemberForPlayerSlot(slot);
			if ( member && member->character.role == role )
			{
				return true;
			}
		}
		return false;
	}

	bool tryHealerSupport(int playerSlot, Entity& healerEntity, Entity& leader, ControllerState& state)
	{
		const MemberDefinition* member = getMemberForPlayerSlot(playerSlot);
		if ( !member || member->character.role != Role::Healer )
		{
			return false;
		}
		if ( ticks < state.nextSupportTick || !stats[playerSlot] || !stats[0] )
		{
			return false;
		}
		if ( stats[playerSlot]->MP < kHealMpCost )
		{
			return false;
		}

		Stat* targetStats = nullptr;
		Entity* targetEntity = nullptr;
		int targetSlot = -1;
		int targetPercent = 101;
		if ( shouldHealTarget(*stats[0], 70) && entityDistance(healerEntity, leader) <= kHealRange )
		{
			targetStats = stats[0];
			targetEntity = &leader;
			targetSlot = 0;
			targetPercent = healthPercent(*stats[0]);
		}

		for ( int slot = kFirstPlayerSlot; slot < MAXPLAYERS; ++slot )
		{
			if ( targetSlot == 0 )
			{
				break;
			}
			if ( !isAIPlayerSlot(slot) || !stats[slot] || !players[slot] || !players[slot]->entity )
			{
				continue;
			}

			const int threshold = slot == playerSlot ? 50 : 70;
			if ( !shouldHealTarget(*stats[slot], threshold) )
			{
				continue;
			}
			if ( entityDistance(healerEntity, *players[slot]->entity) > kHealRange )
			{
				continue;
			}

			const int percent = healthPercent(*stats[slot]);
			if ( percent < targetPercent )
			{
				targetStats = stats[slot];
				targetEntity = players[slot]->entity;
				targetSlot = slot;
				targetPercent = percent;
			}
		}

		if ( !targetStats || !targetEntity )
		{
			return false;
		}

		const Sint32 previousHP = targetStats->HP;
		targetStats->HP = std::min(targetStats->MAXHP, targetStats->HP + kHealAmount);
		const Sint32 healed = targetStats->HP - previousHP;
		if ( healed <= 0 )
		{
			return false;
		}

		stats[playerSlot]->MP = std::max<Sint32>(0, stats[playerSlot]->MP - kHealMpCost);
		state.nextSupportTick = ticks + kHealCooldownTicks;
		healerEntity.yaw = atan2(targetEntity->y - healerEntity.y, targetEntity->x - healerEntity.x);
		setMode(playerSlot, state, ControllerMode::Heal);
		printlog("[AIParty] AI healer slot %d healed player slot %d for %d HP (mp=%d/%d).",
			playerSlot,
			targetSlot,
			healed,
			stats[playerSlot]->MP,
			stats[playerSlot]->MAXMP);
		if ( targetSlot == 0 )
		{
			messagePlayer(0, MESSAGE_STATUS, "[AIParty] %s heals you for %d HP.", stats[playerSlot]->name, healed);
		}
		else if ( targetSlot > 0 )
		{
			messagePlayer(0, MESSAGE_STATUS, "[AIParty] %s heals %s for %d HP.",
				stats[playerSlot]->name,
				targetStats->name,
				healed);
		}
		return true;
	}

	// Returns true if there is an unobstructed line of sight from `from` to `to`.
	bool hasLineOfSight(Entity& from, Entity& to)
	{
		const real_t dx = to.x - from.x;
		const real_t dy = to.y - from.y;
		const real_t dist = sqrt(dx * dx + dy * dy);
		if ( dist < 1.0 )
		{
			return true;
		}
		const real_t angle = atan2(dy, dx);
		lineTraceTarget(&from, from.x, from.y, angle, dist + 16.0, 0, false, &to);
		return hit.entity == &to;
	}

	bool isAssistTargetValid(Entity& aiEntity, Entity& leader, Entity* target, real_t giveUpRange)
	{
		if ( !target || target == &aiEntity || target == &leader )
		{
			return false;
		}
		if ( target->behavior != &actMonster || !target->monsterIsTargetable() )
		{
			return false;
		}
		Stat* targetStats = target->getStats();
		if ( !targetStats || targetStats->HP <= 0 )
		{
			return false;
		}
		if ( !aiEntity.checkEnemy(target) )
		{
			return false;
		}
		const real_t distFromAI     = entityDistance(aiEntity, *target);
		const real_t distFromLeader = entityDistance(leader, *target);
		if ( distFromAI > giveUpRange && distFromLeader > giveUpRange )
		{
			return false;
		}
		// Require line of sight so AI doesn't attack through walls.
		return hasLineOfSight(aiEntity, *target) || hasLineOfSight(leader, *target);
	}

	Entity* findAssistTarget(Entity& aiEntity, Entity& leader, ControllerState& state, real_t searchRange, real_t giveUpRange, bool preferLeaderThreats)
	{
		Entity* currentTarget = uidToEntity(state.targetUid);
		if ( isAssistTargetValid(aiEntity, leader, currentTarget, giveUpRange) )
		{
			return currentTarget;
		}
		state.targetUid = 0;

		if ( ticks < state.nextTargetScanTick )
		{
			return nullptr;
		}
		state.nextTargetScanTick = ticks + TICKS_PER_SECOND / 2;

		Entity* bestTarget = nullptr;
		real_t bestScore = 0.0;
		for ( node_t* node = map.creatures ? map.creatures->first : nullptr; node != nullptr; node = node->next )
		{
			Entity* candidate = static_cast<Entity*>(node->element);
			if ( !isAssistTargetValid(aiEntity, leader, candidate, searchRange) )
			{
				continue;
			}

			const real_t leaderDistance = entityDistance(leader, *candidate);
			const real_t aiDistance = entityDistance(aiEntity, *candidate);
			const real_t score = preferLeaderThreats ? (leaderDistance * 0.65 + aiDistance * 0.35) : std::min(leaderDistance, aiDistance);
			if ( !bestTarget || score < bestScore )
			{
				bestTarget = candidate;
				bestScore = score;
			}
		}

		if ( bestTarget )
		{
			state.targetUid = bestTarget->getUID();
		}
		return bestTarget;
	}

	bool applyRangedPrototypeHit(int playerSlot, Entity& aiEntity, Entity& target, real_t targetDistance)
	{
		Stat* targetStats = target.getStats();
		if ( !targetStats || targetStats->HP <= 0 )
		{
			return false;
		}

		const Sint32 oldHP = targetStats->HP;
		target.modHP(-kRangedPrototypeDamage);
		const Sint32 damageDone = std::max<Sint32>(0, oldHP - targetStats->HP);
		if ( damageDone <= 0 )
		{
			printlog("[AIParty] AI player slot %d ranged pressure glanced off target uid=%u at distance %.1f.",
				playerSlot,
				target.getUID(),
				targetDistance);
			return true;
		}

		target.monsterAcquireAttackTarget(aiEntity, MONSTER_STATE_PATH, true);
		if ( targetStats->HP <= 0 && oldHP > 0 )
		{
			aiEntity.awardXP(&target, true, true);
		}

		printlog("[AIParty] AI player slot %d ranged hits target uid=%u for %d damage at distance %.1f (hp=%d/%d).",
			playerSlot,
			target.getUID(),
			damageDone,
			targetDistance,
			std::max<Sint32>(0, targetStats->HP),
			targetStats->MAXHP);
		return true;
	}

	// Returns the best offensive spell the caster has MP for, or nullptr.
	// Priority: fireball > lightning > cold > magic missile > forcebolt.
	spell_t* chooseCasterSpell(int playerSlot)
	{
		if ( !stats[playerSlot] || !players[playerSlot] )
		{
			return nullptr;
		}
		static const int kSpellPriority[] = {
			SPELL_FIREBALL, SPELL_LIGHTNING, SPELL_COLD,
			SPELL_MAGICMISSILE, SPELL_FORCEBOLT
		};
		// Spells known by this player slot live in players[slot]->magic.spellList.
		list_t& spellList = players[playerSlot]->magic.spellList;
		for ( int spellID : kSpellPriority )
		{
			spell_t* sp = getSpellFromID(spellID);
			if ( !sp )
			{
				continue;
			}
			// Check caster knows it.
			bool known = false;
			for ( node_t* node = spellList.first; node; node = node->next )
			{
				auto* entry = static_cast<spell_t*>(node->element);
				if ( entry && entry->ID == spellID )
				{
					known = true;
					break;
				}
			}
			if ( !known )
			{
				continue;
			}
			const int cost = getCostOfSpell(sp, players[playerSlot]->entity);
			if ( cost > 0 && stats[playerSlot]->MP >= cost )
			{
				return sp;
			}
		}
		return nullptr; // out of MP or no known offensive spell
	}

	// Caster role: keep distance, cast spells at target.
	// Returns true if the caster took over (caller should skip melee logic).
	bool tryCasterAttack(int playerSlot, Entity& aiEntity, Entity& target, real_t targetDistance, ControllerState& state)
	{
		if ( targetDistance < kCasterPreferredMinRange )
		{
			moveDirectlyAwayFrom(aiEntity, target.x, target.y);
		}
		else if ( targetDistance > kCasterAttackRange )
		{
			moveDirectlyToward(aiEntity, target.x, target.y, targetDistance);
			return true;
		}
		else
		{
			dampVelocity(aiEntity);
		}

		if ( ticks < state.nextAttackTick || aiEntity.skill[9] != 0 )
		{
			return true; // in cooldown or mid-animation, but still controlling movement
		}

		// Re-sync before castSpell, which internally may access players[slot]->entity.
		if ( players[playerSlot] )
		{
			players[playerSlot]->entity = &aiEntity;
		}

		spell_t* sp = chooseCasterSpell(playerSlot);
		if ( sp )
		{
			aiEntity.yaw = atan2(target.y - aiEntity.y, target.x - aiEntity.x);
			castSpell(aiEntity.getUID(), sp, false /*not staff*/, false /*not trap*/);
			target.monsterAcquireAttackTarget(aiEntity, MONSTER_STATE_PATH, true);
			state.nextAttackTick = ticks + kCasterAttackCooldownTicks;
			printlog("[AIParty] AI player slot %d caster casts spell %d at target uid=%u dist=%.1f.",
				playerSlot, sp->ID, target.getUID(), targetDistance);
		}
		else
		{
			// Out of MP - fall back to prototype hit so caster isn't useless.
			state.nextAttackTick = ticks + kCasterAttackCooldownTicks;
			applyRangedPrototypeHit(playerSlot, aiEntity, target, targetDistance);
		}
		return true;
	}

	// -------------------------------------------------------------------------
	// Door navigation: open unlocked closed doors within 1 tile so the AI
	// doesn't get stuck behind them during path-following.
	// -------------------------------------------------------------------------
	void tryOpenNearbyDoors(Entity& aiEntity)
	{
		// Use a tight 1.5-tile radius - only open doors the AI is actually walking into.
		constexpr real_t kDoorRadius = 24.0;

		auto entLists = TileEntityList.getEntitiesWithinRadiusAroundEntity(&aiEntity, 1);
		for ( auto& lst : entLists )
		{
			for ( node_t* node = lst->first; node; node = node->next )
			{
				Entity* door = static_cast<Entity*>(node->element);
				if ( !door || door->behavior != &actDoor )
				{
					continue;
				}
				if ( door->doorStatus != 0 || door->doorLocked )
				{
					continue; // already open or locked - leave it alone
				}
				if ( entityDistance(aiEntity, *door) > kDoorRadius )
				{
					continue;
				}

				// Open in the correct direction based on door orientation (doorDir)
				// and the AI's relative position - same logic as the player-use code.
				if ( !door->doorDir )
				{
					door->doorStatus = 1 + (aiEntity.x > door->x);
				}
				else
				{
					door->doorStatus = 1 + (aiEntity.y < door->y);
				}
				playSoundEntity(door, 21, 64);
				printlog("[AIParty] AI entity uid=%u opened a door.", aiEntity.getUID());
				return; // one door per call
			}
		}
	}

	// -------------------------------------------------------------------------
	// Loot pickup: collect nearby actItem entities and add them to inventory.
	// Equips the item if the matching slot is currently empty.
	// -------------------------------------------------------------------------
	void tryPickupNearbyItems(int playerSlot, Entity& aiEntity, ControllerState& state)
	{
		if ( ticks < state.nextItemScanTick )
		{
			return;
		}
		state.nextItemScanTick = ticks + TICKS_PER_SECOND; // scan once per second

		Stat* myStats = stats[playerSlot];
		if ( !myStats )
		{
			return;
		}

		constexpr real_t kPickupRadius = 32.0; // ~2 tiles

		auto entLists = TileEntityList.getEntitiesWithinRadiusAroundEntity(&aiEntity, 2);
		for ( auto& lst : entLists )
		{
			for ( node_t* node = lst->first; node; node = node->next )
			{
				Entity* itemEntity = static_cast<Entity*>(node->element);
				if ( !itemEntity || itemEntity->behavior != &actItem )
				{
					continue;
				}
				// Let item settle before pickup (avoids grabbing drops that just spawned)
				if ( itemEntity->ticks < TICKS_PER_SECOND )
				{
					continue;
				}
				if ( entityDistance(aiEntity, *itemEntity) > kPickupRadius )
				{
					continue;
				}

				Item* item = newItemFromEntity(itemEntity);
				if ( !item )
				{
					continue;
				}

				// itemPickup always creates a new inventory copy - we own `item` and must free it.
				Item* inventoryItem = itemPickup(playerSlot, item);
				free(item);

				if ( inventoryItem )
				{
					printlog("[AIParty] AI player slot %d picked up '%s'.",
						playerSlot, inventoryItem->getName());

					// Announce to player 0.
					if ( stats[playerSlot] )
					{
						messagePlayer(0, MESSAGE_INTERACTION,
							"[AIParty] %s picks up %s.",
							stats[playerSlot]->name,
							inventoryItem->getName());
					}

					// Auto-equip: equip if slot empty, or if new item is better.
					if ( inventoryItem->status != BROKEN && inventoryItem->beatitude >= 0 )
					{
						Item** slot = itemSlot(myStats, inventoryItem);
						if ( slot )
						{
							bool doEquip = (*slot == nullptr);
							if ( !doEquip && *slot != nullptr )
							{
								const Category cat = itemCategory(inventoryItem);
								if ( cat == WEAPON )
								{
									doEquip = inventoryItem->weaponGetAttack(myStats)
									        > (*slot)->weaponGetAttack(myStats);
								}
								else if ( cat == ARMOR )
								{
									doEquip = inventoryItem->armorGetAC(myStats)
									        > (*slot)->armorGetAC(myStats);
								}
							}
							if ( doEquip )
							{
								equipItem(inventoryItem, slot, playerSlot, false);
								printlog("[AIParty] AI player slot %d auto-equipped '%s'.",
									playerSlot, inventoryItem->getName());
							}
						}
					}

					// Remove item entity from world.
					itemEntity->removeLightField();
					list_RemoveNode(itemEntity->mynode);

					// Process one item per scan tick to avoid iterator invalidation.
					return;
				}
			}
		}
	}

	// -------------------------------------------------------------------------
	// Inventory consumption: use healing/restore potions when stat thresholds
	// are met. Only uses identified, non-cursed potions.
	// -------------------------------------------------------------------------
	void tryConsumeInventoryItems(int playerSlot, Entity& aiEntity, ControllerState& state)
	{
		if ( ticks < state.nextItemConsumeTick )
		{
			return;
		}

		Stat* myStats = stats[playerSlot];
		if ( !myStats )
		{
			return;
		}

		const int hpPct = myStats->MAXHP > 0 ? 100 * myStats->HP / myStats->MAXHP : 100;
		const int mpPct = myStats->MAXMP > 0 ? 100 * myStats->MP / myStats->MAXMP : 100;

		const bool needsHeal   = hpPct < 50;
		const bool needsMana   = mpPct < 30;
		const bool needsCure   = myStats->getEffectActive(EFF_POISONED) > 0
		                      || myStats->getEffectActive(EFF_BLEEDING) > 0;

		if ( !needsHeal && !needsMana && !needsCure )
		{
			return;
		}

		Item* toUse = nullptr;
		for ( node_t* node = myStats->inventory.first; node; node = node->next )
		{
			Item* item = static_cast<Item*>(node->element);
			if ( !item || !item->identified || item->beatitude < 0 )
			{
				continue;
			}
			if ( itemIsEquipped(item, playerSlot) )
			{
				continue;
			}

			bool matches = false;
			if ( needsHeal && (item->type == POTION_HEALING || item->type == POTION_EXTRAHEALING) )
			{
				matches = true;
			}
			else if ( needsMana && item->type == POTION_RESTOREMAGIC )
			{
				matches = true;
			}
			else if ( needsCure && item->type == POTION_CUREAILMENT )
			{
				matches = true;
			}

			if ( matches )
			{
				toUse = item;
				break;
			}
		}

		if ( toUse )
		{
			printlog("[AIParty] AI player slot %d uses '%s' (hp=%d%% mp=%d%%).",
				playerSlot, toUse->getName(), hpPct, mpPct);
			useItem(toUse, playerSlot, &aiEntity);
			// cooldown: don't chug a potion every tick
			state.nextItemConsumeTick = ticks + 2 * TICKS_PER_SECOND;
		}
	}

	bool updateAssistCombat(int playerSlot, Entity& aiEntity, Entity& leader, ControllerState& state)
	{
		const MemberDefinition* member = getMemberForPlayerSlot(playerSlot);
		const Role role = member ? member->character.role : Role::Follow;
		const bool isFighter = role == Role::Fighter;
		const bool isRanged  = role == Role::Ranged;
		const bool isCaster  = role == Role::Caster;
		const bool isHealer  = role == Role::Healer;

		// Healer: only enters combat if an enemy is immediately adjacent.
		// Otherwise stays in formation and lets fighters/ranged handle combat.
		const real_t healerEngageRange = kHealerMeleeEngageRange;

		const real_t searchRange =
			isFighter ? kFighterAssistSearchRange :
			isRanged  ? kRangedAssistSearchRange  :
			isCaster  ? kCasterAssistSearchRange  :
			isHealer  ? healerEngageRange          :
			            kAssistSearchRange;
		const real_t giveUpRange =
			isFighter ? kFighterAssistGiveUpRange :
			isRanged  ? kRangedAssistGiveUpRange  :
			isCaster  ? kCasterAssistGiveUpRange  :
			isHealer  ? healerEngageRange * 1.5f  :
			            kAssistGiveUpRange;
		const real_t attackRange =
			isFighter ? kFighterAttackRange :
			isRanged  ? kRangedAttackRange  :
			isCaster  ? kCasterAttackRange  :
			            kMeleeAttackRange;
		const int attackCooldown =
			isFighter ? kFighterAttackCooldownTicks :
			isRanged  ? kRangedAttackCooldownTicks  :
			isCaster  ? kCasterAttackCooldownTicks  :
			            kAttackCooldownTicks;

		Entity* target = findAssistTarget(aiEntity, leader, state, searchRange, giveUpRange, isFighter);
		if ( !target )
		{
			setMode(playerSlot, state, ControllerMode::Follow);
			return false;
		}

		setMode(playerSlot, state, ControllerMode::Assist);
		clearPath(aiEntity);
		const real_t targetDistance = entityDistance(aiEntity, *target);
		aiEntity.yaw = atan2(target->y - aiEntity.y, target->x - aiEntity.x);
		aiEntity.monsterTarget = target->getUID();
		aiEntity.monsterTargetX = target->x;
		aiEntity.monsterTargetY = target->y;

		if ( isHealer && targetDistance > kMeleeAttackRange )
		{
			state.targetUid = 0;
			aiEntity.monsterTarget = 0;
			setMode(playerSlot, state, ControllerMode::Follow);
			return false;
		}

		// Caster: delegate entirely to tryCasterAttack.
		if ( isCaster )
		{
			return tryCasterAttack(playerSlot, aiEntity, *target, targetDistance, state);
		}

		if ( isRanged && targetDistance < kRangedPreferredMinRange )
		{
			moveDirectlyAwayFrom(aiEntity, target->x, target->y);
		}
		else if ( targetDistance > attackRange )
		{
			moveDirectlyToward(aiEntity, target->x, target->y, targetDistance);
			return true;
		}
		else
		{
			dampVelocity(aiEntity);
		}
		if ( ticks >= state.nextAttackTick && aiEntity.skill[9] == 0 )
		{
			const int attackPose = 1 + (playerSlot % 3);
			const int charge = Stat::getMaxAttackCharge(stats[playerSlot]);

			// Re-sync entity pointer immediately before attack() -- attack() dereferences
			// players[slot]->entity internally and it can be null for AI slots.
			if ( players[playerSlot] )
			{
				players[playerSlot]->entity = &aiEntity;
			}

			if ( isRanged )
			{
				// Use native ranged attack (bow/arrow) if the slot has a ranged weapon.
				const bool hasRangedWeapon = stats[playerSlot]->weapon
					&& isRangedWeapon(*stats[playerSlot]->weapon);
				if ( hasRangedWeapon )
				{
					aiEntity.attack(attackPose, charge, nullptr);
					target->monsterAcquireAttackTarget(aiEntity, MONSTER_STATE_PATH, true);
					state.nextAttackTick = ticks + attackCooldown;
					printlog("[AIParty] AI player slot %d ranged fires at target uid=%u dist=%.1f.",
						playerSlot, target->getUID(), targetDistance);
				}
				else
				{
					state.nextAttackTick = ticks + attackCooldown;
					applyRangedPrototypeHit(playerSlot, aiEntity, *target, targetDistance);
				}
				return true;
			}

			aiEntity.attack(attackPose, charge, target);
			target->monsterAcquireAttackTarget(aiEntity, isFighter ? MONSTER_STATE_ATTACK : MONSTER_STATE_PATH, true);
			state.nextAttackTick = ticks + attackCooldown;
			printlog("[AIParty] AI player slot %d%s attacks target uid=%u at distance %.1f.",
				playerSlot,
				isFighter ? " fighter" : "",
				target->getUID(),
				targetDistance);
		}
		return true;
	}

	void spawnDevTestEnemyNearLeader(Entity& leader)
	{
		if ( devTestEnemySpawned || !isDevTestEnemyEnabled() )
		{
			return;
		}

		const int enemyCount = hasAIPlayerRole(Role::Fighter) ? kDevTestEnemyCountWithFighter : kDevTestEnemyCountDefault;
		int spawned = 0;
		for ( int i = 0; i < enemyCount; ++i )
		{
			const real_t angle = leader.yaw + (i - (enemyCount - 1) / 2.0) * 0.65;
			const real_t spawnX = leader.x + kDevTestEnemyRadius * cos(angle);
			const real_t spawnY = leader.y + kDevTestEnemyRadius * sin(angle);
			Entity* testEnemy = summonMonster(RAT, static_cast<long>(spawnX), static_cast<long>(spawnY), true);
			if ( !testEnemy )
			{
				continue;
			}

			testEnemy->monsterAcquireAttackTarget(leader, MONSTER_STATE_PATH, true);
			++spawned;
			printlog("[AIParty] Spawned dev test enemy %d/%d uid=%u near player 0 for AI party combat/heal validation.",
				spawned,
				enemyCount,
				testEnemy->getUID());
		}

		devTestEnemySpawned = true;
		printlog("[AIParty] Dev test enemy wave spawned %d/%d enemy(s).",
			spawned,
			enemyCount);
	}

	// Urgency mode: player 0 is dead -- find and trigger the exit so they can respawn.
	// Returns true if urgency is active for this slot (caller should skip normal logic).
	bool updateUrgencyMode(int playerSlot, Entity& aiEntity, ControllerState& state)
	{
		// Check whether urgency should be active.
		if ( !stats[0] || stats[0]->HP > 0 )
		{
			// Player 0 alive -- exit urgency if we were in it.
			if ( state.mode == ControllerMode::Urgency )
			{
				setMode(playerSlot, state, ControllerMode::Follow);
				state.urgencyExitUid = 0;
			}
			return false;
		}

		setMode(playerSlot, state, ControllerMode::Urgency);

		// Announce once per urgency episode (from any slot).
		if ( !urgencyAnnounced )
		{
			messagePlayer(0, MESSAGE_STATUS, "[AIParty] Your companions are heading for the exit...");
			urgencyAnnounced = true;
		}

		// Find exit entity if we don't have one cached.
		if ( !uidToEntity(state.urgencyExitUid) )
		{
			state.urgencyExitUid = 0;
			for ( node_t* node = map.entities->first; node; node = node->next )
			{
				Entity* e = static_cast<Entity*>(node->element);
				if ( !e )
				{
					continue;
				}
				if ( e->behavior == &actLadder || e->behavior == &actLadderUp )
				{
					state.urgencyExitUid = e->getUID();
					printlog("[AIParty] Urgency: slot %d targeting exit uid=%u.", playerSlot, state.urgencyExitUid);
					break;
				}
			}
			if ( !state.urgencyExitUid )
			{
				// No exit found -- stay in formation and wait.
				return true;
			}
		}

		Entity* exitEntity = uidToEntity(state.urgencyExitUid);
		if ( !exitEntity )
		{
			state.urgencyExitUid = 0;
			return true;
		}

		const real_t dx = exitEntity->x - aiEntity.x;
		const real_t dy = exitEntity->y - aiEntity.y;
		const real_t dist = sqrt(dx * dx + dy * dy);

		// When close enough, count how many AI slots have reached the exit.
		// Once all active AI slots are on it, trigger loadnextlevel directly.
		constexpr real_t kExitTriggerRange = 24.0;
		if ( dist <= kExitTriggerRange )
		{
			dampVelocity(aiEntity);
			// Check if every active AI slot is also at the exit.
			bool allArrived = true;
			for ( int s = kFirstPlayerSlot; s < MAXPLAYERS; ++s )
			{
				if ( !isAIPlayerSlot(s) || !players[s] || !players[s]->entity )
				{
					continue;
				}
				if ( stats[s] && stats[s]->HP <= 0 )
				{
					continue; // dead AI slot -- doesn't count
				}
				const real_t sdx = exitEntity->x - players[s]->entity->x;
				const real_t sdy = exitEntity->y - players[s]->entity->y;
				if ( sqrt(sdx * sdx + sdy * sdy) > kExitTriggerRange )
				{
					allArrived = false;
					break;
				}
			}
			if ( allArrived )
			{
				printlog("[AIParty] All AI slots reached exit uid=%u -- triggering next level.", state.urgencyExitUid);
				loadnextlevel = true;
			}
			return true;
		}

		// Path toward the exit.
		const int exitTileX = static_cast<int>(floor(exitEntity->x / 16.0));
		const int exitTileY = static_cast<int>(floor(exitEntity->y / 16.0));
		const bool needPath = !aiEntity.path || !aiEntity.path->first
			|| ticks >= state.nextPathTick;
		if ( needPath )
		{
			clearPath(aiEntity);
			aiEntity.path = generatePath(
				static_cast<int>(floor(aiEntity.x / 16.0)),
				static_cast<int>(floor(aiEntity.y / 16.0)),
				exitTileX,
				exitTileY,
				&aiEntity,
				nullptr,
				GENERATE_PATH_ALLY_FOLLOW);
			state.nextPathTick = ticks + kPathRefreshTicks;
		}

		if ( !followCurrentPath(aiEntity) )
		{
			moveDirectlyToward(aiEntity, exitEntity->x, exitEntity->y, dist);
		}
		applyControlledMovement(aiEntity);
		return true;
	}

	void applyDevTestDamage(Entity& leader)
	{
		if ( devTestLeaderDamaged || !isDevTestEnemyEnabled() || !devTestEnemySpawned || !stats[0] )
		{
			return;
		}
		if ( stats[0]->MAXHP <= 1 || stats[0]->HP <= 0 )
		{
			return;
		}

		const Sint32 woundPercent = hasAIPlayerRole(Role::Fighter) ? 55 : 65;
		const Sint32 targetHP = std::max<Sint32>(1, stats[0]->MAXHP * woundPercent / 100);
		if ( stats[0]->HP > targetHP )
		{
			const Sint32 previousHP = stats[0]->HP;
			stats[0]->HP = targetHP;
			printlog("[AIParty] Dev test wounded player 0 for heal validation: hp=%d/%d (was %d).",
				stats[0]->HP,
				stats[0]->MAXHP,
				previousHP);
		}

		for ( int slot = kFirstPlayerSlot; slot < MAXPLAYERS; ++slot )
		{
			if ( !isAIPlayerSlot(slot) || slot == kFirstPlayerSlot || !stats[slot] )
			{
				continue;
			}

			const Sint32 allyTargetHP = std::max<Sint32>(1, stats[slot]->MAXHP * woundPercent / 100);
			if ( stats[slot]->MAXHP > 1 && stats[slot]->HP > allyTargetHP )
			{
				const Sint32 previousHP = stats[slot]->HP;
				stats[slot]->HP = allyTargetHP;
				printlog("[AIParty] Dev test wounded AI player slot %d for ally-heal validation: hp=%d/%d (was %d).",
					slot,
					stats[slot]->HP,
					stats[slot]->MAXHP,
					previousHP);
			}
			break;
		}

		devTestLeaderDamaged = true;
		(void)leader;
	}
}

bool updatePlayerController(Entity& playerEntity)
{
	const int playerSlot = playerEntity.skill[2];
	if ( multiplayer != SINGLE || splitscreen || playerSlot <= 0 || playerSlot >= MAXPLAYERS )
	{
		return false;
	}
	if ( !isEnabled() || !isAIPlayerSlot(playerSlot) )
	{
		return false;
	}
	if ( !players[playerSlot] || !players[0] )
	{
		return false;
	}
	if ( players[playerSlot]->isLocalPlayer() || !players[0]->entity || !stats[playerSlot] || stats[playerSlot]->HP <= 0 )
	{
		clearPath(playerEntity);
		return false;
	}
	if ( !playerEntity.isMobile() || gamePaused )
	{
		clearPath(playerEntity);
		dampVelocity(playerEntity);
		return true;
	}

	// AI party members don't eat or drink, so prevent them from starving.
	// Pin HUNGER to max each tick so handleEffects never applies starvation damage.
	if ( stats[playerSlot] )
	{
		stats[playerSlot]->HUNGER = 1500;
	}

	Entity& leader = *players[0]->entity;
	ControllerState& state = controllerStates[playerSlot];

	// Loot pickup and potion consumption run unconditionally each tick (rate-limited internally).
	tryPickupNearbyItems(playerSlot, playerEntity, state);
	tryConsumeInventoryItems(playerSlot, playerEntity, state);
	// Open unlocked doors in the way -- called every tick, cheap scan.
	tryOpenNearbyDoors(playerEntity);

	if ( playerSlot == kFirstPlayerSlot )
	{
		spawnDevTestEnemyNearLeader(leader);
		applyDevTestDamage(leader);
	}

	if ( !controllerAnnounced[playerSlot] )
	{
		printlog("[AIParty] Controller active for AI player slot %d using follower-style formation/pathing.", playerSlot);
		controllerAnnounced[playerSlot] = true;
	}

	if ( state.leaderUid != leader.getUID() )
	{
		state = ControllerState();
		state.leaderUid = leader.getUID();
		state.lastX = playerEntity.x;
		state.lastY = playerEntity.y;
		clearPath(playerEntity);
	}

	const real_t leaderDx = leader.x - playerEntity.x;
	const real_t leaderDy = leader.y - playerEntity.y;
	const real_t leaderDistance = sqrt(leaderDx * leaderDx + leaderDy * leaderDy);
	if ( leaderDistance > kTeleportCatchupDistance )
	{
		playerEntity.x = leader.x - 24.0 * cos(leader.yaw);
		playerEntity.y = leader.y - 24.0 * sin(leader.yaw);
		playerEntity.vel_x = 0.0;
		playerEntity.vel_y = 0.0;
		playerEntity.yaw = leader.yaw;
		clearPath(playerEntity);
		printlog("[AIParty] Warped AI player slot %d back near player 0 after falling %.1f units behind.",
			playerSlot, leaderDistance);
		return true;
	}

	if ( updateUrgencyMode(playerSlot, playerEntity, state) )
	{
		return true;
	}

	if ( tryHealerSupport(playerSlot, playerEntity, leader, state) )
	{
		applyControlledMovement(playerEntity);
		return true;
	}

	if ( updateAssistCombat(playerSlot, playerEntity, leader, state) )
	{
		const real_t moved = applyControlledMovement(playerEntity);
		logMovementSample(playerSlot, playerEntity, leader, state, moved);
		return true;
	}

	int targetTileX = -1;
	int targetTileY = -1;
	if ( !getFormationTile(playerEntity, leader, playerSlot, targetTileX, targetTileY) )
	{
		moveDirectlyToward(playerEntity, leader.x, leader.y, leaderDistance);
		const real_t moved = applyControlledMovement(playerEntity);
		logMovementSample(playerSlot, playerEntity, leader, state, moved);
		return true;
	}

	const real_t targetX = targetTileX * 16 + 8;
	const real_t targetY = targetTileY * 16 + 8;
	const real_t targetDx = targetX - playerEntity.x;
	const real_t targetDy = targetY - playerEntity.y;
	const real_t targetDistance = sqrt(targetDx * targetDx + targetDy * targetDy);
	if ( targetDistance <= kFormationStopDistance )
	{
		clearPath(playerEntity);
		dampVelocity(playerEntity);
		logFormationHold(playerSlot, playerEntity, leader, state, targetTileX, targetTileY, targetDistance);
		return true;
	}

	const bool targetTileChanged = targetTileX != state.targetTileX || targetTileY != state.targetTileY;
	const bool shouldRefreshPath =
		!playerEntity.path
		|| !playerEntity.path->first
		|| targetTileChanged
		|| ticks >= state.nextPathTick;

	if ( targetDistance >= kFollowStartDistance && shouldRefreshPath )
	{
		requestPathToFormation(playerEntity, state, targetTileX, targetTileY);
	}
	else if ( targetTileChanged )
	{
		// Target tile changed but we're close enough to walk directly -- skip path gen.
		state.targetTileX = targetTileX;
		state.targetTileY = targetTileY;
	}

	if ( followCurrentPath(playerEntity) )
	{
		const real_t moved = applyControlledMovement(playerEntity);
		logMovementSample(playerSlot, playerEntity, leader, state, moved);
		return true;
	}

	moveDirectlyToward(playerEntity, targetX, targetY, targetDistance);
	const real_t moved = applyControlledMovement(playerEntity);
	logMovementSample(playerSlot, playerEntity, leader, state, moved);
	if ( ticks >= state.nextDebugTick )
	{
		printlog("[AIParty] AI player slot %d using direct fallback toward formation tile %d,%d after %d path failures.",
			playerSlot, targetTileX, targetTileY, state.pathFailCount);
		state.nextDebugTick = ticks + 5 * TICKS_PER_SECOND;
	}
	return true;
}

void onLevelChange()
{
	for ( int i = 0; i < MAXPLAYERS; ++i )
	{
		controllerStates[i] = ControllerState();
	}
	urgencyAnnounced = false;
	devTestEnemySpawned = false;
	devTestLeaderDamaged = false;
	for ( int i = 0; i < MAXPLAYERS; ++i )
	{
		controllerAnnounced[i] = false;
	}
}

}
