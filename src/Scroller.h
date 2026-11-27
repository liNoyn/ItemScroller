#pragma once

class ContainerScreenController;

namespace item_scroller::scroller {

// Installs the container-screen hooks and input listeners. Returns false if a required hook failed.
bool install();
void uninstall();
// The container screen being processed (UI thread), or nullptr.
::ContainerScreenController* activeScreen();

} // namespace item_scroller::scroller
