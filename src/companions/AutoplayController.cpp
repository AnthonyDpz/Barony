/*-------------------------------------------------------------------------------

	BARONY - AutoplayController
	Desc: Autoplay AI for player 0 (and optionally other local slots).
	      Toggle with F9. The bot explores the level, loots items, equips
	      upgrades matching its class/race, kills monsters, activates switches,
	      opens doors, and descends to the next level via the ladder/trapdoor.

-------------------------------------------------------------------------------*/

#include "AutoplayController.hpp"

#include "../entity.hpp"
#include "../game.hpp"
#include "../main.hpp"
#include "../collision.hpp"
#include "../monster.hpp"
#include "../net.hpp"
#include "../paths.hpp"
#include "../player.hpp"
#include "../stat.hpp"
#include "../items.hpp"
#include "../messages.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>

// selectedEntity is declared in player.hpp (already included above)
// inrange is declared in game.hpp (already included above)

namespace Autoplay
{

// ---------------------------------------------------------------------------
// Constants
// ---------------------------------------------------------------------------
namespace
{
	constexpr real_t kSearchRadius        = 320.0;  // world-units, scan range for targets
	constexpr real_t kMonsterSearchRadius = 192.0;
	constexpr real_t kDoorSearchRadius    = 256.0;
	constexpr real_t kLadderSearchRadius  = 4096.0; // look across the level for the exit
	constexpr real_t kInteractRange       = TOUCHRANGE - 2.0; // get this close before triggering
	constexpr real_t kLadderInteractRange = 72.0;
	constexpr real_t kAttackRange         = 28.0;
	constexpr real_t kStopFollowDistance  = 14.0;
	constexpr real_t kMoveAccel           = 0.18;
	constexpr real_t kMoveMaxSpeed        = 1.15;
	constexpr real_t kPathNodeReached     = 4.0;
	constexpr int    kPathRefreshTicks    = TICKS_PER_SECOND;
	constexpr int    kPathFailBackoff     = TICKS_PER_SECOND / 3;
	constexpr int    kAttackCooldown      = TICKS_PER_SECOND;
	constexpr int    kEquipScanCooldown   = TICKS_PER_SECOND * 2;
	constexpr int    kSwitchInteractHold  = 1; // one effective toggle; switches flip every selected tick
	constexpr int    kLadderInteractHold  = 8; // ticks we keep selectedEntity on the ladder
	constexpr int    kStateAnnounceInterval = 5 * TICKS_PER_SECOND;
	constexpr int    kIdleScanCooldown    = TICKS_PER_SECOND / 2;
	constexpr int    kStuckSampleTicks    = TICKS_PER_SECOND;
	constexpr int    kStuckSamplesToRecover = 3;
	constexpr int    kRecoveryTicks       = TICKS_PER_SECOND / 2;
	constexpr int    kSkipTargetTicks     = TICKS_PER_SECOND * 30;
	constexpr real_t kStuckMinMove        = 3.0;
	constexpr real_t kStuckMinTargetDistance = 32.0;
	constexpr real_t kRecoveryDistance    = 32.0;
}

// ---------------------------------------------------------------------------
// State
// ---------------------------------------------------------------------------
enum class BotState
{
	Idle,
	SeekMonster,
	SeekItem,
	SeekSwitch,
	SeekDoor,
	SeekLadder,
	InteractSwitch,
	InteractLadder,
};

struct BotCtrlState
{
	bool      enabled              = false;
	BotState  state                = BotState::Idle;
	Uint32    targetUid            = 0;
	int       targetTileX          = -1;
	int       targetTileY          = -1;
	Uint32    nextPathTick         = 0;
	Uint32    nextAttackTick       = 0;
	Uint32    nextEquipScanTick    = 0;
	Uint32    nextTargetScanTick   = 0;
	Uint32    nextStateAnnounceTick= 0;
	Uint32    nextStuckSampleTick  = 0;
	Uint32    recoveryUntil        = 0;
	Uint32    skippedTargetUid     = 0;
	Uint32    skippedTargetUntil   = 0;
	Uint32    interactHoldEnd      = 0;
	BotState  skippedTargetState   = BotState::Idle;
	real_t    lastSampleX          = 0.0;
	real_t    lastSampleY          = 0.0;
	real_t    recoveryX            = 0.0;
	real_t    recoveryY            = 0.0;
	int       pathFailCount        = 0;
	int       stuckSamples         = 0;
	bool      switchAlreadyUsed[256] = {};  // uid % 256 bloom filter
};

static BotCtrlState g_bots[MAXPLAYERS];

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------
static const char* stateName(BotState s);
static void setState(int playerNum, BotCtrlState& bot, BotState next);

static real_t dist2(real_t ax, real_t ay, real_t bx, real_t by)
{
	const real_t dx = ax - bx;
	const real_t dy = ay - by;
	return sqrt(dx*dx + dy*dy);
}

static bool tileWalkable(Entity& self, int tx, int ty)
{
	if ( tx < 0 || ty < 0 || tx >= map.width || ty >= map.height )
	{
		return false;
	}
	return !checkObstacle((tx << 4) + 8, (ty << 4) + 8, &self, nullptr);
}

static void clearPath(Entity& e)
{
	if ( e.path )
	{
		list_FreeAll(e.path);
		free(e.path);
		e.path = nullptr;
	}
}

static void resetStuckTracking(Entity& self, BotCtrlState& bot)
{
	bot.nextStuckSampleTick = ticks + kStuckSampleTicks;
	bot.lastSampleX = self.x;
	bot.lastSampleY = self.y;
	bot.stuckSamples = 0;
}

static bool isSkippedTarget(const BotCtrlState& bot, const Entity* e, BotState state)
{
	if ( !e ) { return false; }
	if ( ticks >= bot.skippedTargetUntil ) { return false; }
	return bot.skippedTargetUid == e->getUID() && bot.skippedTargetState == state;
}

static void dampVel(Entity& e)
{
	e.vel_x *= 0.70;
	e.vel_y *= 0.70;
	if ( fabs(e.vel_x) < 0.01 ) { e.vel_x = 0.0; }
	if ( fabs(e.vel_y) < 0.01 ) { e.vel_y = 0.0; }
}

static void capVel(Entity& e, real_t maxSpeed)
{
	const real_t sp = sqrt(e.vel_x*e.vel_x + e.vel_y*e.vel_y);
	if ( sp > maxSpeed && sp > 0.001 )
	{
		const real_t sc = maxSpeed / sp;
		e.vel_x *= sc;
		e.vel_y *= sc;
	}
}

static void moveToward(Entity& e, real_t tx, real_t ty)
{
	const real_t yaw = atan2(ty - e.y, tx - e.x);
	e.yaw = yaw;
	e.vel_x += cos(yaw) * kMoveAccel;
	e.vel_y += sin(yaw) * kMoveAccel;
	capVel(e, kMoveMaxSpeed);
}

static bool requestPath(Entity& self, BotCtrlState& bot, int tx, int ty)
{
	clearPath(self);
	self.path = generatePath(
		static_cast<int>(floor(self.x / 16.0)),
		static_cast<int>(floor(self.y / 16.0)),
		tx, ty, &self, nullptr, GENERATE_PATH_ALLY_FOLLOW);

	if ( self.path && self.path->first )
	{
		bot.targetTileX  = tx;
		bot.targetTileY  = ty;
		bot.pathFailCount = std::max(0, bot.pathFailCount - 1);
		bot.nextPathTick  = ticks + kPathRefreshTicks;
		return true;
	}
	clearPath(self);
	bot.pathFailCount = std::min(8, bot.pathFailCount + 1);
	bot.nextPathTick  = ticks + kPathFailBackoff * bot.pathFailCount;
	return false;
}

// Follow the current path one step; returns true if path is still active.
static bool followPath(Entity& self)
{
	if ( !self.path || !self.path->first ) { return false; }
	auto* node = static_cast<pathnode_t*>(self.path->first->element);
	const real_t tx = node->x * 16 + 8;
	const real_t ty = node->y * 16 + 8;
	const real_t d  = dist2(self.x, self.y, tx, ty);
	if ( d <= kPathNodeReached )
	{
		list_RemoveNode(self.path->first);
		if ( !self.path->first ) { clearPath(self); }
		return true;
	}
	moveToward(self, tx, ty);
	return true;
}

static real_t applyMove(Entity& self)
{
	if ( fabs(self.vel_x) < 0.001 && fabs(self.vel_y) < 0.001 ) { return 0.0; }
	return clipMove(&self.x, &self.y, self.vel_x, self.vel_y, &self);
}

// Approach `tx,ty`; use pathfinding if far, direct if close.
// Returns distance remaining to the target.
static real_t approachPoint(Entity& self, BotCtrlState& bot, real_t tx, real_t ty)
{
	const real_t d = dist2(self.x, self.y, tx, ty);
	if ( d <= kStopFollowDistance )
	{
		dampVel(self);
		applyMove(self);
		return d;
	}

	const int destTx = static_cast<int>(floor(tx / 16.0));
	const int destTy = static_cast<int>(floor(ty / 16.0));

	const bool needPath =
		!self.path || !self.path->first
		|| destTx != bot.targetTileX
		|| destTy != bot.targetTileY
		|| ticks >= bot.nextPathTick;

	if ( needPath && d > 24.0 )
	{
		requestPath(self, bot, destTx, destTy);
	}

	if ( !followPath(self) )
	{
		moveToward(self, tx, ty);
	}
	applyMove(self);
	return d;
}

static bool updateStuckTracking(int playerNum, Entity& self, BotCtrlState& bot, BotState state, Entity& target, real_t targetDistance)
{
	if ( targetDistance <= kStuckMinTargetDistance )
	{
		resetStuckTracking(self, bot);
		return false;
	}
	if ( ticks < bot.nextStuckSampleTick )
	{
		return false;
	}

	const real_t moved = dist2(self.x, self.y, bot.lastSampleX, bot.lastSampleY);
	bot.lastSampleX = self.x;
	bot.lastSampleY = self.y;
	bot.nextStuckSampleTick = ticks + kStuckSampleTicks;

	if ( moved >= kStuckMinMove )
	{
		bot.stuckSamples = 0;
		return false;
	}

	++bot.stuckSamples;
	if ( bot.stuckSamples < kStuckSamplesToRecover )
	{
		return false;
	}

	clearPath(self);
	bot.targetTileX = -1;
	bot.targetTileY = -1;
	bot.nextPathTick = 0;
	bot.recoveryUntil = ticks + kRecoveryTicks;
	bot.recoveryX = self.x + cos(atan2(self.y - target.y, self.x - target.x)) * kRecoveryDistance;
	bot.recoveryY = self.y + sin(atan2(self.y - target.y, self.x - target.x)) * kRecoveryDistance;
	bot.stuckSamples = 0;

	if ( state == BotState::SeekItem || state == BotState::SeekDoor || state == BotState::SeekSwitch )
	{
		bot.skippedTargetUid = target.getUID();
		bot.skippedTargetState = state;
		bot.skippedTargetUntil = ticks + kSkipTargetTicks;
		bot.targetUid = 0;
		setState(playerNum, bot, BotState::Idle);
	}

	printlog("[Autoplay] Player %d recovered from stuck state=%s target=%u dist=%.1f moved=%.1f.",
		playerNum,
		stateName(state),
		target.getUID(),
		targetDistance,
		moved);
	return true;
}

// ---------------------------------------------------------------------------
// Item auto-equip
// ---------------------------------------------------------------------------

// Score heuristic: higher = better. Cursed items get a heavy penalty.
static int itemScore(const Item* item)
{
	if ( !item ) { return -999; }
	int score = static_cast<int>(item->status) * 10 + item->beatitude * 5;
	if ( item->beatitude < 0 ) { score -= 50; }
	return score;
}

// Given an item's equippable slot enum, return a pointer to the matching Stat slot.
static Item** statSlotForItem(Stat* st, ItemEquippableSlot eslot)
{
	switch ( eslot )
	{
		case ItemEquippableSlot::EQUIPPABLE_IN_SLOT_WEAPON:     return &st->weapon;
		case ItemEquippableSlot::EQUIPPABLE_IN_SLOT_SHIELD:     return &st->shield;
		case ItemEquippableSlot::EQUIPPABLE_IN_SLOT_HELM:       return &st->helmet;
		case ItemEquippableSlot::EQUIPPABLE_IN_SLOT_BREASTPLATE:return &st->breastplate;
		case ItemEquippableSlot::EQUIPPABLE_IN_SLOT_GLOVES:     return &st->gloves;
		case ItemEquippableSlot::EQUIPPABLE_IN_SLOT_BOOTS:      return &st->shoes;
		case ItemEquippableSlot::EQUIPPABLE_IN_SLOT_CLOAK:      return &st->cloak;
		case ItemEquippableSlot::EQUIPPABLE_IN_SLOT_AMULET:     return &st->amulet;
		case ItemEquippableSlot::EQUIPPABLE_IN_SLOT_RING:       return &st->ring;
		default:                                                 return nullptr;
	}
}

// Try to equip any inventory item that is a straight upgrade for player `playerNum`.
static void tryAutoEquip(int playerNum)
{
	if ( !stats[playerNum] ) { return; }
	Stat* st = stats[playerNum];

	for ( node_t* node = st->inventory.first; node != nullptr; node = node->next )
	{
		Item* item = static_cast<Item*>(node->element);
		if ( !item ) { continue; }
		if ( itemIsEquipped(item, playerNum) ) { continue; }
		if ( item->status == BROKEN ) { continue; }
		if ( item->beatitude < 0 ) { continue; } // skip cursed items

		// Only process equippable items (weapons / armor slots)
		const ItemEquippableSlot eslot = items[item->type].item_slot;
		if ( eslot == ItemEquippableSlot::NO_EQUIP ) { continue; }

		// Skip non-equipment categories (potions, scrolls, etc. handled elsewhere)
		const Category cat = itemCategory(item);
		if ( cat != WEAPON && cat != ARMOR && cat != AMULET && cat != RING
			&& cat != MAGICSTAFF ) { continue; }

		Item** slotPtr = statSlotForItem(st, eslot);
		if ( !slotPtr ) { continue; }

		// Equip if slot is empty or candidate scores higher
		if ( !(*slotPtr) || itemScore(item) > itemScore(*slotPtr) )
		{
			printlog("[Autoplay] Player %d auto-equipping %s.", playerNum, item->getName());
			useItem(item, playerNum,
				(players[playerNum] ? players[playerNum]->entity : nullptr),
				false, false);
			// useItem may invalidate the list; break and re-scan next cycle
			break;
		}
	}
}

// ---------------------------------------------------------------------------
// Target finders
// ---------------------------------------------------------------------------

static Entity* findNearestMonster(Entity& self, real_t radius)
{
	if ( !map.creatures ) { return nullptr; }
	Entity* best = nullptr;
	real_t  bestDist = radius;
	for ( node_t* n = map.creatures->first; n; n = n->next )
	{
		Entity* e = static_cast<Entity*>(n->element);
		if ( !e || e == &self ) { continue; }
		if ( e->behavior != &actMonster ) { continue; }
		if ( !e->monsterIsTargetable() )  { continue; }
		Stat* st = e->getStats();
		if ( !st || st->HP <= 0 )         { continue; }
		if ( !self.checkEnemy(e) )        { continue; }
		const real_t d = dist2(self.x, self.y, e->x, e->y);
		if ( d < bestDist )
		{
			bestDist = d;
			best     = e;
		}
	}
	return best;
}

static Entity* findNearestItem(Entity& self, BotCtrlState& bot, real_t radius)
{
	if ( !map.entities ) { return nullptr; }
	Entity* best = nullptr;
	real_t  bestDist = radius;
	for ( node_t* n = map.entities->first; n; n = n->next )
	{
		Entity* e = static_cast<Entity*>(n->element);
		if ( !e || e->behavior != &actItem ) { continue; }
		if ( isSkippedTarget(bot, e, BotState::SeekItem) ) { continue; }
		const real_t d = dist2(self.x, self.y, e->x, e->y);
		if ( d < bestDist )
		{
			bestDist = d;
			best     = e;
		}
	}
	return best;
}

// Find the nearest un-toggled switch/lever.
static Entity* findNearestSwitch(Entity& self, BotCtrlState& bot, real_t radius)
{
	if ( !map.entities ) { return nullptr; }
	Entity* best = nullptr;
	real_t  bestDist = radius;
	for ( node_t* n = map.entities->first; n; n = n->next )
	{
		Entity* e = static_cast<Entity*>(n->element);
		if ( !e ) { continue; }
		if ( e->behavior != &actSwitch && e->behavior != &actSwitchWithTimer ) { continue; }
		// skill[0] == 1 means the switch is ON (already activated)
		if ( e->skill[0] == 1 ) { continue; }
		// Bloom filter: skip if we already used this switch
		const int bloomIdx = static_cast<int>(e->getUID() % 256);
		if ( bot.switchAlreadyUsed[bloomIdx] ) { continue; }
		if ( isSkippedTarget(bot, e, BotState::SeekSwitch) ) { continue; }
		const real_t d = dist2(self.x, self.y, e->x, e->y);
		if ( d < bestDist )
		{
			bestDist = d;
			best     = e;
		}
	}
	return best;
}

static bool isClosedUnlockedDoor(Entity* e)
{
	if ( !e ) { return false; }
	if ( e->behavior != &actDoor && e->behavior != &actIronDoor ) { return false; }
	if ( e->doorStatus != 0 ) { return false; }
	if ( e->doorLocked != 0 ) { return false; }
	return true;
}

static Entity* findNearestClosedDoor(Entity& self, BotCtrlState& bot, real_t radius)
{
	if ( !map.entities ) { return nullptr; }
	Entity* best = nullptr;
	real_t bestDist = radius;
	for ( node_t* n = map.entities->first; n; n = n->next )
	{
		Entity* e = static_cast<Entity*>(n->element);
		if ( !isClosedUnlockedDoor(e) ) { continue; }
		if ( isSkippedTarget(bot, e, BotState::SeekDoor) ) { continue; }
		const real_t d = dist2(self.x, self.y, e->x, e->y);
		if ( d < bestDist )
		{
			bestDist = d;
			best = e;
		}
	}
	return best;
}

static void openUnlockedDoor(Entity& self, Entity& door)
{
	if ( door.doorDir )
	{
		door.doorStatus = 1 + (self.y < door.y);
	}
	else
	{
		door.doorStatus = 1 + (self.x > door.x);
	}
}

static Entity* findLadder(Entity& self)
{
	if ( !map.entities ) { return nullptr; }
	Entity* best = nullptr;
	real_t  bestDist = kLadderSearchRadius;
	for ( node_t* n = map.entities->first; n; n = n->next )
	{
		Entity* e = static_cast<Entity*>(n->element);
		if ( !e ) { continue; }
		if ( e->behavior != &actLadder && e->behavior != &actLadderUp ) { continue; }
		const real_t d = dist2(self.x, self.y, e->x, e->y);
		if ( d < bestDist )
		{
			bestDist = d;
			best     = e;
		}
	}
	return best;
}

// ---------------------------------------------------------------------------
// State helpers
// ---------------------------------------------------------------------------
static const char* stateName(BotState s)
{
	switch (s)
	{
		case BotState::Idle:           return "idle";
		case BotState::SeekMonster:    return "fight";
		case BotState::SeekItem:       return "loot";
		case BotState::SeekSwitch:     return "switch";
		case BotState::SeekDoor:       return "door";
		case BotState::SeekLadder:     return "seek_exit";
		case BotState::InteractSwitch: return "interact_switch";
		case BotState::InteractLadder: return "interact_ladder";
		default:                       return "?";
	}
}

static void setState(int playerNum, BotCtrlState& bot, BotState next)
{
	if ( bot.state == next ) { return; }
	bot.state = next;
	if ( ticks >= bot.nextStateAnnounceTick )
	{
		printlog("[Autoplay] Player %d state -> %s.", playerNum, stateName(next));
		bot.nextStateAnnounceTick = ticks + kStateAnnounceInterval;
	}
}

// ---------------------------------------------------------------------------
// Public API
// ---------------------------------------------------------------------------
bool isEnabled(int playerNum)
{
	if ( playerNum < 0 || playerNum >= MAXPLAYERS ) { return false; }
	return g_bots[playerNum].enabled;
}

void setEnabled(int playerNum, bool enabled, bool announce)
{
	if ( playerNum < 0 || playerNum >= MAXPLAYERS ) { return; }
	BotCtrlState& bot = g_bots[playerNum];
	if ( bot.enabled == enabled )
	{
		return;
	}

	bot.enabled = enabled;
	if ( bot.enabled )
	{
		bot.state             = BotState::Idle;
		bot.targetUid         = 0;
		bot.nextTargetScanTick = 0;
		bot.recoveryUntil     = 0;
		bot.skippedTargetUid  = 0;
		bot.skippedTargetUntil = 0;
		bot.stuckSamples      = 0;
		printlog("[Autoplay] Autoplay ENABLED for player %d.", playerNum);
		if ( announce )
		{
			messagePlayer(playerNum, MESSAGE_STATUS, "[Autoplay] Mode autoplay ACTIVE (F9 pour desactiver).");
		}
	}
	else
	{
		printlog("[Autoplay] Autoplay DISABLED for player %d.", playerNum);
		if ( announce )
		{
			messagePlayer(playerNum, MESSAGE_STATUS, "[Autoplay] Mode autoplay DESACTIVE.");
		}
	}
}

void toggle(int playerNum)
{
	if ( playerNum < 0 || playerNum >= MAXPLAYERS ) { return; }
	setEnabled(playerNum, !g_bots[playerNum].enabled, true);
}

void onLevelChange()
{
	for ( int p = 0; p < MAXPLAYERS; ++p )
	{
		BotCtrlState& bot = g_bots[p];
		if ( !bot.enabled ) { continue; }
		// Reset navigation state; keep enabled flag.
		bot.state             = BotState::Idle;
		bot.targetUid         = 0;
		bot.targetTileX       = -1;
		bot.targetTileY       = -1;
		bot.nextPathTick      = 0;
		bot.nextTargetScanTick= 0;
		bot.recoveryUntil     = 0;
		bot.skippedTargetUid  = 0;
		bot.skippedTargetUntil= 0;
		bot.stuckSamples      = 0;
		bot.interactHoldEnd   = 0;
		memset(bot.switchAlreadyUsed, 0, sizeof(bot.switchAlreadyUsed));
		printlog("[Autoplay] Level changed - reset navigation state for player %d.", p);
	}
}

// ---------------------------------------------------------------------------
// Main update
// ---------------------------------------------------------------------------
bool update(Entity& self, int playerNum)
{
	if ( playerNum < 0 || playerNum >= MAXPLAYERS ) { return false; }
	BotCtrlState& bot = g_bots[playerNum];
	if ( !bot.enabled ) { return false; }

	if ( multiplayer != SINGLE || !players[playerNum] ) { return false; }
	if ( !stats[playerNum] || stats[playerNum]->HP <= 0 ) { return false; }
	if ( !self.isMobile() || gamePaused ) { return false; }

	if ( bot.recoveryUntil > ticks )
	{
		moveToward(self, bot.recoveryX, bot.recoveryY);
		applyMove(self);
		return true;
	}
	else if ( bot.recoveryUntil != 0 )
	{
		bot.recoveryUntil = 0;
		resetStuckTracking(self, bot);
	}

	// --- Periodic auto-equip from inventory ---
	if ( ticks >= bot.nextEquipScanTick )
	{
		tryAutoEquip(playerNum);
		bot.nextEquipScanTick = ticks + kEquipScanCooldown;
	}

	// =======================================================================
	// InteractSwitch - hold selectedEntity on switch for a few ticks
	// =======================================================================
	if ( bot.state == BotState::InteractSwitch )
	{
		Entity* sw = uidToEntity(bot.targetUid);
		if ( sw && ticks < bot.interactHoldEnd )
		{
			selectedEntity[playerNum] = sw;
			inrange[playerNum]        = true;
			dampVel(self);
			return true;
		}
		// Done with switch
		if ( sw )
		{
			bot.switchAlreadyUsed[static_cast<int>(sw->getUID() % 256)] = true;
		}
		bot.targetUid = 0;
		selectedEntity[playerNum] = nullptr;
		inrange[playerNum]        = false;
		setState(playerNum, bot, BotState::Idle);
		return true;
	}

	// =======================================================================
	// InteractLadder - hold selectedEntity on ladder to trigger level change
	// =======================================================================
	if ( bot.state == BotState::InteractLadder )
	{
		Entity* ladder = uidToEntity(bot.targetUid);
		if ( ladder && ticks < bot.interactHoldEnd )
		{
			selectedEntity[playerNum] = ladder;
			inrange[playerNum]        = true;
			dampVel(self);
			return true;
		}
		// If loadnextlevel was set by actLadder we just wait; otherwise retry
		bot.targetUid = 0;
		selectedEntity[playerNum] = nullptr;
		inrange[playerNum]        = false;
		setState(playerNum, bot, BotState::Idle);
		return true;
	}

	// =======================================================================
	// Target scan (throttled)
	// =======================================================================
	const bool doScan = (ticks >= bot.nextTargetScanTick);
	if ( doScan )
	{
		bot.nextTargetScanTick = ticks + kIdleScanCooldown;
	}
	const bool progressTargetAvailable = doScan
		&& (findNearestSwitch(self, bot, kSearchRadius) || findNearestClosedDoor(self, bot, kDoorSearchRadius));

	// --- Validate current target ---
	{
		Entity* cur = uidToEntity(bot.targetUid);
		if ( cur )
		{
			if ( bot.state == BotState::SeekMonster )
			{
				Stat* tst = cur->getStats();
				if ( !tst || tst->HP <= 0 ) { bot.targetUid = 0; }
			}
			else if ( bot.state == BotState::SeekItem )
			{
				if ( cur->behavior != &actItem ) { bot.targetUid = 0; }
			}
		}
	}

	// =======================================================================
	// Priority 1 - Fight nearby monsters
	// =======================================================================
	if ( doScan || bot.state == BotState::SeekMonster )
	{
		Entity* monster = findNearestMonster(self, kMonsterSearchRadius);
		if ( monster )
		{
			if ( bot.targetUid != monster->getUID() )
			{
				bot.targetUid = monster->getUID();
				clearPath(self);
				resetStuckTracking(self, bot);
			}
			setState(playerNum, bot, BotState::SeekMonster);
		}
		else if ( bot.state == BotState::SeekMonster )
		{
			bot.targetUid = 0;
			setState(playerNum, bot, BotState::Idle);
		}
	}

	if ( bot.state == BotState::SeekMonster )
	{
		Entity* monster = uidToEntity(bot.targetUid);
		if ( monster )
		{
			real_t d = approachPoint(self, bot, monster->x, monster->y);
			if ( updateStuckTracking(playerNum, self, bot, BotState::SeekMonster, *monster, d) )
			{
				return true;
			}
			self.yaw = atan2(monster->y - self.y, monster->x - self.x);
			if ( d <= kAttackRange && ticks >= bot.nextAttackTick && self.skill[9] == 0 )
			{
				const int charge = stats[playerNum] ? Stat::getMaxAttackCharge(stats[playerNum]) : 0;
				self.attack(1, charge, monster);
				monster->monsterAcquireAttackTarget(self, MONSTER_STATE_PATH, true);
				bot.nextAttackTick = ticks + kAttackCooldown;
				printlog("[Autoplay] Player %d attacks monster uid=%u dist=%.1f.", playerNum, monster->getUID(), d);
			}
		}
		else
		{
			bot.targetUid = 0;
			setState(playerNum, bot, BotState::Idle);
		}
		return true;
	}

	// =======================================================================
	// Priority 2 - Activate unactivated switches
	// =======================================================================
	if ( doScan || bot.state == BotState::SeekSwitch )
	{
		Entity* sw = findNearestSwitch(self, bot, kSearchRadius);
		if ( sw )
		{
			if ( bot.targetUid != sw->getUID() )
			{
				bot.targetUid = sw->getUID();
				clearPath(self);
				resetStuckTracking(self, bot);
			}
			setState(playerNum, bot, BotState::SeekSwitch);
		}
		else if ( bot.state == BotState::SeekSwitch )
		{
			bot.targetUid = 0;
			setState(playerNum, bot, BotState::Idle);
		}
	}

	if ( bot.state == BotState::SeekSwitch )
	{
		Entity* sw = uidToEntity(bot.targetUid);
		bool switchDone = false;
		if ( !sw )
		{
			switchDone = true;
		}
		else if ( sw->skill[0] == 1 )
		{
			// Already ON
			bot.switchAlreadyUsed[static_cast<int>(sw->getUID() % 256)] = true;
			switchDone = true;
		}

		if ( switchDone )
		{
			bot.targetUid = 0;
			setState(playerNum, bot, BotState::Idle);
		}
		else
		{
			real_t d = approachPoint(self, bot, sw->x, sw->y);
			if ( updateStuckTracking(playerNum, self, bot, BotState::SeekSwitch, *sw, d) )
			{
				return true;
			}
			if ( d <= kInteractRange )
			{
				printlog("[Autoplay] Player %d triggering switch uid=%u.", playerNum, sw->getUID());
				sw->toggleSwitch();
				bot.switchAlreadyUsed[static_cast<int>(sw->getUID() % 256)] = true;
				bot.targetUid = 0;
				setState(playerNum, bot, BotState::Idle);
				dampVel(self);
			}
			return true;
		}
	}

	// =======================================================================
	// Priority 3 - Open nearby doors for exploration
	// =======================================================================
	if ( doScan || bot.state == BotState::SeekDoor )
	{
		Entity* door = findNearestClosedDoor(self, bot, kDoorSearchRadius);
		if ( door )
		{
			if ( bot.targetUid != door->getUID() )
			{
				bot.targetUid = door->getUID();
				clearPath(self);
				resetStuckTracking(self, bot);
			}
			setState(playerNum, bot, BotState::SeekDoor);
		}
		else if ( bot.state == BotState::SeekDoor )
		{
			bot.targetUid = 0;
			setState(playerNum, bot, BotState::Idle);
		}
	}

	if ( bot.state == BotState::SeekDoor )
	{
		Entity* door = uidToEntity(bot.targetUid);
		if ( isClosedUnlockedDoor(door) )
		{
			real_t d = approachPoint(self, bot, door->x, door->y);
			if ( updateStuckTracking(playerNum, self, bot, BotState::SeekDoor, *door, d) )
			{
				return true;
			}
			if ( d <= kInteractRange )
			{
				openUnlockedDoor(self, *door);
				printlog("[Autoplay] Player %d opens door uid=%u.", playerNum, door->getUID());
				bot.targetUid = 0;
				clearPath(self);
				setState(playerNum, bot, BotState::Idle);
				dampVel(self);
			}
		}
		else
		{
			bot.targetUid = 0;
			setState(playerNum, bot, BotState::Idle);
		}
		return true;
	}

	// =======================================================================
	// Priority 4 - Loot ground items
	// =======================================================================
	if ( doScan || bot.state == BotState::SeekItem )
	{
		Entity* groundItem = progressTargetAvailable ? nullptr : findNearestItem(self, bot, kSearchRadius);
		if ( groundItem )
		{
			if ( bot.targetUid != groundItem->getUID() )
			{
				bot.targetUid = groundItem->getUID();
				clearPath(self);
				resetStuckTracking(self, bot);
			}
			setState(playerNum, bot, BotState::SeekItem);
		}
		else if ( bot.state == BotState::SeekItem )
		{
			bot.targetUid = 0;
			setState(playerNum, bot, BotState::Idle);
		}
	}

	if ( bot.state == BotState::SeekItem )
	{
		Entity* groundItem = uidToEntity(bot.targetUid);
		if ( groundItem && groundItem->behavior == &actItem )
		{
			real_t d = approachPoint(self, bot, groundItem->x, groundItem->y);
			if ( updateStuckTracking(playerNum, self, bot, BotState::SeekItem, *groundItem, d) )
			{
				return true;
			}
			if ( d <= kInteractRange )
			{
				selectedEntity[playerNum] = groundItem;
				inrange[playerNum]        = true;
				bot.targetUid = 0;
				setState(playerNum, bot, BotState::Idle);
			}
		}
		else
		{
			bot.targetUid = 0;
			setState(playerNum, bot, BotState::Idle);
		}
		return true;
	}

	// =======================================================================
	// Priority 5 - Seek and use the exit ladder
	// =======================================================================
	if ( bot.state != BotState::SeekLadder )
	{
		Entity* ladder = findLadder(self);
		if ( ladder )
		{
			if ( bot.targetUid != ladder->getUID() )
			{
				bot.targetUid = ladder->getUID();
				clearPath(self);
				resetStuckTracking(self, bot);
			}
			setState(playerNum, bot, BotState::SeekLadder);
		}
		else
		{
			setState(playerNum, bot, BotState::Idle);
			dampVel(self);
			applyMove(self);
			return true;
		}
	}

	if ( bot.state == BotState::SeekLadder )
	{
		Entity* ladder = uidToEntity(bot.targetUid);
		if ( !ladder )
		{
			bot.targetUid = 0;
			setState(playerNum, bot, BotState::Idle);
			return true;
		}
		// Hold off if monsters are still nearby
		if ( doScan && findNearestMonster(self, kMonsterSearchRadius) )
		{
			setState(playerNum, bot, BotState::Idle);
			return true;
		}
		real_t d = approachPoint(self, bot, ladder->x, ladder->y);
		if ( updateStuckTracking(playerNum, self, bot, BotState::SeekLadder, *ladder, d) )
		{
			return true;
		}
		if ( d <= kLadderInteractRange )
		{
			printlog("[Autoplay] Player %d triggering ladder uid=%u.", playerNum, ladder->getUID());
			loadnextlevel = true;
			bot.targetUid = 0;
			setState(playerNum, bot, BotState::InteractLadder);
			dampVel(self);
		}
		return true;
	}

	dampVel(self);
	applyMove(self);
	return true;
}

} // namespace Autoplay
