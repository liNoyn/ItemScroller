#pragma once

#include "Inv.h"

#include <memory>
#include <string>
#include <vector>

class ItemStack;
class RecipeIngredient;

namespace item_scroller::crafting {

constexpr int kPerPage = 18;
constexpr int kPages   = 8;
constexpr int kTotal   = kPerPage * kPages; // RecipeStorage(8 * 18)

struct RecipeItem {
    ItemKey                    key;
    int                        count = 0;
    std::string                name;
    std::string                snbt;  // full item data (NBT included), like the Java NBT file
    std::shared_ptr<ItemStack> stack; // live copy for drawing
    bool                       hashed = true; // key.dataHash is known
    [[nodiscard]] bool empty() const { return key.empty(); }
};

struct Recipe {
    std::vector<RecipeItem> cells; // grid contents (9 or 4)
    RecipeItem              result;
    // per cell: the ingredient of the game's recipe, for other items it takes as
    // well (any planks); empty = only the stored items. Set by resolved().
    std::vector<RecipeIngredient const*> wants;
    [[nodiscard]] bool      valid() const { return !result.empty(); }
};

// persistence (per world / server, like recipes_<world>.nbt)
void onWorldJoin(std::string const& worldName);
void onWorldLeave();
void save();

bool isCraftingScreen(ContainerManagerController& mgr);

// selection
int           selected();
int           firstVisible(); // (selected / 18) * 18
void          select(int index);
void          scrollSelection(bool forward);
void          handleSelectionKey(int vk, bool shift); // 1..9, arrows
Recipe const& recipe(int index);
ItemStack const* displayStack(RecipeItem const& item); // for icons (count 1)

// actions (UI thread, cursor empty)
void storeToSelection(Ctx& ctx);                                   // pick block over the output
void clickRecipe(Ctx& ctx, int id, int button, bool shift, bool dropHeld); // 1 = left, 2 = right, 3 = middle
void scrollOverOutput(Ctx& ctx, bool moveToOther, bool modStack, bool modEverything);
void rightClickCraftOneStack(Ctx& ctx);
void craftEverything(Ctx& ctx);
void startMassCraft(Ctx& ctx);
void moveCraftResults(Ctx& ctx);
void throwCraftResults(Ctx& ctx);

// runs the active job; returns requests issued
int  tick(Ctx& ctx, int budget);
bool busy();
void cancel();

} // namespace item_scroller::crafting
