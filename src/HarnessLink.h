#pragma once

// The optional connection to Harness (https://github.com/liNoyn/Harness), a hub
// through which mods find each other: other mods can see, rebind and press the
// hotkeys (and are told about clashes) and change the options. Without Harness
// nothing changes.
namespace item_scroller::harness_link {

// UI thread.
void connect();
void disconnect();
void onFrame();       // follows the language of the texts
void onConfigSaved(); // tells Harness which hotkeys changed

// MiniHUD's config screen, as malilib's list of mods offers it: whether it is
// there, and its key pressed once the game has taken the mouse back.
bool hasMiniHud();
void pressMiniHud();

} // namespace item_scroller::harness_link
