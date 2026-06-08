# Analyse projet

## Objectif courant

Ameliorer Barony pour permettre au joueur solo de creer des compagnons IA selectionnables, puis d'etendre progressivement leurs comportements. Avant de reprendre cette suite, le changement demande est : le sorcier doit commencer avec tous les sorts apprenables par grimoire.

## Structure utile

- `src/charclass.cpp` gere les stats et loadouts de classe.
- `src/magic/spell.cpp` gere l'apprentissage des sorts avec `addSpell()`.
- `src/magic/magic.hpp` expose `addSpell()`, `getSpellFromID()` et `getSpellIDFromSpellbook()`.
- `src/items.hpp` declare `SPELL_ITEM` et les types `SPELLBOOK_*`.
- `src/companions/` contient les nouveaux gestionnaires pour les compagnons et joueurs IA.
- `docs/dev_feature_multi_plan.md` documente le plan de progression IA.

## Analyse technique

- Les sorts appris ne doivent pas etre ajoutes manuellement dans l'inventaire.
- `addSpell()` cree l'entree dans `players[player]->magic.spellList` et l'item `SPELL_ITEM`.
- Les grimoires peuvent etre mappes a des sorts via switch historique ou attribut `spellbook_spell`.
- La solution robuste est donc de parcourir les items de categorie `SPELLBOOK`, de convertir chaque grimoire en `spellID`, puis d'appeler `addSpell()`.

## Etat IA compagnons

- Les slots IA crees depuis l'UI apparaissent maintenant et suivent le joueur.
- Le jeu ne doit pas passer en split-screen ni attendre des manettes pour ces slots IA.
- Les IA ont un premier comportement de combat simple.
- Le follower healer historique est conserve separement.

## Risques

- Donner trop de sorts peut rendre l'UI de sorts tres chargee.
- Certains sorts sans grimoire sont probablement techniques ou contextuels ; les ajouter directement serait risque.
- Les compagnons IA ne sont pas encore des joueurs complets du point de vue resurrection, sauvegarde, niveau suivant et routines de classe.
