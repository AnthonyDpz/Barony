#pragma once

namespace Companions
{

constexpr int kMaxCompanions = 3;
constexpr int kCompanionNameLength = 32;
constexpr int kDefaultPlayerRace = 0;
constexpr int kDefaultPlayerClass = 2;

enum class Role
{
	Follow,
	Fighter,
	Ranged,
	Healer,
	Caster, // wizard / arcanist / conjurer / mesmer / shaman - offensive spells
	Buffer
};

struct Definition
{
	int playerRace = kDefaultPlayerRace;
	int playerClass = kDefaultPlayerClass;
	Role role = Role::Follow;
	char name[kCompanionNameLength] = {};
};

const char* roleToString(Role role);

}
