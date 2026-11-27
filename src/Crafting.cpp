// Crafting features, following fi.dy.masa.itemscroller (pre-rewrite 1.20.x):
// RecipeStorage / RecipePattern / InventoryUtils crafting helpers.

#include "Crafting.h"
#include "NetSync.h"

#include <Windows.h>

#include "Config.h"
#include "Hotkey.h"
#include "mod/ItemScrollerMod.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <fstream>
#include <map>
#include <memory>
#include <unordered_map>

#include "nlohmann/json.hpp"

#include "mc/client/gui/screens/controllers/ContainerScreenController.h"
#include "mc/world/containers/managers/controllers/ContainerManagerController.h"
#include "mc/world/item/ItemStack.h"

namespace item_scroller::crafting {

namespace {

std::array<Recipe, kTotal> gRecipes;
int                        gSelected = 0;
bool                       gDirty    = false;
std::string                gWorld; // "" = global file

std::unordered_map<std::string, std::unique_ptr<ItemStack>> gDisplayStacks;

// ---------------------------------------------------------------------------
// Jobs: multi-tick versions of the Java click loops (Bedrock updates the
// crafting output one UI tick after the grid changes).
// ---------------------------------------------------------------------------

enum class JobType { None, ShiftClickOutput, CraftAsMany, RightClickStack, DropOutputUntilEmpty, DelayedCraft, MassCraft };

enum class Delayed { None, OneSet, ShiftClick, DropOne, DropAll, DropAllCarpet };

struct Job {
    JobType    type = JobType::None;
    RecipeItem result;
    Recipe     recipe;
    int        wait       = 0;
    int        iterations = 0;
    int        lastCount  = -1;
    bool       refilled   = false;
    Delayed    delayed    = Delayed::None;
    int        ticker     = 0;
    int        logs       = 0;
    int        refills    = 0;
    long long  actionAt   = 0; // last time this job moved items (netsync)
    int        lastCrafted = -1;
    long long  stepStartRequests = -1; // netsync::sentRequests() when the last step ran
    int        stepCrafted       = 0;
    int        followUp          = 0;   // frames left to craft right after a refill
    double     requestsPerCraft  = 3.0; // measured, for the mode of the coming step
    double     costPerCraft[2]   = {3.0, 1.5}; // [shift-clicked, thrown]: crafts thrown are stacked on the cursor
    bool       stepDropped       = false;
    bool       lastDropped = false;
    std::chrono::steady_clock::time_point nextRun{};
};

Job gJob;

std::string sanitize(std::string s) {
    for (auto& c : s) {
        if (!(std::isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '_' || c == '.' || static_cast<unsigned char>(c) >= 0x80))
            c = '_';
    }
    return s;
}

std::filesystem::path recipesPath() {
    bool global = on(opt::craftingRecipesSaveFileIsGlobal) || gWorld.empty();
    return configDir() / (global ? std::string("recipes.json") : "recipes_" + sanitize(gWorld) + ".json");
}

nlohmann::json itemToJson(RecipeItem const& i) {
    return {{"id", i.key.type}, {"aux", i.key.aux}, {"Count", i.count}, {"name", i.name}, {"snbt", i.snbt}};
}

RecipeItem itemOf(ItemStackBase const& s) {
    RecipeItem i;
    i.key   = inv::keyOf(s);
    i.count = s.mCount;
    i.name  = inv::displayName(s);
    i.snbt  = inv::toSnbt(s);
    try {
        auto copy                         = std::make_shared<ItemStack>();
        static_cast<ItemStackBase&>(*copy) = s;
        i.stack                           = std::move(copy);
    } catch (...) {}
    return i;
}

RecipeItem itemFromJson(nlohmann::json const& j) {
    RecipeItem i;
    if (!j.is_object()) return i;
    i.key.type = j.value("id", std::string());
    i.key.aux  = j.value("aux", 0);
    i.count    = j.value("Count", 1);
    i.name     = j.value("name", i.key.type);
    i.snbt     = j.value("snbt", std::string());
    return i;
}

void load() {
    for (auto& r : gRecipes) r = Recipe{};
    gSelected = 0;
    gDirty    = false;
    if (!on(opt::craftingRecipesSaveToFile)) return;
    gDisplayStacks.clear();
    try {
        std::ifstream in(recipesPath());
        if (!in) return;
        auto j = nlohmann::json::parse(in, nullptr, false);
        if (j.is_discarded()) return;
        gSelected = std::clamp(j.value("Selected", 0), 0, kTotal - 1);
        for (auto const& o : j.value("Recipes", nlohmann::json::array())) {
            int idx = o.value("RecipeIndex", -1);
            if (idx < 0 || idx >= kTotal) continue;
            Recipe r;
            r.result = itemFromJson(o.value("Result", nlohmann::json()));
            int len  = o.value("Length", 9);
            r.cells.assign(static_cast<size_t>(std::clamp(len, 0, 9)), RecipeItem{});
            for (auto const& ing : o.value("Ingredients", nlohmann::json::array())) {
                int slot = ing.value("Slot", -1);
                if (slot >= 0 && slot < static_cast<int>(r.cells.size())) r.cells[static_cast<size_t>(slot)] = itemFromJson(ing);
            }
            if (r.valid()) gRecipes[static_cast<size_t>(idx)] = std::move(r);
        }
    } catch (...) {
        ItemScrollerMod::getInstance().getSelf().getLogger().warn("Failed to read {}", recipesPath().string());
    }
}

// ---------------------------------------------------------------------------
// Grid helpers
// ---------------------------------------------------------------------------

Slot outputSlot() { return {inv::kCraftOutput, 0}; }
Slot gridSlot(int i) { return {inv::kCraftGrid, i}; }
int  gridSize(Ctx& ctx) { return ctx.mgr.getContainerSize(inv::kCraftGrid); }

bool outputMatches(Ctx& ctx, RecipeItem const& result) {
    auto const* out = inv::stackAt(ctx.mgr, outputSlot());
    return out && inv::matches(*out, result.key);
}

int maxStackOf(Ctx& ctx, ItemKey const& key) {
    for (auto const& c : inv::playerCollections(ctx.mgr)) {
        int size = ctx.mgr.getContainerSize(c);
        for (int i = 0; i < size; ++i) {
            if (auto const* s = inv::stackAt(ctx.mgr, {c, i}); s && inv::matches(*s, key)) return s->getMaxStackSize();
        }
    }
    return 64;
}

// shift-click the slot; if that fails, throw the stack (clearCraftingGridOfItems)
void clearSlot(Ctx& ctx, Slot const& slot) {
    auto const* s = inv::stackAt(ctx.mgr, slot);
    if (!s) return;
    inv::autoPlace(ctx, slot, s->mCount);
    if (inv::stackAt(ctx.mgr, slot)) inv::drop(ctx, slot, false);
}

// clearFirstCraftingGridOfItems / clearCraftingGridOfItems
void clearGrid(Ctx& ctx, Recipe const* recipe, bool nonMatchingOnly) {
    int size  = gridSize(ctx);
    int limit = recipe ? std::min(size, static_cast<int>(recipe->cells.size())) : size;
    for (int i = 0; i < limit; ++i) {
        auto const* s = inv::stackAt(ctx.mgr, gridSlot(i));
        if (!s) continue;
        if (nonMatchingOnly && recipe && inv::matches(*s, recipe->cells[static_cast<size_t>(i)].key)) continue;
        clearSlot(ctx, gridSlot(i));
    }
}

// tryMoveItemsToCraftingGridSlots
bool tryMoveItemsToGrid(Ctx& ctx, Recipe const& recipe, bool fillStacks) {
    int size = gridSize(ctx);
    if (!recipe.valid() || static_cast<int>(recipe.cells.size()) > size) return false;
    clearGrid(ctx, &recipe, true);

    // ItemType.getSlotsPerItem
    std::map<std::string, std::vector<int>> slotsPerItem;
    std::map<std::string, ItemKey>          keys;
    for (int i = 0; i < static_cast<int>(recipe.cells.size()); ++i) {
        auto const& c = recipe.cells[static_cast<size_t>(i)];
        if (c.empty()) continue;
        auto id = c.key.type + "#" + std::to_string(c.key.aux);
        slotsPerItem[id].push_back(i);
        keys[id] = c.key;
    }
    auto players = inv::playerCollections(ctx.mgr);
    for (auto const& [id, targets] : slotsPerItem) {
        auto const& key = keys[id];
        if (fillStacks) {
            // fillCraftingGrid: split the available items evenly over the target slots
            int total = inv::countMatching(ctx.mgr, players, key);
            for (int t : targets) total += inv::countOf(ctx.mgr, gridSlot(t));
            int per = std::min(maxStackOf(ctx, key), total / static_cast<int>(targets.size()));
            for (int t : targets) {
                int need = per - inv::countOf(ctx.mgr, gridSlot(t));
                if (need > 0) inv::pullInto(ctx, gridSlot(t), key, need, players, 64);
            }
        } else {
            // moveOneRecipeItemIntoCraftingGrid: one more item into each target slot
            for (int t : targets) inv::pullInto(ctx, gridSlot(t), key, 1, players, 1);
        }
    }
    return true;
}

void dropMatchingInPlayerInventory(Ctx& ctx, ItemKey const& key) {
    for (auto const& c : inv::playerCollections(ctx.mgr)) {
        int size = ctx.mgr.getContainerSize(c);
        for (int i = 0; i < size; ++i) {
            if (auto const* s = inv::stackAt(ctx.mgr, {c, i}); s && inv::matches(*s, key)) inv::drop(ctx, {c, i}, false);
        }
    }
}

// throwAllNonRecipeItemsToGround
void throwAllNonRecipeItems(Ctx& ctx, Recipe const& recipe) {
    int limit = std::min(gridSize(ctx), static_cast<int>(recipe.cells.size()));
    for (int i = 0; i < limit; ++i) {
        auto const* s = inv::stackAt(ctx.mgr, gridSlot(i));
        if (!s || inv::matches(*s, recipe.cells[static_cast<size_t>(i)].key)) continue;
        auto key = inv::keyOf(*s);
        for (auto const& c : inv::collectionNames(ctx.mgr)) {
            if (inv::isExcluded(c)) continue;
            int size = ctx.mgr.getContainerSize(c);
            for (int k = 0; k < size; ++k) {
                if (auto const* t = inv::stackAt(ctx.mgr, {c, k}); t && inv::matches(*t, key)) inv::drop(ctx, {c, k}, false);
            }
        }
    }
}

int outputCount(Ctx& ctx) { return inv::countOf(ctx.mgr, outputSlot()); }

int gridTotal(Ctx& ctx) {
    int total = 0;
    for (int i = 0, n = gridSize(ctx); i < n; ++i) total += inv::countOf(ctx.mgr, gridSlot(i));
    return total;
}

// Every recipe position holds its ingredient and nothing else is in the grid.
bool gridMatchesRecipe(Ctx& ctx, Recipe const& r) {
    int size = gridSize(ctx);
    if (static_cast<int>(r.cells.size()) > size) return false;
    for (int i = 0; i < size; ++i) {
        auto const* s    = inv::stackAt(ctx.mgr, gridSlot(i));
        bool        want = i < static_cast<int>(r.cells.size()) && !r.cells[static_cast<size_t>(i)].empty();
        if (want ? (!s || !inv::matches(*s, r.cells[static_cast<size_t>(i)].key)) : s != nullptr) return false;
    }
    return true;
}

// Craft by throwing the result (Java THROW on the output slot). Tries the
// vanilla Q-over-slot handler first, then the exact-count manager drop.
// Success is judged by the grid being consumed.
bool dropOutput(Ctx& ctx, bool one) {
    int before = gridTotal(ctx);
    if (before == 0 || outputCount(ctx) == 0) return false;
    inv::drop(ctx, outputSlot(), one);
    if (gridTotal(ctx) < before) return true;
    return inv::dropAmount(ctx, outputSlot(), one ? 1 : outputCount(ctx)) && gridTotal(ctx) < before;
}

// With no room for the result in the inventory (a full inventory of
// ingredients), shift-clicking crafts nothing. Bedrock refuses dropping from
// the result slot, so the result is taken onto the cursor and thrown from there
// - what Java's massCraft does by throwing the result directly.
// Several crafts are stacked on the cursor first and thrown as one stack: one
// drop per stack instead of one per craft. Returns the crafts made.
int throwViaCursor(Ctx& ctx, Recipe const& r, int maxCrafts) {
    auto const* out = inv::stackAt(ctx.mgr, outputSlot());
    if (!out || !inv::cursorEmpty(ctx.mgr) || maxCrafts <= 0) return 0;
    auto players = inv::playerCollections(ctx.mgr);
    if (inv::roomFor(ctx.mgr, players, r.result.key, out->getMaxStackSize()) >= out->mCount) return 0; // room: shift-click
    Slot cursor{"cursor_items", 0};
    int  start  = gridTotal(ctx);
    int  crafts = 0;
    while (crafts < maxCrafts) {
        int before = gridTotal(ctx);
        out        = inv::stackAt(ctx.mgr, outputSlot());
        if (!out || !gridMatchesRecipe(ctx, r) || !outputMatches(ctx, r.result)) break;
        if (auto const* held = inv::stackAt(ctx.mgr, cursor); held && held->mCount + out->mCount > held->getMaxStackSize()) break;
        inv::takeOutputToCursor(ctx, outputSlot()); // its return value is unreliable: judge by the grid
        if (gridTotal(ctx) >= before) break;
        ++crafts;
    }
    bool onCursor = inv::stackAt(ctx.mgr, cursor) != nullptr;
    if (onCursor) inv::drop(ctx, cursor, false);
    bool stillHeld = inv::stackAt(ctx.mgr, cursor) != nullptr;
    if (auto const* held = inv::stackAt(ctx.mgr, cursor)) inv::dropAmount(ctx, cursor, held->mCount);
    bool ok = crafts > 0 && inv::cursorEmpty(ctx.mgr);
    static int logs = 0;
    if (!ok || logs < 3) {
        ++logs;
        ItemScrollerMod::getInstance().getSelf().getLogger().info(
            "massCraft: throw via cursor - {} crafts stacked, on cursor {}, held after drop {}, cursor empty now {}, grid {} -> {}",
            crafts,
            onCursor,
            stillHeld,
            inv::cursorEmpty(ctx.mgr),
            start,
            gridTotal(ctx)
        );
    }
    return crafts;
}

void oneSetToInventory(Ctx& ctx) {
    if (int n = outputCount(ctx); n > 0) inv::autoPlace(ctx, outputSlot(), n);
}

void startJob(JobType type, RecipeItem const& result, Recipe const* recipe = nullptr, int wait = 0) {
    gJob        = Job{};
    gJob.type   = type;
    gJob.result = result;
    if (recipe) gJob.recipe = *recipe;
    gJob.wait = wait;
}

} // namespace

// ---------------------------------------------------------------------------
// Persistence
// ---------------------------------------------------------------------------

void onWorldJoin(std::string const& worldName) {
    gWorld = worldName;
    load();
}

void onWorldLeave() {
    save();
    cancel();
}

void save() {
    if (!gDirty || !on(opt::craftingRecipesSaveToFile)) return;
    try {
        nlohmann::json j;
        j["Selected"] = gSelected;
        auto& list    = j["Recipes"] = nlohmann::json::array();
        for (int i = 0; i < kTotal; ++i) {
            auto const& r = gRecipes[static_cast<size_t>(i)];
            if (!r.valid()) continue;
            nlohmann::json o;
            o["RecipeIndex"] = i;
            o["Length"]      = r.cells.size();
            o["Result"]      = itemToJson(r.result);
            auto& ings       = o["Ingredients"] = nlohmann::json::array();
            for (size_t s = 0; s < r.cells.size(); ++s) {
                if (r.cells[s].empty()) continue;
                auto e    = itemToJson(r.cells[s]);
                e["Slot"] = s;
                ings.push_back(std::move(e));
            }
            list.push_back(std::move(o));
        }
        std::filesystem::create_directories(configDir());
        auto tmp = recipesPath();
        tmp += ".tmp";
        {
            std::ofstream out(tmp);
            out << j.dump(2);
        }
        std::error_code ec;
        std::filesystem::rename(tmp, recipesPath(), ec);
        gDirty = false;
    } catch (...) {}
}

// ---------------------------------------------------------------------------
// Selection
// ---------------------------------------------------------------------------

bool isCraftingScreen(ContainerManagerController& mgr) {
    return inv::has(mgr, inv::kCraftGrid) && inv::has(mgr, inv::kCraftOutput);
}

int selected() { return gSelected; }
int firstVisible() { return (gSelected / kPerPage) * kPerPage; }

void select(int index) {
    if (index < 0 || index >= kTotal) return;
    if (index != gSelected) {
        gSelected = index;
        gDirty    = true;
    }
}

void scrollSelection(bool forward) {
    if (forward && gSelected < kTotal - 1) select(gSelected + 1);
    else if (!forward && gSelected > 0) select(gSelected - 1);
}

void handleSelectionKey(int vk, bool shift) {
    if (vk >= '1' && vk <= '9') {
        select(std::clamp(vk - '1', 0, 8));
        return;
    }
    int change = shift ? kPerPage : kPerPage / 2;
    switch (vk) {
    case 0x26: // VK_UP
        if (gSelected > 0) select(gSelected - 1);
        break;
    case 0x28: // VK_DOWN
        if (gSelected < kTotal - 1) select(gSelected + 1);
        break;
    case 0x25: // VK_LEFT
        if (gSelected >= change) select(gSelected - change);
        break;
    case 0x27: // VK_RIGHT
        if (gSelected < kTotal - change) select(gSelected + change);
        break;
    default:
        break;
    }
}

Recipe const& recipe(int index) { return gRecipes[static_cast<size_t>(std::clamp(index, 0, kTotal - 1))]; }

ItemStack const* displayStack(RecipeItem const& item) {
    if (item.empty()) return nullptr;
    if (item.stack) return item.stack.get();
    auto id = item.snbt.empty() ? item.key.type + "#" + std::to_string(item.key.aux) : item.snbt;
    auto it = gDisplayStacks.find(id);
    if (it == gDisplayStacks.end()) {
        std::unique_ptr<ItemStack> stack = inv::fromSnbt(item.snbt);
        if (!stack) {
            try {
                stack = std::make_unique<ItemStack>();
                stack->reinit(item.key.type, 1, item.key.aux);
                if (stack->isNull()) stack.reset();
            } catch (...) {
                stack.reset();
            }
        }
        it = gDisplayStacks.emplace(id, std::move(stack)).first;
    }
    return it->second.get();
}

// ---------------------------------------------------------------------------
// Actions
// ---------------------------------------------------------------------------

// RecipeStorage.storeCraftingRecipeToCurrentSelection(slot, gui, clearIfEmpty = true)
void storeToSelection(Ctx& ctx) {
    if (!isCraftingScreen(ctx.mgr)) return;
    auto&       r   = gRecipes[static_cast<size_t>(gSelected)];
    auto const* out = inv::stackAt(ctx.mgr, outputSlot());
    if (!out) {
        r = Recipe{};
    } else {
        r = Recipe{};
        int size = gridSize(ctx);
        for (int i = 0; i < size; ++i) {
            RecipeItem cell;
            if (auto const* s = inv::stackAt(ctx.mgr, gridSlot(i))) cell = itemOf(*s);
            r.cells.push_back(std::move(cell));
        }
        r.result = itemOf(*out);
        ItemScrollerMod::getInstance().getSelf().getLogger().info(
            "Stored recipe {} -> {} x{}",
            gSelected + 1,
            r.result.key.type,
            r.result.count
        );
    }
    gDirty = true;
    save();
}

// InventoryUtils.handleRecipeClick
void clickRecipe(Ctx& ctx, int id, int button, bool shift, bool dropHeld) {
    if (!isCraftingScreen(ctx.mgr) || id < 0 || id >= kTotal) return;
    if (button == 3) { // pick block: clearFirstCraftingGridOfAllItems
        clearGrid(ctx, nullptr, false);
        return;
    }
    bool changed = gSelected != id;
    select(id);
    auto const& r = gRecipes[static_cast<size_t>(id)];
    if (changed) {
        clearGrid(ctx, &r, false);
    } else {
        tryMoveItemsToGrid(ctx, r, shift);
    }
    if (button == 2 && r.valid()) {
        startJob(JobType::DelayedCraft, r.result, &r, 1);
        if (dropHeld) {
            gJob.delayed = shift ? (on(opt::carpetCtrlQCraftingEnabledOnServer) ? Delayed::DropAllCarpet : Delayed::DropAll)
                                 : Delayed::DropOne;
        } else {
            gJob.delayed = shift ? Delayed::ShiftClick : Delayed::OneSet;
        }
    }
}

// InventoryUtils.tryMoveItemsCrafting
void scrollOverOutput(Ctx& ctx, bool moveToOther, bool modStack, bool modEverything) {
    if (!isCraftingScreen(ctx.mgr)) return;
    auto const& r   = gRecipes[static_cast<size_t>(gSelected)];
    auto const* out = inv::stackAt(ctx.mgr, outputSlot());
    if (moveToOther) {
        if (out) {
            if (!r.valid() || !inv::matches(*out, r.result.key)) return;
            if (modEverything) startJob(JobType::CraftAsMany, r.result, &r);
            else if (modStack) startJob(JobType::ShiftClickOutput, r.result);
            else oneSetToInventory(ctx);
        } else {
            clearGrid(ctx, nullptr, false);
        }
    } else if (r.valid()) {
        tryMoveItemsToGrid(ctx, r, modStack);
    }
}

// InventoryUtils.rightClickCraftOneStack
void rightClickCraftOneStack(Ctx& ctx) {
    if (!isCraftingScreen(ctx.mgr)) return;
    auto const* out = inv::stackAt(ctx.mgr, outputSlot());
    if (!out) return;
    startJob(JobType::RightClickStack, {inv::keyOf(*out), out->mCount, inv::displayName(*out)});
}

// craftEverythingPossibleWithCurrentRecipe
void craftEverything(Ctx& ctx) {
    if (!isCraftingScreen(ctx.mgr)) return;
    auto const& r = gRecipes[static_cast<size_t>(gSelected)];
    if (!r.valid()) return;
    clearGrid(ctx, &r, false);
    tryMoveItemsToGrid(ctx, r, true);
    startJob(JobType::CraftAsMany, r.result, &r, 1);
}

void startMassCraft(Ctx& ctx) {
    if (!isCraftingScreen(ctx.mgr) || gJob.type == JobType::MassCraft) return;
    auto const& r = gRecipes[static_cast<size_t>(gSelected)];
    if (!r.valid()) {
        ItemScrollerMod::getInstance().getSelf().getLogger().info("massCraft: selected recipe {} is empty", gSelected + 1);
        return;
    }
    startJob(JobType::MassCraft, r.result, &r);
    ItemScrollerMod::getInstance().getSelf().getLogger().info("massCraft: start with recipe {} ({})", gSelected + 1, r.result.key.type);
}

// moveAllCraftingResultsToOtherInventory
void moveCraftResults(Ctx& ctx) {
    auto const& r = gRecipes[static_cast<size_t>(gSelected)];
    if (!r.valid()) return;
    for (auto const& c : inv::playerCollections(ctx.mgr)) {
        int size = ctx.mgr.getContainerSize(c);
        for (int i = 0; i < size; ++i) {
            if (auto const* s = inv::stackAt(ctx.mgr, {c, i}); s && inv::matches(*s, r.result.key)) {
                inv::autoPlace(ctx, {c, i}, s->mCount);
            }
        }
    }
}

// throwAllCraftingResultsToGround
void throwCraftResults(Ctx& ctx) {
    auto const& r = gRecipes[static_cast<size_t>(gSelected)];
    if (r.valid()) dropMatchingInPlayerInventory(ctx, r.result.key);
}

bool busy() { return gJob.type != JobType::None; }
void cancel() { gJob = Job{}; }

int tick(Ctx& ctx, int budget) {
    if (gJob.type == JobType::None) return 0;
    if (!isCraftingScreen(ctx.mgr)) {
        cancel();
        return 0;
    }
    if (gJob.type == JobType::MassCraft) {
        auto hk = hotkeys();
        // Starting needs the exact combo; keeping it going only needs its keys still
        // held, so a key pressed in between (or reported for a moment) does not stop it.
        // Some global shortcuts swallow the letter key while it is held (Windows then
        // reports Ctrl+Alt+C as Ctrl+Alt only). The run therefore continues while
        // the combo's modifier keys stay held; releasing them stops it.
        auto const& combo = hk.combo(opt::massCraft);
        bool        held  = hotkey::active(combo, true);
        if (!held) {
            bool anyModifier = false, modifiersHeld = true;
            for (int k : combo.keys) {
                bool mod = k == VK_LCONTROL || k == VK_RCONTROL || k == VK_LMENU || k == VK_RMENU || k == VK_LSHIFT || k == VK_RSHIFT
                        || k == VK_CONTROL || k == VK_MENU || k == VK_SHIFT;
                if (!mod) continue;
                anyModifier = true;
                if (!hotkey::keyHeld(k)) modifiersHeld = false;
            }
            held = anyModifier && modifiersHeld;
        }
        if (!held) {
            std::string heldNow;
            for (int vk : hotkey::heldKeys()) heldNow += hotkey::keyName(vk) + " ";
            ItemScrollerMod::getInstance().getSelf().getLogger().info("massCraft: key released, stop (held: {})", heldNow);
            cancel();
            return 0;
        }
    }
    if (gJob.wait > 0) {
        --gJob.wait;
        return 0;
    }
    int used = 0;
    switch (gJob.type) {
    case JobType::DelayedCraft: {
        if (!outputMatches(ctx, gJob.result)) break;
        switch (gJob.delayed) {
        case Delayed::OneSet:
            oneSetToInventory(ctx);
            break;
        case Delayed::ShiftClick:
            startJob(JobType::ShiftClickOutput, gJob.result);
            return 1;
        case Delayed::DropOne:
            dropOutput(ctx, true);
            break;
        case Delayed::DropAllCarpet:
            dropOutput(ctx, false);
            break;
        case Delayed::DropAll:
            startJob(JobType::DropOutputUntilEmpty, gJob.result);
            return 1;
        case Delayed::None:
            break;
        }
        cancel();
        return 1;
    }
    case JobType::DropOutputUntilEmpty: // dropStacksUntilEmpty (max 64)
        if (outputCount(ctx) == 0 || ++gJob.iterations > 64) {
            cancel();
            return 0;
        }
        if (!dropOutput(ctx, false)) {
            cancel();
            return 0;
        }
        gJob.wait = 1;
        return 1;
    case JobType::ShiftClickOutput: { // vanilla shift-click on the output
        if (outputMatches(ctx, gJob.result)) inv::quickMoveOutput(ctx, outputSlot());
        cancel();
        return 1;
    }
    case JobType::CraftAsMany: { // craftAsManyItemsAsPossible (failsafe 1024)
        if (++gJob.iterations > 1024) {
            cancel();
            return 0;
        }
        auto const* out = inv::stackAt(ctx.mgr, outputSlot());
        if (out && inv::matches(*out, gJob.result.key)) {
            int before = inv::countMatching(ctx.mgr, inv::playerCollections(ctx.mgr), gJob.result.key);
            if (gJob.lastCount >= 0 && before == gJob.lastCount) { // shift-click did nothing: inventory full
                cancel();
                return 0;
            }
            gJob.lastCount = before;
            inv::quickMoveOutput(ctx, outputSlot());
            gJob.refilled = false;
            gJob.wait     = 1;
            return 1;
        }
        if (gJob.refilled) { // refilled last time and still nothing to craft
            cancel();
            return 0;
        }
        tryMoveItemsToGrid(ctx, gJob.recipe, true);
        gJob.refilled = true;
        gJob.wait     = 1;
        return 1;
    }
    case JobType::RightClickStack: {
        // rightClickCraftOneStack: craft into the cursor until it holds a full stack
        auto const& cursorData = ContainerScreenController::mCursorSlotData();
        Slot        cursor{cursorData.mCollectionName.get(), cursorData.mCollectionIndex};
        if (!cursor.valid()) cursor = {"cursor_items", 0};
        auto const* held = inv::stackAt(ctx.mgr, cursor);
        auto const* out  = inv::stackAt(ctx.mgr, outputSlot());
        int         now  = held ? held->mCount : 0;
        if (gJob.lastCount >= 0 && (now == 0 || now <= gJob.lastCount)) {
            cancel();
            return 0;
        }
        if (held && (now >= held->getMaxStackSize() || !inv::matches(*held, gJob.result.key))) {
            cancel();
            return 0;
        }
        if (!out || !inv::matches(*out, gJob.result.key) || ++gJob.iterations > 64) {
            cancel();
            return 0;
        }
        gJob.lastCount = now;
        if (!inv::takeOutputToCursor(ctx, outputSlot())) {
            cancel();
            return 0;
        }
        gJob.wait = 1;
        return 1;
    }
    case JobType::MassCraft: {
        // Runs every frame. Refilling the grid and throwing finished results
        // happen at once; only crafting is paced by massCraftInterval (game ticks,
        // 50 ms each; 0 = every frame).
        auto const& r = gJob.recipe;
        // Wait until the server answered everything sent for the last step: acting
        // on unconfirmed predictions gets later requests refused (stuck refills).
        // Exception: right after a refill the result slot only follows the grid on
        // a later frame; crafting then (before the requests leave with the tick)
        // puts refill and craft into the same packet instead of a round trip apart.
        bool followUp = gJob.followUp > 0;
        if (followUp) --gJob.followUp;
        if (!followUp && !netsync::settled(gJob.actionAt)) return 1;
        auto players       = inv::playerCollections(ctx.mgr);
        int  resultsBefore = inv::countMatching(ctx.mgr, players, r.result.key);
        throwCraftResults(ctx); // throwAllCraftingResultsToGround
        if (inv::countMatching(ctx.mgr, players, r.result.key) != resultsBefore) gJob.actionAt = netsync::nowMs();
        auto now = std::chrono::steady_clock::now();
        if (now < gJob.nextRun && !followUp) return used;
        if (followUp && gridMatchesRecipe(ctx, r) && !outputMatches(ctx, r.result)) return 1; // result not there yet

        // One step per server round trip, made as large as possible: refill the
        // grid, craft until it is used up, refill again ... all predicted on the
        // client within this frame, so everything goes to the server in one go.
        // Everything predicted in one frame leaves in a single ItemStackRequestPacket,
        // and the server disconnects the player when one packet carries too many
        // requests (seen with 25 crafts + refills of a 3x3 recipe). Keep each step
        // small; the rest follows after the server's answer (a round trip later).
        // How much one craft costs is measured from what the previous step sent.
        if (gJob.stepStartRequests >= 0 && gJob.stepCrafted > 0) {
            long long used = netsync::sentRequests() - gJob.stepStartRequests;
            if (used > 0) {
                double per            = static_cast<double>(used) / gJob.stepCrafted;
                double& c = gJob.costPerCraft[gJob.stepDropped ? 1 : 0];
                c         = std::max(c * 0.5 + per * 0.5, per); // round up quickly, down slowly
            }
        }
        // Measured on 1.26.60: 97 requests in one packet pass, 167 get the player
        // disconnected; and throwing 25 crafts from one packet got disconnected
        // while 9 passed. Both limits apply whatever the setting says.
        constexpr int kSafeRequestsPerPacket = 100; // packets of up to 99 passed; 167 (with 67 single throws) disconnected
        int const     kMaxThrowsPerStep      = std::max(1, num(opt::massCraftThrowLimit));
        int budget  = std::clamp(num(opt::massCraftRequestBudget), 4, kSafeRequestsPerPacket);
        int throws  = 0;
        // A refill + craft round costs about one request per grid slot plus the
        // craft: as many rounds go into one packet as the budget allows.
        int const kMaxRefillsPerStep = std::max(1, budget / 12);
        int refillCost = (!gridMatchesRecipe(ctx, r) || !outputMatches(ctx, r.result)) ? 9 : 0;
        gJob.requestsPerCraft = gJob.costPerCraft[gJob.stepDropped ? 1 : 0]; // the mode usually stays
        int fit     = static_cast<int>((budget - refillCost) / std::max(1.0, gJob.requestsPerCraft));
        int  crafted = 0;
        int  lim     = std::clamp(fit, 1, std::max(1, num(opt::massCraftIterations)));
        int  refills = followUp ? kMaxRefillsPerStep : 0; // a follow-up only crafts; the next refill waits for the server
        bool dropped = false, refilled = false;
        for (int round = 0; round < 16 && crafted < lim && throws < kMaxThrowsPerStep; ++round) {
            if (!gridMatchesRecipe(ctx, r) || !outputMatches(ctx, r.result)) {
                if (refills++ >= kMaxRefillsPerStep) break;
                bool grid = gridMatchesRecipe(ctx, r), output = outputMatches(ctx, r.result);
                throwAllNonRecipeItems(ctx, r);
                tryMoveItemsToGrid(ctx, r, true);
                refilled = true;
                if (++gJob.refills % 40 == 1) {
                    ItemScrollerMod::getInstance().getSelf().getLogger().info(
                        "massCraft: refilling the grid (grid matches {}, output matches {}, grid items {}, refills {})",
                        grid,
                        output,
                        gridTotal(ctx),
                        gJob.refills
                    );
                }
                // the result slot follows the grid on the client; if it has not yet,
                // the next step crafts
                if (!gridMatchesRecipe(ctx, r) || !outputMatches(ctx, r.result)) {
                    if (gridMatchesRecipe(ctx, r)) gJob.followUp = 6;
                    break;
                }
            }
            int roundCrafted = 0;
            while (crafted < lim && throws < kMaxThrowsPerStep && gridMatchesRecipe(ctx, r) && outputMatches(ctx, r.result)) {
                if (!on(opt::massCraftSwapsOnly) && dropOutput(ctx, false)) { // dropStacksWhileHasItem
                    ++throws;
                    dropped = true;
                    ++crafted;
                    ++roundCrafted;
                    continue;
                }
                int before = gridTotal(ctx);
                if (int n = on(opt::massCraftSwapsOnly) ? 0 : throwViaCursor(ctx, r, std::min(lim - crafted, kMaxThrowsPerStep - throws));
                    n > 0) { // no room left: throw it (Java)
                    throws       += n;
                    dropped       = true;
                    crafted      += n;
                    roundCrafted += n;
                    continue;
                }
                inv::quickMoveOutput(ctx, outputSlot()); // shift-click: as many as the inventory takes
                if (gridTotal(ctx) >= before) break;      // nothing was crafted (inventory full)
                ++crafted;
                ++roundCrafted;
            }
            if (roundCrafted == 0) break; // out of ingredients or of room
        }
        gJob.nextRun           = now + std::chrono::milliseconds(50 * num(opt::massCraftInterval));
        gJob.stepStartRequests = netsync::sentRequests() ; // this step's requests leave with the next tick
        gJob.stepCrafted       = crafted;
        gJob.stepDropped       = dropped;
        if (refilled) gJob.actionAt = netsync::nowMs();
        if (crafted > 0) gJob.actionAt = netsync::nowMs();
        // log the first runs, then whenever the outcome changes (e.g. it stops crafting)
        bool changed = crafted != gJob.lastCrafted || dropped != gJob.lastDropped;
        if (gJob.logs < 6 || changed) {
            ++gJob.logs;
            ItemScrollerMod::getInstance().getSelf().getLogger().info(
                "massCraft: {} crafts of {} ({}{}) - {} refills, limit {} ({:.1f} requests/craft, budget {}), output {}, cursor empty {}, room for result {}",
                crafted,
                r.result.key.type,
                dropped ? "thrown" : "shift-clicked",
                followUp ? ", same packet as refill" : "",
                refills,
                lim,
                gJob.requestsPerCraft,
                budget,
                outputCount(ctx),
                inv::cursorEmpty(ctx.mgr),
                inv::roomFor(ctx.mgr, inv::playerCollections(ctx.mgr), r.result.key, 64)
            );
        }
        gJob.lastCrafted = crafted;
        gJob.lastDropped = dropped;
        return std::max(1, crafted);
    }
    case JobType::None:
        break;
    }
    cancel();
    return used;
}

} // namespace item_scroller::crafting
