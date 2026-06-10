# AGENT_CONTEXT

## Note recente - fix suivi IA compagnons

- `getFormationTile` utilisait la distance follower→tuile comme score (l'IA restait sur place). Fix : score par distance tuile→position ideale de formation.
- `kFollowStartDistance` 36→20, `kPathRefreshTicks` 1s→0.5s, `kFollowAcceleration` 0.075→0.085, `kSearchRadius` 2→3.
- Ajout : quand `targetTileChanged` mais distance < kFollowStartDistance, on met a jour `state.targetTileX/Y` directement au lieu d'ignorer le changement.
- Build + test requis.

## Note recente - M7 ranged natif

- **Crash root cause trouve** : `players[PLAYER_NUM]->entity = my` n'est assigne que dans le bloc `isLocalPlayer()` (actplayer.cpp ~9627). Pour les slots IA (`isSimulatedPlayerSlot`), ce pointeur restait null. `Entity::attack()` le dereference immediatement → access violation.
- **Fix** : ajout de `if (isSimulatedPlayerSlot(PLAYER_NUM)) { players[PLAYER_NUM]->entity = my; }` juste avant `updatePlayerController()` dans `actPlayer()`.
- **M7 implemente** : `applyRangedPrototypeHit` remplace par `aiEntity.attack(pose, charge, nullptr)` quand un arc/arbalete est equipe. L'IA tire une vraie fleche dans la direction du yaw. Fallback sur le prototype si pas d'arme a distance equipee.
- Includes : ajout de `"../items.hpp"` dans `AIPartyController.cpp` pour `isRangedWeapon()`.
- Build Windows requis pour valider (cmake + test `-aiparty=healer,hunter -aipartytestenemy`).
- Push git depuis Windows requis (index.lock detenu par le process Windows).

## Note recente - autoplay portes

- L'autoplay a ete etendu apres validation initiale : priorite effective `combat > switches > portes deverrouillees proches > loot > sortie`.
- Test Windows OK : `-quickstart=healer -aiparty=healer,warrior -autoplay` active le switch de `start.lmp`, ouvre une porte proche (`opens door uid=121`), declenche la trappe, genere le niveau 1 et respawn les slots IA.
- Le bruit de log `seeking ladder` a ete retire apres validation.
- M2 autoplay implemente : detection de blocage par echantillonnage de position, recovery court, refresh de path et skip temporaire des cibles item/porte/switch bloquees. Build Release OK et smoke test `-autoplay` OK.
- M3 autoplay implemente en premiere passe : carte de tuiles visitees, recherche de frontiere locale sur niveaux non-start, cooldown temporaire combat/progression quand une cible bloque, et logs `exploring frontier tile ...`. Build Release OK et smoke test `-autoplay` OK.
- M4 autoplay implemente en premiere passe : scoring auto-equip pondere par classe/categorie/slot, logs `auto-equipping ... score=... previous=... class=...`. Build Release OK et smoke test `-autoplay` OK.
- M5 autoplay implemente en premiere passe : scan survie avec potions de soin/restauration magique et nourriture simple selon seuils HP/MP/HUNGER, logs `uses survival ...`. Build Release OK et smoke test `-aipartytestenemy -autoplay` OK.
- M6 autoplay implemente en premiere passe : combat joueur plus prudent selon classe, retrait si HP bas, healer/ranged/caster gardent plus de distance au lieu de foncer systematiquement. Build Release OK et smoke test `-aipartytestenemy -autoplay` OK.

## Changements effectues

### Session actuelle – Autoplay bot (mode solo joueur 0)

- Nouveau module `src/companions/AutoplayController.hpp/.cpp` : bot autoplay activable/desactivable via la touche **F9** pendant le jeu.
- Machine a etats : `Idle → SeekMonster → SeekItem → SeekSwitch → InteractSwitch → SeekLadder → InteractLadder`.
- Priorites par ordre : combat (monsters proches) > levier/switch non active > recherche de la sortie (ladder/trapdoor) > loot (items au sol). Le loot passe apres les objectifs de progression pour eviter que `start.lmp` reste bloque sur les objets de depart.
- Auto-equip periodique : apres chaque ramassage, le bot scanne l'inventaire et equipe tout item non maudit qui score mieux que l'equipement actuel dans le bon slot (utilise `items[type].item_slot` + `useItem()`).
- Navigation : memes primitives que `AIPartyController` (`generatePath`, `clipMove`, `GENERATE_PATH_ALLY_FOLLOW`).
- Interactions de progression : le bot appelle directement `toggleSwitch()` sur le levier, puis pose `loadnextlevel = true` quand il est assez proche de la sortie. Le flux UI `selectedEntity` a ete evite pour ces deux cas car il pouvait rester bloque sur le curseur/tooltip pendant les tests automatises.
- Hook dans `actPlayer()` : apres `updatePlayerController`, avant le reste de la frame. Quand autoplay est actif, `vel_x/vel_y` sont remis a zero apres `update()` pour eviter le double-deplacement avec la physique d'entree normale.
- Ajout du flag dev `-autoplay` pour valider le mode sans injection clavier fragile ; le toggle joueur reste **F9**.
- `Autoplay::onLevelChange()` appele dans `game.cpp` au moment ou `loadnextlevel` est consomme : remet a zero la navigation et les switches deja actives.
- Ajout dans `src/CMakeLists.txt` et `build/barony.vcxproj`.

### Sessions precedentes

- Ajout d'un helper dans `src/charclass.cpp` pour detecter les sorts deja connus par un joueur.
- Ajout d'un helper dans `src/charclass.cpp` pour donner a un joueur tous les sorts associes a des grimoires (`SPELLBOOK`) valides.
- Le loadout `CLASS_WIZARD` appelle maintenant ce helper apres son equipement de depart.
- Les travaux precedents de `dev_feature_multi` restent en place : panel de creation de slots IA, spawn de joueurs IA, follower healer de test, suivi de formation et premier comportement d'assistance/combat.
- Ajout d'un marqueur explicite `aiPlayerSlots[]` dans `AIPartyManager` pour identifier les slots joueur reserves aux IA.
- Le follower healer prototype ne spawn plus quand l'AI party est active, afin que les tests ne soient pas pollues par `CompanionManager`.
- Le mode dev `-aipartytestenemy` spawn maintenant une vague adaptee au role teste : 3 rats avec un fighter, 1 rat sinon, puis applique une blessure controlee non letale au joueur 0 et au premier non-healer IA pour valider le heal de facon deterministe.
- Le healer IA choisit maintenant une cible de soin parmi le joueur 0 et les slots IA blesses a portee ; le joueur 0 reste prioritaire quand il est sous le seuil de heal.
- Les soins du healer sur un autre membre IA affichent maintenant un message joueur, par exemple `[AIParty] AI healer heals AI warrior for 8 HP.`
- Les classes IA sont maintenant mappees vers des roles plus precis pour le CLI et le menu : warrior/barbarian/monk/punisher en `fighter`, healer/cleric/paladin en `healer`, plusieurs classes magie/distance en `ranged`.
- Premier comportement `fighter` : recherche de cible plus large, abandon de cible plus tardif, portee d'attaque melee legerement plus permissive, cooldown plus court, et tentative d'aggro plus directe.
- Premier comportement `ranged` : recherche de cible plus large, distance minimale preferee, recul si la cible est trop proche, et degats prototypes directs bornes pour eviter le crash observe avec l'attaque joueur native sur slot IA.

## Choix techniques

- Le sorcier recoit les sorts via `addSpell(spellID, player, true)`.
- Ce choix garde synchronises la liste magique du joueur et les items `SPELL_ITEM` utilises par l'interface et le cast.
- Les sorts ajoutes sont ceux qui ont un grimoire valide dans les donnees du jeu.
- Les sorts techniques sans grimoire ne sont pas forces pour eviter un etat incoherent dans l'UI ou le systeme de cast.
- La detection parcourt `items[]` et accepte aussi les grimoires issus des attributs de donnees/mods via `getSpellIDFromSpellbook()`.
- Les slots IA sont maintenant marques cote `AIPartyManager` en plus d'etre gardes `client_disconnected=true`, ce qui separe mieux l'etat IA de l'etat input/multijoueur humain.

## Fichiers touches (session autoplay)

- `src/companions/AutoplayController.hpp` ← nouveau
- `src/companions/AutoplayController.cpp` ← nouveau
- `src/actplayer.cpp` (include + hook F9 + reset vel apres update)
- `src/game.cpp` (include + appel `Autoplay::onLevelChange()` au changement de niveau)
- `src/CMakeLists.txt` (ajout AutoplayController.cpp)
- `AGENT_CONTEXT.md`

## Fichiers touches (sessions precedentes)

- `src/charclass.cpp`
- `src/companions/AIPartyManager.hpp`
- `src/companions/AIPartyManager.cpp`
- `src/companions/AIPartyController.cpp`
- `src/actplayer.cpp`
- `ANALYSE_PROJET.md`

## Tests effectues

- Compilations effectuees :
  - macOS precedent : `cmake --build /Users/anthonyduprez/Documents/GitHub/Barony/build --target barony -j2`
  - Windows actuel : `cmake --build C:\GitHub\Barony\build --config Release --target barony -- /m:2`
- Resultat :
  - builds OK ;
  - warnings macOS/OpenGL/rapidjson existants, sans erreur de compilation liee au changement.
- Test de lancement effectue :
  - `/Users/anthonyduprez/Documents/GitHub/Barony/build/barony.app/Contents/MacOS/barony -datadir '/Users/anthonyduprez/Library/Application Support/Steam/steamapps/common/Barony/Barony.app/Contents/Resources' -quickstart=wizard -windowed -size=1280x720`
  - `C:\GitHub\Barony\build\Release\barony.exe -datadir="C:\Program Files (x86)\Steam\steamapps\common\Barony" -quickstart=healer -aiparty=healer,warrior -aipartytestenemy -windowed -size=1280x720`
- Resultat :
  - entree en jeu OK ;
  - test Windows IA OK : slots IA 1 et 2 spawnent, attaquent les ennemis de test, repassent en follow et tiennent formation d'apres `build/Release/log.txt` ;
  - test heal OK : `-aipartytestenemy` blesse player 0 a 11/20 HP et le warrior IA a 16/30 HP, `AI healer` soigne player 0, puis soigne le warrior IA apres cooldown avec message joueur visible ;
  - test role OK : `AI warrior` est configure et prepare avec `role=fighter` ;
  - test fighter OK : les logs montrent `AI player slot 2 fighter attacks target ...` plusieurs fois, pendant que les soins restent fonctionnels ;
  - test ranged OK : `-aiparty=healer,hunter -aipartytestenemy` configure `AI hunter` en `role=ranged`, blesse le hunter, logge `AI player slot 2 ranged hits target ...`, repasse en follow apres la mort/disparition du rat, puis le healer soigne le hunter ;
  - test autoplay OK : `-quickstart=healer -aiparty=healer,warrior -autoplay` active le mode autoplay, atteint le levier de `start.lmp`, declenche la sortie, genere le niveau mine suivant, affiche `Welcome to dungeon level 1`, puis respawn les slots IA sur le nouveau niveau ;
  - aucun spawn `[Companions]` observe pendant le test AI party ;
  - pas de crash observe ;
  - fermeture propre avec `pkill -x barony`, puis verification qu'aucun process `/MacOS/barony` ne tourne.

## Problemes connus

- Je n'ai pas ouvert manuellement l'onglet de sorts pendant le test ; la validation est donc compilation + entree en jeu, pas une verification exhaustive de chaque icone dans l'UI.
- Les sorts donnes sont les sorts apprenables par grimoire. Hypothese : c'est le sens voulu de "tous les sorts du jeu".
- Les sorts IA compagnons existent mais leur logique d'action reste incomplete : ils suivent et attaquent en version simple, mais ne jouent pas encore toutes les decisions de classe.
- L'attaque ranged utilise maintenant `Entity::attack()` natif avec un vrai arc quand le slot IA a un arc equipe (M7). Le prototype `applyRangedPrototypeHit` reste en fallback si pas d'arme a distance equipee. Build + test Windows requis pour confirmer aucun crash.
- L'autoplay est une base fonctionnelle, pas une IA de run complete : il sait quitter `start.lmp`, chercher monstres/objets, auto-equiper une upgrade simple et reset sa navigation au changement de niveau. Il lui manque encore une exploration de salles robuste, l'ouverture proactive des portes, l'usage de consommables et une evaluation d'equipement par classe/race plus fine.

## Tests a effectuer (build Windows)

- `cmake --build C:\GitHub\Barony\build --config Release --target barony -- /m:2`
- Lancer : `C:\GitHub\Barony\build\Release\barony.exe -datadir="C:\Program Files (x86)\Steam\steamapps\common\Barony" -quickstart=warrior -windowed -size=1280x720`
- En jeu, appuyer sur **F9** : message "[Autoplay] Mode autoplay ACTIVE" doit apparaitre.
- Observer que le personnage se deplace vers la sortie en activant levier/porte/trapdoor.
- Appuyer a nouveau sur **F9** pour desactiver.
- Tester aussi avec `-quickstart=warrior -aiparty=healer,fighter` pour verifier que autoplay (bot joueur 0) coexiste avec les IA compagnons.

## Plan de developpement (milestones)

- **M8** – Comportements de role coherents : ajout `Role::Caster` pour mages (castSpell), healer reste passif en formation sauf urgence, rogue → light-fighter.
- **M9** – Navigation carte-aware : l'IA ouvre les portes fermees non verrouillees sur son chemin, evite les tuiles pieges connues (bear trap, spike trap), layer de cout de tuile transmis au pathfinder.
- **M10** – Urgency mode : quand `stats[0]->HP <= 0`, toutes les IA switchent en `ControllerMode::Urgency`, clearent leur path, cherchent l'entite sortie (`actLadder`/trapdoor), s'y rendent et l'activent (`selectedEntity+inrange`) pour que le joueur respawn au niveau suivant. Message joueur : `[AIParty] Your party is heading for the exit...`. Retour au mode normal sur `onLevelChange()`.

## Reste a faire

### Etat courant (2026-06-10)

- Build Release OK.
- Smoke test OK : `-quickstart=healer -aiparty=healer,wizard -aipartytestenemy -windowed -size=1280x720`, 40 s, sans crash.
- M8 partiel implemente : `Role::Caster` pour wizard/arcanist/conjurer/mesmer/shaman, cast via `castSpell()`, healer passif hors portee melee apres les soins.
- M9 partiel implemente : ouverture de portes non verrouillees proches, pickup de loot proche, auto-equip simple, potions defensives.
- M10 partiel implemente : mode urgency sur mort joueur 0, recherche `actLadder`/`actLadderUp`, pathing vers sortie, reset via `Companions::AIParty::onLevelChange()`.
- Validations restantes : test interactif de M10, trap avoidance/tile-cost reel, mode rogue/light-fighter.

- **M7 en attente de build/test Windows** : `cmake --build C:\GitHub\Barony\build --config Release --target barony -- /m:2`, puis `-aiparty=healer,hunter -aipartytestenemy`, confirmer logs `AI player slot 2 ranged fires` et fleches visibles, aucun crash.
- **Push git depuis Windows** : `git -C C:\GitHub\Barony push origin dev_feature_multi` (le commit M7 est en attente — index.lock detenu par Windows, faire le commit+push ensemble depuis le terminal Windows).
- Affiner la navigation autoplay : le bot peut se bloquer sur des couloirs etroits ; ajouter une detection de blocage + tentative de deblocage (rotation + re-path).
- Verifier visuellement l'onglet des sorts du sorcier dans une session de jeu interactive.
- Continuer `dev_feature_multi` :
  - sauvegarde/reprise et transitions de niveau pour les IA compagnons ;
  - actions de combat par classe plus specifiques (sorts pour mage IA, arc pour ranged IA).

## Informations utiles pour reprise

- Branche de travail actuelle : `dev_feature_multi`.
- Executable build local :
  - `/Users/anthonyduprez/Documents/GitHub/Barony/build/barony.app/Contents/MacOS/barony`
- Datadir Steam utilise pour lancer le build :
  - `/Users/anthonyduprez/Library/Application Support/Steam/steamapps/common/Barony/Barony.app/Contents/Resources`
- Commande de build :
  - `cmake --build /Users/anthonyduprez/Documents/GitHub/Barony/build --target barony -j2`
- Pour fermer le jeu apres test :
  - `pkill -x barony`
- Aucun sous-agent externe n'a ete utilise. Pour recreer le contexte, lire ce fichier puis `ANALYSE_PROJET.md`.
- Etat GitHub local au moment du push :
  - branche : `dev_feature_multi`
  - remote de push : `origin` -> `https://github.com/AnthonyDpz/Barony.git`
  - `gh auth status` signale un token invalide pour `AnthonyDpz`; le push git peut fonctionner via les identifiants Git, mais la creation de PR via `gh` necessite une re-authentification.
