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
#include "../stat.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <utility>

namespace Companions::AIParty
{

namespace
{
	constexpr real_t kFormationStopDistance = 18.0;
	constexpr real_t kFollowStartDistance = 36.0;
	constexpr real_t kFarFollowDistance = 144.0;
	constexpr real_t kTeleportCatchupDistance = 640.0;
	constexpr real_t kPathNodeReachedDistance = 4.0;
	constexpr real_t kFollowAcceleration = 0.075;
	constexpr real_t kFollowMaxSpeed = 0.55;
	constexpr int kPathRefreshTicks = TICKS_PER_SECOND;
	constexpr int kPathFailBackoffTicks = TICKS_PER_SECOND / 2;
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
		Heal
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
		real_t lastX = 0.0;
		real_t lastY = 0.0;
		ControllerMode mode = ControllerMode::Follow;
		int pathFailCount = 0;
		int movementDebugSamples = 0;
		bool formationHoldLogged = false;
	};

	ControllerState controllerStates[MAXPLAYERS] = {};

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

		constexpr int kSearchRadius = 2;
		int bestScore = 0;
		bool found = false;
		for ( int radius = 0; radius <= kSearchRadius; ++radius )
		{
			for ( int y = baseTileY - radius; y <= baseTileY + radius; ++y )
			{
				for ( int x = baseTileX - radius; x <= baseTileX + radius; ++x )
				{
					if ( std::max(abs(x - baseTileX), abs(y - baseTileY)) != radius )
					{
						continue;
					}
					if ( !isTileWalkable(follower, x, y) )
					{
						continue;
					}
					const int score = static_cast<int>(pow(follower.x / 16.0 - x, 2) + pow(follower.y / 16.0 - y, 2));
					if ( !found || score < bestScore )
					{
						outTileX = x;
						outTileY = y;
						bestScore = score;
						found = true;
					}
				}
			}
			if ( found )
			{
				return true;
			}
		}
		return false;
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
		follower.vel_x += cos(yaw) * kFollowAcceleration;
		follower.vel_y += sin(yaw) * kFollowAcceleration;
		capVelocity(follower, kFollowMaxSpeed);
		return true;
	}

	void moveDirectlyToward(Entity& follower, real_t targetX, real_t targetY, real_t distance)
	{
		const real_t yaw = atan2(targetY - follower.y, targetX - follower.x);
		follower.yaw = yaw;
		const real_t maxSpeed = distance >= kFarFollowDistance ? kFollowMaxSpeed : kFollowMaxSpeed * 0.72;
		follower.vel_x += cos(yaw) * kFollowAcceleration;
		follower.vel_y += sin(yaw) * kFollowAcceleration;
		capVelocity(follower, maxSpeed);
	}

	void moveDirectlyAwayFrom(Entity& follower, real_t avoidX, real_t avoidY)
	{
		const real_t yaw = atan2(follower.y - avoidY, follower.x - avoidX);
		follower.yaw = yaw + PI;
		follower.vel_x += cos(yaw) * kFollowAcceleration;
		follower.vel_y += sin(yaw) * kFollowAcceleration;
		capVelocity(follower, kFollowMaxSpeed * 0.72);
	}

	real_t applyControlledMovement(Entity& follower)
	{
		if ( fabs(follower.vel_x) < 0.001 && fabs(follower.vel_y) < 0.001 )
		{
			return 0.0;
		}
		return clipMove(&follower.x, &follower.y, follower.vel_x, follower.vel_y, &follower);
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
		return entityDistance(leader, *target) <= giveUpRange || entityDistance(aiEntity, *target) <= giveUpRange;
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
		for ( node_t* node = map.creatures->first; node != nullptr; node = node->next )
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

	bool updateAssistCombat(int playerSlot, Entity& aiEntity, Entity& leader, ControllerState& state)
	{
		const MemberDefinition* member = getMemberForPlayerSlot(playerSlot);
		const bool isFighter = member && member->character.role == Role::Fighter;
		const bool isRanged = member && member->character.role == Role::Ranged;
		const real_t searchRange = isFighter ? kFighterAssistSearchRange : (isRanged ? kRangedAssistSearchRange : kAssistSearchRange);
		const real_t giveUpRange = isFighter ? kFighterAssistGiveUpRange : (isRanged ? kRangedAssistGiveUpRange : kAssistGiveUpRange);
		const real_t attackRange = isFighter ? kFighterAttackRange : (isRanged ? kRangedAttackRange : kMeleeAttackRange);
		const int attackCooldown = isFighter ? kFighterAttackCooldownTicks : (isRanged ? kRangedAttackCooldownTicks : kAttackCooldownTicks);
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

			if ( isRanged )
			{
				// Use native ranged attack (bow/arrow) if the slot has a ranged weapon.
				// players[playerSlot]->entity is kept in sync with the AI entity at the
				// top of actPlayer(), which allows Entity::attack() to dereference it safely.
				const bool hasRangedWeapon = stats[playerSlot]->weapon
					&& isRangedWeapon(*stats[playerSlot]->weapon);
				if ( hasRangedWeapon )
				{
					aiEntity.attack(attackPose, charge, nullptr); // nullptr = no melee target; bow fires in yaw direction
					target->monsterAcquireAttackTarget(aiEntity, MONSTER_STATE_PATH, true);
					state.nextAttackTick = ticks + attackCooldown;
					printlog("[AIParty] AI player slot %d ranged fires at target uid=%u dist=%.1f.",
						playerSlot, target->getUID(), targetDistance);
				}
				else
				{
					// Fallback: no bow equipped — use prototype direct damage.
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

	Entity& leader = *players[0]->entity;
	ControllerState& state = controllerStates[playerSlot];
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

	const bool shouldRefreshPath =
		!playerEntity.path
		|| !playerEntity.path->first
		|| targetTileX != state.targetTileX
		|| targetTileY != state.targetTileY
		|| ticks >= state.nextPathTick;

	if ( targetDistance >= kFollowStartDistance && shouldRefreshPath )
	{
		requestPathToFormation(playerEntity, state, targetTileX, targetTileY);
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

}
