#pragma once

// Ports of pugur523/ama-tweaks (MIT) features:
// tweakAutoEat, tweakAutoFireworkGlide, tweakCompactScoreboard,
// tweakSafeStepProtection, tweakPreventBreakingAdjacentPortal,
// tweakPreventPlacementOnPortalSides. (tweakHold* live in Movement.cpp,
// tweakAutoRestockInventory in Tweaks.cpp.)
namespace item_scroller::ama {

bool install();
void uninstall();

} // namespace item_scroller::ama
