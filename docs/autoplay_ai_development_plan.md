# Autoplay and AI Party Development Plan

## Goal

Build a single-player AI/autoplay layer that can:

- keep AI party members autonomous and role/class-aware;
- let player 0 toggle an autoplay mode with F9;
- clear the first `start.lmp` transition reliably;
- explore normal dungeon floors, fight, loot, equip useful upgrades, use doors/switches, and descend when appropriate.

The work must stay testable in small increments. Each successful implementation milestone should be built, smoke-tested, committed, and pushed to `origin/dev_feature_multi`.

## Current Baseline

Implemented and validated:

- AI-owned player slots are explicitly tracked by `AIPartyManager`.
- AI party slots can spawn as simulated players and respawn across level transitions.
- Healer support chooses wounded player/AI targets and heals them with deterministic dev coverage.
- Fighter role scans farther and attacks more aggressively.
- Ranged role kites and applies prototype direct damage while native ranged attack stability is investigated.
- `-aipartytestenemy` creates deterministic combat/heal scenarios.
- Autoplay player 0 can be toggled with F9 or enabled through `-autoplay`.
- Autoplay can clear `start.lmp`: activate lever, open nearby unlocked door, trigger trapdoor, load dungeon level 1.
- Autoplay can seek nearby monsters/items, open nearby unlocked doors, and auto-equip simple inventory upgrades.

Validated command:

```powershell
$exe = "C:\GitHub\Barony\build\Release\barony.exe"
$work = "C:\GitHub\Barony\build\Release"
$datadir = "C:\Program Files (x86)\Steam\steamapps\common\Barony"
$datadirArg = '-datadir="' + $datadir + '"'
$p = Start-Process -FilePath $exe -ArgumentList @($datadirArg,'-quickstart=healer','-aiparty=healer,warrior','-autoplay','-windowed','-size=1280x720') -WorkingDirectory $work -PassThru
Start-Sleep -Seconds 80
if (-not $p.HasExited) { Stop-Process -Id $p.Id -Force; Start-Sleep -Seconds 2 }
Select-String -Path "$work\log.txt" -Pattern "Autoplay|Welcome to dungeon level"
```

Expected log markers:

- `[Autoplay] Autoplay ENABLED for player 0.`
- `[Autoplay] Player 0 triggering switch ...`
- `[Autoplay] Player 0 opens door ...`
- `[Autoplay] Player 0 triggering ladder ...`
- `Welcome to dungeon level 1.`

## Guardrails

- Keep this single-player only for now.
- Do not create extra cameras, human input streams, or HUD panels for AI party slots.
- Keep AI party behavior separate from the older follower prototype.
- Prefer deterministic dev flags and log assertions over manual-only validation.
- Avoid direct native combat calls that previously caused access violations until isolated.
- Add one behavior at a time, with a clear fallback if it fails.

## Milestones

### M1 - Baseline Stabilization

Status: implemented, build/test passed.

Scope:

- AI party role mapping.
- Healer/fighter/ranged first passes.
- Autoplay toggle and `-autoplay`.
- `start.lmp` lever/door/trapdoor progression.
- Planning docs updated.

Validation:

- Build `barony` Release.
- Run `-quickstart=healer -aiparty=healer,warrior -autoplay`.
- Confirm switch, door, trapdoor, dungeon level 1, and AI respawn log markers.

### M2 - Autoplay Stuck Detection and Recovery

Status: implemented, build/test passed.

Problem:

The bot can keep pushing into tight geometry or stale path nodes.

Implementation:

- Track player position every fixed interval while autoplay is enabled.
- If target distance remains high and movement delta stays under a threshold for several samples, mark the bot as stuck.
- On stuck:
  - clear current path;
  - temporarily back off from the current target;
  - force a path refresh;
  - optionally skip a problematic door/item target for a short cooldown.

Validation:

- Build passed with Release target.
- First-level autoplay test passed after M2: switch, door, trapdoor, dungeon level 1, and AI respawn markers still appear.
- A longer run after first M2 implementation confirmed stuck recovery logs on a generated level; repeated immediate reacquisition was reduced by extending the temporary target skip window.

### M3 - Room and Frontier Exploration

Status: first pass implemented, build/test passed.

Problem:

The bot currently moves to known objectives and exits too early. It does not deliberately explore unknown floor space.

Implementation:

- Track visited map tiles around player 0.
- Maintain a low-cost exploration target:
  - nearest unvisited walkable tile near known space;
  - unopened nearby doors as frontier candidates;
  - fallback to exit when no useful frontier remains or danger/resource thresholds require it.
- Add policy:
  - fight immediate threats first;
  - switches/doors before loot if they unlock progression;
  - loot visible nearby items;
  - explore frontiers;
  - descend only after floor is sufficiently explored or survival conditions are poor.

Validation:

