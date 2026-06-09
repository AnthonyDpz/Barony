#pragma once

class Entity;

namespace Autoplay
{

// Returns true if autoplay is active for this player slot (only slot 0 currently).
bool isEnabled(int playerNum);

// Set autoplay on/off for the given player slot.
void setEnabled(int playerNum, bool enabled, bool announce);

// Toggle autoplay on/off for the given player slot.
void toggle(int playerNum);

// Called every tick from actPlayer() for the local player 0.
// Returns true if autoplay consumed the frame (caller should skip normal input).
bool update(Entity& playerEntity, int playerNum);

// Notify the controller that the level map has changed (call on level load).
void onLevelChange();

} // namespace Autoplay
