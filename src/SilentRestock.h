#pragma once

// tweakAutoRestockInventory and TweakerMore's container processors without opening
// the container screen (the way LHolo's client-only material grab works).
// See SilentRestock.cpp.
namespace item_scroller::silent {

bool install();
void uninstall();

// Swap two inventory slots (0-8 hotbar, 9-35 inventory) without a screen: one
// ItemStackRequest, the server's answer applied locally. False when busy.
bool requestSwap(int a, int b);
// 0 = no swap pending / done, 1 = waiting, -1 = refused or timed out (reset after reading)
int swapState();

} // namespace item_scroller::silent
