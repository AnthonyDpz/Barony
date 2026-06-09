# dev_feature_multi plan

## Objective

Let a solo player build a small party at character creation time. The player keeps direct control of player 0, and can add 0 to 3 AI-controlled party members with selected race, class, and role.

Two tracks now coexist:

- Follower prototype: keep the current hardcoded Healer follower as a fast test bed for loadout and healer AI behavior.
- AI player party: add a new architecture where selected party members use real player-like slots, so they can survive level transitions and be treated as party members instead of ordinary followers.

## Current findings

- A follower companion can spawn, attach to player 0, appear in the follower HUD, and receive a class-like Healer loadout.
- Followers are still followers. If they die, they are not resurrected as player characters on level transition.
- True party semantics require using player-style state: `stats[1..3]`, `client_classes[1..3]`, race/class setup, save/load flow, level transition flow, and an AI controller in place of local input/network input.
- Reusing slots 1 to 3 is possible, but it must be done carefully because those slots are normally multiplayer/splitscreen players.

## Design decision

Keep the follower Healer as an experimental companion.

Add a separate AI party layer for true party members. Do not blend the two concepts:

- `CompanionManager` owns follower-style companions.
- `AIPartyManager` owns future player-slot party configuration.

The first AI party implementation must be single-player only. It must not affect real multiplayer or splitscreen until explicitly enabled and tested.

## New code structure

Existing follower prototype:

- `src/companions/CompanionTypes.hpp`
- `src/companions/CompanionManager.hpp`
- `src/companions/CompanionManager.cpp`

New AI player party foundation:

- `src/companions/AIPartyTypes.hpp`
- `src/companions/AIPartyManager.hpp`
- `src/companions/AIPartyManager.cpp`
- `-aiparty=` command-line dev hook in `src/game.cpp`

Later:

- `src/companions/AIPartySpawner.hpp`
- `src/companions/AIPartySpawner.cpp`
- `src/companions/AIPartyController.hpp`
- `src/companions/AIPartyController.cpp`

## Stage A: keep follower Healer prototype

Status: in progress.

Implemented:

- Hardcoded Healer follower spawns in single-player on `Start Map`.
- Spawn is delayed until player 0 has entered gameplay ticks.
- Follower is attached through the native follower system.
- Healer loadout is applied directly to the NPC `Stat`.

Next follower checks:

- Confirm visual equipment in game.
- Confirm follow/pathing stability.
- Later, add simple healer AI behavior.

## Stage B: AI party configuration foundation

Status: implemented as a behavior-neutral foundation.

Goal: create a behavior-neutral configuration layer for 0 to 3 future AI player slots.

Rules:

- Use logical AI slots mapped to player slots 1, 2, and 3.
- Default disabled, no gameplay change.
- Store race, class, role, name, and target player slot.
- Expose clear read/write helpers.
- Allow command-line dev configuration with `-aiparty=healer`, or multiple members such as `-aiparty=healer,warrior`.

Test:

- Build succeeds.
- Launching the game behaves as before.
- Launching with `-aiparty=healer` logs the configured AI player slot.
- No extra real player is created yet.

## Stage C: menu configuration

Status: first pass implemented.

Goal: let the player configure AI party members from character creation.

Implementation:

- Add a compact party panel to character creation.
- Each row has enable toggle, race selector, class selector, role selector, and name.
- Save selections into `AIPartyManager`, not directly into `client_classes[]`.
- Default remains 0 AI party members.

Implemented:

- Single-player player-0 character card now gets an `AI Party` panel.
- Three AI member rows can be enabled/disabled.
- Each enabled row writes a `Companions::Definition` into `AIPartyManager`.
- Each row can cycle the member class through the base class list.
- Current first pass keeps race as Human and derives role from class (`healer` -> Healer, others -> Follow).

Test:

- New game with 0 AI members behaves exactly like current Barony.
- Choices persist until the run starts.
- Menu actions log `[AIParty] Menu ...` entries.
- Enabled rows are handed to Stage D before the run starts.

## Stage D: player-slot initialization

Status: first pass implemented.

Goal: initialize configured AI members as real player-like state without input.

Implementation candidates:

- Allocate/prepare `stats[slot]` and `client_classes[slot]`.
- Mark slot as AI-owned, not network-connected and not local human input.
- Reuse `initClassStats()` and class loadout safely.
- Avoid player HUD/camera assumptions for AI slots.
- Ensure save/load and level-transition code sees these slots as party members.

Implemented:

- `Companions::AIParty::preparePlayerSlotsForNewGame()` prepares player slots 1 to 3 from configured AI members.
- The character creation start path calls this before `doNewGame()`.
- The `-quickstart=... -aiparty=...` dev path calls the same preparation function.
- AI slots currently receive race, class, generated name, and class loadout via `initClass()`.

Test:

