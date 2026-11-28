#pragma once

#include "Inv.h"

#include <atomic>
#include <string>
#include <vector>

class ScreenView;

namespace item_scroller::trading {

// Hovered trade row (set from the screen-event hook on the UI thread).
extern std::atomic<int> gHoveredTier;
extern std::atomic<int> gHoveredRow; // -1 = none

void onWorldJoin(std::string const& worldName);
void onWorldLeave();
void save();

bool isTradeScreen(ContainerManagerController& mgr);

// Mouse on the trade list (Java MixinMerchantScreen.onMouseClicked)
void middleClickRow(Ctx& ctx, int tier, int row, bool global);
void rightClickRow(Ctx& ctx, int tier, int row);
// villagerTradeFavorites hotkey
void tradeAllFavorites(Ctx& ctx);
// Scrolling over the trade output slot (tryMoveItemsVillager)
void scrollOverOutput(Ctx& ctx, bool moveToOther, bool modStack);

int  tick(Ctx& ctx, int budget);
bool busy();
void cancel();

// The screen is destroyed (a new one may be made at the same address).
void screenGone(ContainerScreenController const* screen);

// True once after the trade list was re-sorted in place: the screen tick then
// asks for a full rebind / relayout so the rows are rebuilt.
bool takeRelayoutRequest();

// Rows per tier as laid out in the trade list (updated while drawing).
void setRowLayout(std::vector<int> rowsPerTier);

// For drawing the favorite stars: (tier,row) -> 0 none, 1 local (yellow), 2 global (purple)
int favoriteMark(Ctx& ctx, int tier, int row);
// villagerOfferUsesDisplay: uses and max uses of the offer in that row
bool offerUses(Ctx& ctx, int tier, int row, int& uses, int& maxUses);

bool installHooks();
void uninstallHooks();

} // namespace item_scroller::trading