- Build passed with Release target.
- Run `-quickstart=healer -aiparty=healer,warrior -autoplay` into dungeon level 1.
- Confirmed first-level progression still works.
- Confirmed generated floor logs include `exploring frontier tile ...`.
- Current limitation: frontier selection is local and can retry the same frontier after other priorities interrupt it. Later passes should add per-frontier cooldown and broader room graph exploration.

### M4 - Class/Race-Aware Equipment Scoring

Status: first pass implemented, build/test passed.

Problem:

Current auto-equip score only uses status and beatitude.

Implementation:

- Add equipment scoring helpers based on:
  - weapon category and class role;
  - armor/AC value where available;
  - shields for melee/healer, ranged preference for hunter/ranged classes;
  - cursed/broken/unknown risk.
- Preserve a conservative rule: do not equip unidentified cursed-risk items unless better identification logic exists.

Validation:

- Build passed with Release target.
- Smoke test passed with `-quickstart=healer -aiparty=healer,warrior -autoplay`.
- Confirmed auto-equip log includes candidate score, previous score, and class id.
- Current limitation: scoring is class/category/slot aware, not full item-stat aware. It does not yet evaluate exact weapon damage, AC, ranged weapon type, race synergies, or unidentified risk beyond cursed/broken filters.

### M5 - Consumables and Survival

Status: first pass implemented, build/test passed.

Problem:

Autoplay does not use potions/food/scrolls/tools.

Implementation:

- Health potion use below HP threshold.
- Food use for hunger threshold.
- Basic anti-poison/confusion handling if reliable item identification exists.
- Do not consume unidentified risky items unless there is a survival emergency.

Validation:

- Build passed with Release target.
- Smoke test passed with `-quickstart=healer -aiparty=healer,warrior -aipartytestenemy -autoplay`.
- The survival scan ran without crash while dev combat/heal coverage was active.
- Current limitation: healer support restored HP before potion use was required, so a later deterministic inventory/wound test should force potion/food use and assert `uses survival ...` logs.

### M6 - Safer Combat and Role-Aware Player Autoplay

Status: first pass implemented, build/test passed.

Problem:

Player autoplay uses simple melee attack even for classes that should kite, cast, or use ranged weapons.

Implementation:

- Mirror AI role concepts for player 0 autoplay:
  - fighter: close and melee;
  - ranged: keep preferred distance;
  - healer/caster: avoid melee when possible and support allies/self.
- Add danger checks:
  - avoid descending while attacked;
  - retreat or wait for healer when HP is low;
  - avoid chasing targets too far from explored/safe area.

Validation:

- Build passed with Release target.
- Smoke test passed with `-quickstart=healer -aiparty=healer,warrior -aipartytestenemy -autoplay`.
- Confirmed dev combat/heal still works and autoplay continues into switch/door/exploration flow.
- Current limitation: role-aware behavior is defensive only. Ranged/caster native projectile/spell use is still deferred to M7.

### M7 - Native Ranged/Spell Integration

Problem:

Ranged AI currently uses prototype direct damage because native attack calls crashed in slot-AI tests.

Implementation:

- Isolate the crash path in a dev-only test.
- Identify required player/weapon/action state for native ranged attacks.
- Replace prototype ranged direct damage with native projectile/spell/item use.
- Replace direct healer HP restore with native spell/item use once stable.

Validation:

- Build.
- Run `-aiparty=healer,hunter -aipartytestenemy`.
- Confirm projectile/spell behavior, no crash, and expected damage/heal logs.

### M8 - Coherent Role Behaviors (Caster / Healer Passive / Rogue)

Problem:

Several classes are mapped to the wrong role or have incoherent behavior:
- Wizard, Arcanist, Conjurer, Mesmer, Shaman are in `Role::Ranged` but carry magic staffs — `isRangedWeapon` returns false, so they fall to the prototype damage fallback. They never cast spells.
- Healer enters normal combat after healing instead of staying in formation.
- Rogue/Joker fall to `Role::Follow` (generic melee) with no class identity.

Implementation:

- Add `Role::Caster` for wizard/arcanist/conjurer/mesmer/shaman. A caster:
  - keeps preferred distance (similar to ranged);
  - attacks via `castSpell()` with an appropriate offensive spell from its known list (magic missile as default, fireball if available, etc.);
  - falls back to staff melee if out of MP.
- Healer: after healing or when no heal target exists, remain in formation rather than seeking combat. Only engage melee if an enemy is at adjacent range.
- Rogue: map to a new light-fighter variant — sneak attack priority, slightly shorter aggro range.
- Update `roleForAIPartyClass()` in `game.cpp` to map caster classes to `Role::Caster`.

Validation:

- Build.
- Run `-aiparty=healer,wizard -aipartytestenemy`.
- Confirm wizard casts spells (`castSpell` logs), healer stays back after healing.
- Run `-aiparty=healer,warrior` and confirm healer does not charge enemies while no one is wounded.

