#pragma once

#include "Config.h"

class ContainerScreenController;

namespace item_scroller::scroller {

// Installs the container-screen hooks and input listeners. Returns false if a required hook failed.
bool install();
void uninstall();
// The container screen being processed (UI thread), or nullptr.
::ContainerScreenController* activeScreen();
// Does what a press of the hotkey does, from any thread. Only for those that need no
// open container: the feature toggles and the config screen.
bool canPress(opt::Id id);
void press(opt::Id id);

} // namespace item_scroller::scroller