- Start with 1 AI member.
- Verify `stats[1]` has correct class/race/equipment.
- Verify no second local camera or input requirement appears.
- Verify no multiplayer networking packets are emitted for the AI slot.
- Build passes with `cmake --build build --target barony -j2`.
- Quickstart test logs `[AIParty] Prepared AI player slot 1 ... name='AI healer' class=healer`.

## Stage E: AI player entity spawn

Status: first pass implemented for map player markers; behavior AI not implemented yet.

Goal: spawn AI party members as player-like entities or a safe player-compatible entity variant.

Implementation candidates:

- Create entities near player 0 on map start.
- Attach `stats[slot]` to each entity.
- Mark ownership as AI.
- Keep pathing and combat controlled by `AIPartyController`.

Implemented:

- Existing player map markers can now spawn configured AI player slots when their matching `client_disconnected[slot]` is false.
- Spawn confirmation is logged only after the slot has been prepared with the expected AI member name, avoiding false positives from menu maps.

Test:

- AI member appears as part of party.
- AI member is not shown as a follower.
- AI member survives level transition as a party slot.
- Quickstart test reaches `start.lmp` and logs `[AIParty] Spawned AI player entity for slot 1 ... name='AI healer'`.

## Stage F: support AI

Status: follower-style formation controller implemented, with first-pass healer support rules.

Goal: make AI party members useful.

Implemented:

- Added `AIPartyController` as a separate module.
- `actPlayer()` now updates the controller for configured AI player slots.
- First behavior: non-local AI player slots in single-player maintain a follower-style formation around player 0.
- The controller uses formation offsets per player slot and searches nearby walkable tiles, inspired by native follower formation logic.
- Pathfinding uses `generatePath()` with `Entity::path` instead of `Entity::children`, avoiding conflicts with player limb/model child entities.
- AI movement is applied inside `AIPartyController` with `clipMove()` because non-local single-player slots do not naturally pass through local-input movement.
- If the AI falls very far behind, it warps back near player 0 as a temporary safety net.
- The controller logs activation once per AI player slot and emits limited formation/movement telemetry.
- Controller state now has explicit modes: `follow`, `assist`, and `heal`.
- `AIPartyManager::getMemberForPlayerSlot()` maps an active AI slot back to its configured party member.
- AI party slots are now treated as simulated player slots, not connected/local players. `client_disconnected[playerSlot]` stays true so the HUD, audio, controller-reconnect, and split-screen paths do not treat AI members as human players.
- `assignActions()` explicitly allows simulated AI player slots to spawn from player markers even though they are disconnected from the UI/input perspective.
- The character-creation UI path must not add AI slots to `playersInLobby`; that array is for local human players and drives split-screen/controller setup.
- Before launching from the local lobby, configured AI slots are forcibly removed from `playersInLobby` and kept disconnected. This protects the exact UI path where a user has selected AI members during character creation from accidentally creating split-screen cameras or controller prompts.
- The UI path applies `preparePlayerSlotsForNewGame()` after the human lobby count is finalized, but before `doNewGame()` loads the map and consumes player start markers. Because AI slots stay disconnected from input/splitscreen, `doNewGame()` does not overwrite their prepared stats.

Healer first-pass rules:

- Follow player 0 using the same formation/pathing loop.
- Heal player 0 when player 0 is at or below 70% HP and within support range.
- Heal self when the AI healer is at or below 50% HP.
- Respect MP and a support cooldown before attempting another heal.
- Current first pass directly restores HP and logs/messages the action; later passes should replace this with native spell casting once target selection is stable.

Test:

