#pragma once

#include "Config.h"

#include "Inv.h"

#include <string>

namespace item_scroller::tweaks {

// TweakerMore autoCleanContainer / autoFillContainer: process a storage
// container right after it opens, then close it.
void tick(Ctx& ctx);
void reset();

// Leaves the open container screen like Esc does. With waitForEntered it returns
// false while the screen is still opening (call again next tick).
bool closeScreen(Ctx& ctx, bool waitForEntered = true);

void message(std::string const& text);
// Shown above the hotbar, like malilib InfoUtils.printActionbarMessage.
void actionbar(std::string const& text);

// Hook on the container contents packet (the moment Java processes).
bool install();
void uninstall();
// TweakerMore pretty names ("Auto Villager Trade Favorites").
std::string prettyName(opt::Id id);

} // namespace item_scroller::tweaks
