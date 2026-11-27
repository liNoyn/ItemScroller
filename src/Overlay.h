#pragma once

#include <atomic>

#include <tuple>
#include <vector>

class ContainerScreenController;
class MinecraftUIRenderContext;
class Font;
class ItemStack;

#include "ll/api/event/render/UIRenderEvent.h"

namespace item_scroller::overlay {

// Read by the input thread.
extern std::atomic<bool> gConfigOpen;      // malilib-style config screen is shown (modal)
extern std::atomic<bool> gRecipeViewShown; // recipe view is shown
extern std::atomic<int>  gHoveredRecipe;   // recipe id under the pointer, -1 = none
extern std::atomic<bool> gTextFocus;       // a vanilla text box has focus
extern std::atomic<bool> gConfigRefocus;   // game window activated while the config is open
extern std::atomic<bool> gConfigCloseRequest; // the game window lost focus: close the config

// Config screen input (input thread -> UI thread queue)
void requestOpenConfig();
void configMouse(int button, bool down, int x, int y); // button 1/2/3, x/y in window pixels
void configWheel(int dir, int x, int y);
void configMove(int x, int y);
void configKey(int vk, bool down);
void closeConfig();

// Item icons drawn the way the recipe view draws them: (stack, x, y, scale), 16 px at scale 1.
void drawItemIcons(MinecraftUIRenderContext& ui, Font& font, std::vector<std::tuple<ItemStack const*, float, float, float>> const& items);

// Called for every UI render.
void render(ll::event::AfterUIRenderEvent& event, ContainerScreenController* active, int queuedClicks);

} // namespace item_scroller::overlay