- Damage player 0.
- Confirm healer reacts.
- Change level.
- Confirm healer still exists and can act.
- Build passes with `cmake --build build --target barony -j2`.
- Quickstart test logs `[AIParty] Controller active for AI player slot 1 using follower-style formation/pathing`.
- Quickstart test logs `[AIParty] AI player slot 1 holding formation ...`, confirming the AI controller reaches a valid formation target.
- Quickstart test after healer support still reaches `start.lmp`, spawns the AI player slot, starts the controller, and spawns the follower healer prototype.
- Regression test after the simulated-slot fix still reaches `start.lmp`, spawns AI slot 1, starts the controller, and exits with engine `success`.
- Follow-up UI-path fix removes AI slots from `playersInLobby` and reorders AI preparation before `doNewGame()` map load; build passes.
- Added a launch-time guard that reserves configured AI slots for simulation only and logs the final human lobby count/split-screen state.
- Added an explicit AI-owned slot marker in `AIPartyManager`; simulated party slots no longer rely only on `client_disconnected` to be recognized as AI-controlled.
- User UI-path log `log_20260606_015950.txt` confirmed the selected IA were configured from character creation, prepared before `doNewGame()`, spawned on `start.lmp`, and reached controller activation. The remaining problem was not creation; it was visibility/integration.
- Simulated AI player slots now remain visible in the player ally bars even though `client_disconnected[slot]` stays true to avoid split-screen/controller reconnect behavior.
- AI party spawns now send a local status message to player 0, so a successful player-slot spawn is visible in-game and not only in logs.
- Test after player-entity retention fix: `-quickstart=healer -aiparty=healer,warrior` spawns slots 1 and 2, activates both controllers, adds HUD player bars for `AI healer` and `AI warrior`, and keeps the follower healer prototype on the follower HUD.
- First assist-combat pass implemented: AI party members scan for nearby hostile monsters, switch to `assist`, approach the target, face it, and trigger a basic player attack with cooldown.
- Added dev-only `-aipartytestenemy` launch flag to spawn a hostile rat near player 0 for deterministic AI combat validation. Test logs confirmed mode `assist` and `AI player slot 2 attacks target ...`.
- Updated `-aipartytestenemy` into a combat/heal validation mode: it spawns a small rat wave and applies a controlled nonlethal wound to player 0, producing deterministic `AI healer slot 1 healed player slot 0 ...` log coverage.
- Healer support now scans wounded AI party slots in range and can heal them after player 0 priority is satisfied; the deterministic test wounds slot 2 and logs `AI healer slot 1 healed player slot 2 ...` after cooldown.
- Ally heals now produce a player-facing status message, e.g. `AI healer heals AI warrior for 8 HP.`
- CLI and menu AI party setup now map selected classes to more specific roles; `warrior` now configures/prepares as `fighter` instead of generic `follow`.
- First fighter behavior pass: fighters scan farther, hold targets longer, attack with a slightly wider melee range and shorter cooldown, and force more direct target aggro. Logs show `AI player slot 2 fighter attacks target ...`.
- The starting follower healer prototype is suppressed while AI party is enabled, so AI party validation is no longer polluted by `[Companions] Spawned starting companion ...`.
- `-aipartytestenemy` now adapts the enemy wave to the tested party: fighter parties get 3 rats, non-fighter parties get 1 rat, keeping healer/ranged tests from becoming lethal before support behavior can be observed.
- CLI class parsing now accepts the full `NUMCLASSES` range, so later classes such as `hunter` can be selected through `-aiparty=healer,hunter`.
- First ranged behavior pass: ranged members scan farther, keep a preferred minimum distance, back away when the target gets too close, and apply a small prototype hit while the native ranged/player attack path is investigated. Logs show `AI player slot 2 ranged hits target ...`.
- Test after the ranged pass: `-quickstart=healer -aiparty=healer,hunter -aipartytestenemy` configures slot 2 as `role=ranged`, wounds the hunter to trigger ally heal coverage, applies repeated ranged prototype hits to the rat, returns both AI slots to follow, and logs `AI healer heals AI hunter for 7 HP.` without crash.
- First player autoplay pass implemented in `AutoplayController`: player 0 can toggle autoplay with F9, or enable it for reproducible tests with `-autoplay`. The controller seeks nearby monsters, activates progression switches, opens nearby unlocked doors, loots ground items, auto-equips simple upgrades, then uses the exit.
- Autoplay validation: `-quickstart=healer -aiparty=healer,warrior -autoplay` leaves `start.lmp`, activates the lever, opens a nearby unlocked door, triggers the exit from a widened trapdoor range, generates dungeon level 1, and respawns AI party slots on the new level.
- macOS `screencapture` successfully captured the single-viewport AI party HUD after the simulated-slot fix.
- The healer support branch now has deterministic CLI coverage; it still needs a manual gameplay pass for timing, VFX/audio, and UX feel.
- Movement telemetry is available when the AI has to move toward a formation target.
- Visual movement after player movement still needs a manual pass; the macOS `osascript` keyboard automation blocked during an earlier attempt.

## Guardrails

- Keep all AI party behavior single-player only for now.
- Keep follower prototype and AI player party code separated.
- Do not overload `client_disconnected` without a named AI slot state.
- Do not create extra camera/HUD/input for AI members.
- Add one testable behavior at a time.
- Prefer small explicit helpers over hidden side effects in menu/map code.

## Next concrete task

Detailed autoplay/AI party roadmap: `docs/autoplay_ai_development_plan.md`.

Continue Stage F:

1. Confirm visually from the normal character creation flow that the selected AI slot follows after player movement.
2. Add an explicit AI-owned slot flag/helper instead of relying only on `client_disconnected`.
3. Add a deterministic dev-only damage trigger or quickstart option so healer support can be tested from logs without manual save editing.
4. Replace prototype ranged direct damage with native projectile/item/spell usage once the slot-IA attack crash is understood.
5. Replace the direct HP restore with native spell/item usage once the support decision loop is validated.
6. Extend autoplay beyond the first-level proof: robust room/frontier exploration, class/race-aware equipment scoring, consumable use, safer combat decisions, and smarter timing for using the level exit.
