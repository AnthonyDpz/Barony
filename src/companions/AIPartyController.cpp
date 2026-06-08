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
	bool controllerAnnounced[MAXPLAYERS] = {};
	bool devTestEnemySpawned = false;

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

	real_t entityDistance(Entity& a, Entity& b)
	{
		const real_t dx = a.x - b.x;
		const real_t dy = a.y - b.y;
		return sqrt(dx * dx + dy * dy);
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
		if ( shouldHealTarget(*stats[0], 70) && entityDistance(healerEntity, leader) <= kHealRange )
		{
			targetStats = stats[0];
			targetEntity = &leader;
			targetSlot = 0;
		}
		else if ( shouldHealTarget(*stats[playerSlot], 50) )
		{
			targetStats = stats[playerSlot];
			targetEntity = &healerEntity;
			targetSlot = playerSlot;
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

	Entity* findAssistTarget(Entity& aiEntity, Entity& leader, ControllerState& state)
	{
		Entity* currentTarget = uidToEntity(state.targetUid);
		if ( isAssistTargetValid(aiEntity, leader, currentTarget, kAssistGiveUpRange) )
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
			if ( !isAssistTargetValid(aiEntity, leader, candidate, kAssistSearchRange) )
			{
				continue;
			}

			const real_t leaderDistance = entityDistance(leader, *candidate);
			const real_t aiDistance = entityDistance(aiEntity, *candidate);
			const real_t score = std::min(leaderDistance, aiDistance);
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

	bool updateAssistCombat(int playerSlot, Entity& aiEntity, Entity& leader, ControllerState& state)
	{
		Entity* target = findAssistTarget(aiEntity, leader, state);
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

		if ( targetDistance > kMeleeAttackRange )
		{
			moveDirectlyToward(aiEntity, target->x, target->y, targetDistance);
			return true;
		}

		dampVelocity(aiEntity);
		if ( ticks >= state.nextAttackTick && aiEntity.skill[9] == 0 )
		{
			const int attackPose = 1 + (playerSlot % 3);
			const int charge = Stat::getMaxAttackCharge(stats[playerSlot]);
			aiEntity.attack(attackPose, charge, target);
			target->monsterAcquireAttackTarget(aiEntity, MONSTER_STATE_PATH, true);
			state.nextAttackTick = ticks + kAttackCooldownTicks;
			printlog("[AIParty] AI player slot %d attacks target uid=%u at distance %.1f.",
				playerSlot,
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

		const real_t spawnX = leader.x + 64.0 * cos(leader.yaw);
		const real_t spawnY = leader.y + 64.0 * sin(leader.yaw);
		Entity* testEnemy = summonMonster(RAT, static_cast<long>(spawnX), static_cast<long>(spawnY), true);
		if ( !testEnemy )
		{
			return;
		}

		testEnemy->monsterAcquireAttackTarget(leader, MONSTER_STATE_PATH, true);
		devTestEnemySpawned = true;
		printlog("[AIParty] Spawned dev test enemy uid=%u near player 0 for AI party combat validation.",
			testEnemy->getUID());
	}
}

bool updatePlayerController(Entity& playerEntity)
{
	const int playerSlot = playerEntity.skill[2];
	if ( multiplayer != SINGLE || splitscreen || playerSlot <= 0 || playerSlot >= MAXPLAYERS )
	{
		return false;
	}
	if ( !isEnabled() || !usesPlayerSlot(playerSlot) )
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
