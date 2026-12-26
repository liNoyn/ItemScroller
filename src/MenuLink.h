#pragma once

// The Config button of ModMenu (https://github.com/liNoyn/ModMenu) opens ItemScroller's own settings
// screen while a world is open. Elsewhere that screen cannot be shown, and ModMenu falls back to
// what the mod shares through Harness. Without ModMenu nothing changes.
namespace item_scroller::menu_link {

// Client thread, every frame, whichever screen is up. True when the settings screen is to be
// opened now: the pause menu is out of the way and the HUD is on top.
bool onFrame();
void disconnect();

} // namespace item_scroller::menu_link
