#pragma once

namespace item_scroller::scroller {

// Installs the container-screen hooks and input listeners. Returns false if a required hook failed.
bool install();
void uninstall();

} // namespace item_scroller::scroller