### M9 - Map-Aware Navigation (Walls, Doors, Traps)

Problem:

`generatePath(GENERATE_PATH_ALLY_FOLLOW)` respects walls but the AI has no awareness of:
- closed/locked doors (treated as obstacles — AI never tries to open them);
- bear traps and spike traps on the floor;
- destructible geometry vs. permanent walls.

The minimap in the bottom-right corner builds a tile-level visited map. AI companions should use an equivalent awareness model so movement choices are coherent.

Implementation:

- **Door awareness**: before pathing, scan tiles along the A* route for closed-door entities (`actDoor`). If a closed but unlocked door blocks the path, walk up to it and interact (same `selectedEntity + inrange` mechanism used by autoplay). If locked, seek an alternate route.
- **Trap awareness**: maintain a per-level set of known trap tile positions (populated when the AI steps near them or they become visible). Bias path cost upward for known trap tiles so the path planner avoids them.
- **Tile cost layer**: expose a lightweight `int aiTileCost[mapWidth * mapHeight]` array, updated each tick for doors and known traps, passed as a hint to `generatePath` if the function supports custom cost hints, otherwise used as a post-path filter to choose alternate routes.
- Keep this compatible with both `AIPartyController` (companions) and `AutoplayController` (player 0 autoplay).

Validation:

- Build.
- Run a dungeon level that has locked doors and bear traps.
- Confirm companions path around known traps rather than through them.
- Confirm companions open closed unlocked doors rather than getting blocked.

### M10 - Urgency Mode (Player Death → Companions Find the Exit)

Problem:

When player 0 dies (`stats[0]->HP <= 0`), AI companions currently do nothing useful. The player is stuck until the level ends or they quit. Companions should autonomously find and trigger the exit (trapdoor / ladder) so the player respawns on the next level.

Implementation:

- **Death detection**: in `updatePlayerController`, detect `stats[0]->HP <= 0` or `players[0]->entity == nullptr`. Switch all AI slots to a new `ControllerMode::Urgency`.
- **Urgency behavior priority**:
  1. If enemies are attacking the AI, fight back briefly (don't sprint to exit while being hit);
  2. Otherwise, clear path and search the map for the nearest exit entity (`actLadder` with `trapdoor` behavior);
  3. Path and move toward the exit;
  4. Interact with the exit the same way autoplay does (`selectedEntity[slot] = exitEntity; inrange[slot] = true`), triggering `loadnextlevel = true`.
- **Exit search**: iterate `map.entities` looking for entities with `behavior == &actLadder`. If the level has a trapdoor (requires long right-click hold), use the `interactHoldEnd` mechanism already implemented in `AutoplayController`.
- **Return to normal**: once the level changes (`onLevelChange()`), exit urgency mode and resume normal follow/combat.
- **HUD hint**: `messagePlayer(0, ...)` when urgency mode starts: `"[AIParty] Your party is heading for the exit..."`.

Validation:

- Build.
- Run a dungeon level. Kill player 0 via console or dev flag. Confirm `[AIParty] Urgency mode: ...` log, companions move toward exit, `loadnextlevel` triggers, player respawns on next level.
- Confirm urgency mode ends cleanly on level load.

## Commit and Push Policy

After each milestone or stable sub-milestone:

1. Build Release.
2. Run the relevant smoke test.
3. Inspect log markers.
4. Commit only related files.
5. Push to `origin/dev_feature_multi`.

Suggested commit prefixes:

- `ai-party: ...`
- `autoplay: ...`
- `docs: ...`
- `test: ...`

## Immediate Next Task

Current validated state (2026-06-10):

- Build Release passes.
- Smoke test passes: `-quickstart=healer -aiparty=healer,wizard -aipartytestenemy -windowed -size=1280x720`, 40 seconds, no crash.
- Confirmed log markers: wizard caster casts spell 4; healer heals player/AI and returns to follow; no healer attack log during the smoke window.
- M8 is partially implemented: caster role and passive healer are in place. Rogue/light-fighter behavior is still pending.
- M9 is partially implemented: nearby unlocked door opening, nearby loot pickup, simple auto-equip, and defensive potion usage are in place. Trap avoidance and a real tile-cost layer remain pending.
- M10 is partially implemented: companions enter urgency mode when player 0 is dead, seek `actLadder`/`actLadderUp`, and reset state on level change. Needs a dedicated death/exit smoke test.

M7 implemented (native ranged attack, null entity pointer fix). Next up:

- **M8** — Coherent role behaviors: add `Role::Caster`, healer stays passive, rogue light-fighter.
- **M9** — Map-aware navigation: door opening, trap avoidance, tile cost layer.
- **M10** — Urgency mode: companions find and trigger exit when player 0 is dead.
