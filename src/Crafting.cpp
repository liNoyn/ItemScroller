// Crafting features, following fi.dy.masa.itemscroller (pre-rewrite 1.20.x):
// RecipeStorage / RecipePattern / InventoryUtils crafting helpers.

#include "Crafting.h"
#include "ItemRequest.h"
#include "NetSync.h"

#include <Windows.h>

#include "Config.h"
#include "Hotkey.h"
#include "mod/ItemScrollerMod.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <functional>
#include <fstream>
#include <memory>
#include <unordered_map>
#include <utility>

#include "nlohmann/json.hpp"

#include "mc/client/gui/screens/controllers/ContainerScreenController.h"
#include "mc/world/containers/managers/controllers/ContainerManagerController.h"
#include "ll/api/service/TargetedBedrock.h"
#include "mc/client/game/ClientInstance.h"
#include "mc/client/player/LocalPlayer.h"
#include "mc/world/item/ItemInstance.h"
#include "mc/world/item/ItemStack.h"
#include "mc/world/item/crafting/Recipe.h"
#include "mc/world/item/crafting/RecipeIngredient.h"
#include "mc/world/item/crafting/Recipes.h"
#include "mc/world/level/Level.h"

namespace item_scroller::crafting {

namespace {

std::array<Recipe, kTotal> gRecipes;
int                        gSelected = 0;
::Recipe const*            gBook     = nullptr; // the game's recipe behind the one in use, see resolved()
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
    long long  stepIssued        = 0;   // moves asked for by the last step
    double     issueFactor       = 1.2; // requests really sent per move (a move onto two slots is two)
    int        followUp          = 0;   // frames left to craft right after a refill
    double     requestsPerCraft  = 3.0; // measured, for the mode of the coming step
    double     costPerCraft[2]   = {3.0, 1.5}; // [shift-clicked, thrown]: crafts thrown are stacked on the cursor
    bool       stepDropped       = false;
    bool       lastDropped = false;
    // crafting the recipe book's way
    bool                  book      = true; // still possible for this job
    ::Recipe const*       bookEntry = nullptr;
    std::shared_ptr<bool> bookWait;         // true until the server answered
    int                   bookLogs  = 0;
    std::shared_ptr<int>  bookStale; // packets in a row refused because a slot had changed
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
    i.key   = inv::keyOf(s, ItemKey::Data::PlainOrSame);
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
    i.key.data = ItemKey::Data::PlainOrSame; // its hash: ready()
    i.hashed   = false;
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

// The recipe with the data of its items known. Recipes read from the file only
// have it as text, which needs the item registry (there on the UI thread).
Recipe const& ready(int index) {
    auto& r = gRecipes[static_cast<size_t>(index)];
    auto  hash = [](RecipeItem& i) {
        if (i.hashed || i.empty()) return;
        i.hashed = true;
        if (auto const* stack = displayStack(i)) i.key.dataHash = inv::dataHash(*stack);
    };
    for (auto& c : r.cells) hash(c);
    hash(r.result);
    return r;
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

// ---------------------------------------------------------------------------
// Which item goes into which cell. A cell takes its stored item and, where the
// game's recipe allows it, others (any planks for a piston). The stored items
// are used first; a cell whose item has run out changes to another one.
// ---------------------------------------------------------------------------

// Can this go into the cell instead of the stored item? Only items without data
// of their own (no enchanted or renamed ones), and never the result itself.
bool substitutes(Recipe const& r, size_t cell, ItemStackBase const& s) {
    if (cell >= r.wants.size() || !r.wants[cell] || !gBook || !inv::plain(s)) return false;
    if (s.getTypeName() == r.result.key.type) return false;
    return gBook->itemValidForRecipe(*r.wants[cell], static_cast<ItemStack const&>(s), nullptr);
}

bool fitsCell(Recipe const& r, size_t cell, ItemStackBase const& s) {
    return inv::matches(s, r.cells[cell].key) || (!r.cells[cell].empty() && substitutes(r, cell, s));
}

struct Kind {
    ItemKey              key;
    ItemStackBase const* sample = nullptr; // valid until something is moved
    int                  count  = 0;
    int                  used   = 0; // cells it goes into
};

struct Plan {
    std::vector<Kind> kinds;
    std::vector<int>  cells; // the kind of each cell, -1 = empty cell

    explicit Plan(Recipe const& r) {
        for (auto const& c : r.cells) {
            if (!c.empty() && find(c.key) < 0) kinds.push_back({c.key});
        }
    }
    int find(ItemKey const& key) const {
        for (size_t k = 0; k < kinds.size(); ++k) {
            if (kinds[k].key == key) return static_cast<int>(k);
        }
        return -1;
    }
    int find(ItemStackBase const& s) const {
        for (size_t k = 0; k < kinds.size(); ++k) {
            if (inv::matches(s, kinds[k].key)) return static_cast<int>(k);
        }
        return -1;
    }
    void add(Recipe const& r, ItemStackBase const& s, int count) {
        int k = find(s);
        if (k < 0) {
            bool wanted = false;
            for (size_t i = 0; i < r.wants.size() && !wanted; ++i) wanted = substitutes(r, i, s);
            if (!wanted) return;
            k = static_cast<int>(kinds.size());
            kinds.push_back({inv::keyOf(s, ItemKey::Data::PlainOrSame)});
        }
        kinds[static_cast<size_t>(k)].sample = &s;
        kinds[static_cast<size_t>(k)].count += count;
    }
    // `held`: what a cell has already (-1 = nothing); it stays.
    void assign(Recipe const& r, std::vector<int> const& held = {}) {
        cells.assign(r.cells.size(), -1);
        for (size_t i = 0; i < cells.size(); ++i) {
            if (r.cells[i].empty()) continue;
            cells[i] = i < held.size() && held[i] >= 0 ? held[i] : find(r.cells[i].key);
            ++kinds[static_cast<size_t>(cells[i])].used;
        }
        if (r.wants.empty()) return;
        struct Open {
            size_t           cell;
            std::vector<int> options;
        };
        std::vector<Open> open;
        for (size_t i = 0; i < cells.size(); ++i) {
            if (cells[i] < 0 || (i < held.size() && held[i] >= 0)) continue;
            auto const& own = kinds[static_cast<size_t>(cells[i])];
            if (own.count >= own.used) continue;
            Open o{i, {cells[i]}};
            for (size_t k = 0; k < kinds.size(); ++k) {
                if (static_cast<int>(k) != cells[i] && kinds[k].sample && substitutes(r, i, *kinds[k].sample)) o.options.push_back(static_cast<int>(k));
            }
            if (o.options.size() > 1) open.push_back(std::move(o));
        }
        for (auto const& o : open) --kinds[static_cast<size_t>(cells[o.cell])].used;
        std::stable_sort(open.begin(), open.end(), [](Open const& a, Open const& b) { return a.options.size() < b.options.size(); });
        for (auto const& o : open) { // the item that leaves the most for each cell
            int    best  = -1;
            double score = -1;
            for (int k : o.options) {
                auto const& kind = kinds[static_cast<size_t>(k)];
                double      s    = static_cast<double>(kind.count) / (kind.used + 1);
                if (s > score) best = k, score = s;
            }
            cells[o.cell] = best;
            ++kinds[static_cast<size_t>(best)].used;
        }
    }
};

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
        if (nonMatchingOnly && recipe && fitsCell(*recipe, static_cast<size_t>(i), *s)) continue;
        clearSlot(ctx, gridSlot(i));
    }
}

// tryMoveItemsToCraftingGridSlots
bool tryMoveItemsToGrid(Ctx& ctx, Recipe const& recipe, bool fillStacks) {
    int size = gridSize(ctx);
    if (!recipe.valid() || static_cast<int>(recipe.cells.size()) > size) return false;
    clearGrid(ctx, &recipe, true);

    // ItemType.getSlotsPerItem: what there is, in the inventory and in the grid
    auto             players = inv::playerCollections(ctx.mgr);
    Plan             plan(recipe);
    std::vector<int> held(recipe.cells.size(), -1);
    for (size_t i = 0; i < recipe.cells.size(); ++i) {
        auto const* s = recipe.cells[i].empty() ? nullptr : inv::stackAt(ctx.mgr, gridSlot(static_cast<int>(i)));
        if (!s || !fitsCell(recipe, i, *s)) continue;
        plan.add(recipe, *s, s->mCount);
        held[i] = plan.find(*s);
    }
    for (auto const& c : players) {
        for (int i = 0, n = ctx.mgr.getContainerSize(c); i < n; ++i) {
            if (auto const* s = inv::stackAt(ctx.mgr, {c, i})) plan.add(recipe, *s, s->mCount);
        }
    }
    plan.assign(recipe, held);

    // fillCraftingGrid: split the available items evenly over the target slots;
    // moveOneRecipeItemIntoCraftingGrid: one more item into each target slot
    std::vector<int> per;
    for (auto const& k : plan.kinds) per.push_back(k.sample && k.used ? std::min<int>(k.sample->getMaxStackSize(), k.count / k.used) : 0);
    for (size_t i = 0; i < plan.cells.size(); ++i) {
        if (plan.cells[i] < 0) continue;
        auto k    = static_cast<size_t>(plan.cells[i]);
        auto slot = gridSlot(static_cast<int>(i));
        int  need = fillStacks ? per[k] - inv::countOf(ctx.mgr, slot) : 1;
        if (need > 0) inv::pullInto(ctx, slot, plan.kinds[k].key, need, players, fillStacks ? 64 : 1, true);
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
        if (!s || fitsCell(recipe, static_cast<size_t>(i), *s)) continue;
        auto key = inv::keyOf(*s, ItemKey::Data::Same);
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
        if (want ? (!s || !fitsCell(r, static_cast<size_t>(i), *s)) : s != nullptr) return false;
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

// Bedrock refuses dropping from the result slot, so the result is taken onto the
// cursor and thrown from there - what Java's massCraft does by throwing the
// result directly. That saves the round trip over the inventory and needs no room
// there, but takes a request per craft, where a shift-click makes up to 64 crafts:
// with `bulk` (a lot left to craft) it is only used when the inventory is full.
// Several crafts are stacked on the cursor first and thrown as one stack: one
// drop per stack instead of one per craft. Returns the crafts made.
int throwViaCursor(Ctx& ctx, Recipe const& r, int maxCrafts, bool bulk) {
    auto const* out = inv::stackAt(ctx.mgr, outputSlot());
    if (!out || !inv::cursorEmpty(ctx.mgr) || maxCrafts <= 0) return 0;
    if (bulk && inv::roomFor(ctx.mgr, inv::playerCollections(ctx.mgr), r.result.key, out->getMaxStackSize()) >= out->mCount) return 0;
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

// How often the recipe can still be crafted from the inventory and the grid.
int craftsLeft(Ctx& ctx, Recipe const& r) {
    Plan plan(r);
    auto add = [&](std::string const& collection) {
        for (int i = 0, n = ctx.mgr.getContainerSize(collection); i < n; ++i) {
            if (auto const* s = inv::stackAt(ctx.mgr, {collection, i})) plan.add(r, *s, s->mCount);
        }
    };
    add(inv::kCraftGrid);
    for (auto const& c : inv::playerCollections(ctx.mgr)) add(c);
    plan.assign(r);
    int left = -1;
    for (auto const& k : plan.kinds) {
        if (k.used) left = left < 0 ? k.count / k.used : std::min(left, k.count / k.used);
    }
    return std::max(0, left);
}

void oneSetToInventory(Ctx& ctx) {
    if (int n = outputCount(ctx); n > 0) inv::autoPlace(ctx, outputSlot(), n);
}

// ---------------------------------------------------------------------------
// Mass craft the recipe book's way: one request crafts a whole stack of results
// from the ingredients in the inventory, without filling the grid.
// ---------------------------------------------------------------------------

int           gBookRefused = 0;  // in a row by the server of this world
constexpr int kBookTries   = 3;  // then the grid is used
constexpr int kStaleTries  = 40; // slots that changed meanwhile: then the grid, until the key is pressed again

// The game's recipe behind a stored one: the same result from the same grid.
// `wants` gets the ingredient of each cell.
::Recipe const* findBookEntry(::Recipes const& all, Recipe const& r, std::vector<RecipeIngredient const*>& wants) {
    int const side = r.cells.size() == 4 ? 2 : 3;
    std::vector<ItemStack const*> grid(static_cast<size_t>(side * side), nullptr);
    int x0 = side, y0 = side, x1 = -1, y1 = -1, filled = 0;
    for (int i = 0; i < std::min(side * side, static_cast<int>(r.cells.size())); ++i) {
        auto const& cell = r.cells[static_cast<size_t>(i)];
        if (cell.empty()) continue;
        grid[static_cast<size_t>(i)] = displayStack(cell);
        if (!grid[static_cast<size_t>(i)]) return nullptr;
        x0 = std::min(x0, i % side), x1 = std::max(x1, i % side);
        y0 = std::min(y0, i / side), y1 = std::max(y1, i / side);
        ++filled;
    }
    if (!filled) return nullptr;
    int const w = x1 - x0 + 1, h = y1 - y0 + 1;

    for (auto const& [id, recipe] : all.mRecipesByNetId.get()) {
        if (!recipe || recipe->isMultiRecipe() || recipe->mTag->getString() != "crafting_table") continue;
        wants.assign(r.cells.size(), nullptr);
        auto const& results = recipe->getResultItems();
        if (results.size() != 1 || !inv::matches(results.front(), {r.result.key.type, r.result.key.aux})
            || results.front().mCount != r.result.count)
            continue;
        auto fits = [&](RecipeIngredient const& want, ItemStack const* have) {
            if (want.isNull()) return have == nullptr;
            return have && want.mStackSize <= 1 && recipe->itemValidForRecipe(want, *have, nullptr);
        };
        if (recipe->isShapeless()) {
            std::vector<ItemStack const*> left;
            std::vector<size_t>           cellOf;
            for (size_t i = 0; i < grid.size(); ++i) {
                if (grid[i]) left.push_back(grid[i]), cellOf.push_back(i);
            }
            auto const& list = recipe->mMyIngredients.get();
            if (list.size() != left.size()) continue;
            std::function<bool(size_t)> assign = [&](size_t i) {
                if (i == list.size()) return true;
                for (size_t k = 0; k < left.size(); ++k) {
                    auto& s = left[k];
                    if (!s || !fits(list[i], s)) continue;
                    auto const* taken = std::exchange(s, nullptr);
                    wants[cellOf[k]]  = &list[i];
                    if (assign(i + 1)) return true;
                    s = taken;
                }
                return false;
            };
            if (assign(0)) return recipe;
            continue;
        }
        if (recipe->mWidth != w || recipe->mHeight != h) continue;
        for (bool mirrored : {false, true}) {
            bool ok = true;
            for (int y = 0; y < h && ok; ++y) {
                for (int x = 0; x < w && ok; ++x) {
                    auto        cell = static_cast<size_t>((y0 + y) * side + x0 + x);
                    auto const& want = recipe->getIngredient(mirrored ? w - 1 - x : x, y);
                    ok               = fits(want, grid[cell]);
                    if (ok && grid[cell]) wants[cell] = &want;
                }
            }
            if (ok) return recipe;
        }
    }
    return nullptr;
}

// The stored recipe, with what else its cells take (craftingAlternativeIngredients).
Recipe const& resolved(int index) {
    ready(index);
    auto& r = gRecipes[static_cast<size_t>(index)];
    r.wants.clear();
    gBook = nullptr;
    if (!r.valid() || !on(opt::craftingAlternativeIngredients)) return r;
    auto  client = ll::service::getClientInstance();
    auto* player = client ? client->getLocalPlayer() : nullptr;
    if (player) gBook = findBookEntry(player->getLevel().getRecipes(), r, r.wants);
    if (!gBook) r.wants.clear();
    return r;
}

// One packet of crafts. False = not possible this way, use the grid.
bool bookStep(Ctx& ctx) {
    if (!on(opt::massCraftUseRecipeBook) || gBookRefused >= kBookTries || !gJob.book) return false;
    if (gJob.bookWait && *gJob.bookWait) return true;
    auto now = std::chrono::steady_clock::now();
    if (!netsync::settled(gJob.actionAt) || now < gJob.nextRun) return true;
    auto const& r      = gJob.recipe;
    auto&       logger = ItemScrollerMod::getInstance().getSelf().getLogger();
    auto        client = ll::service::getClientInstance();
    auto*       player = client ? client->getLocalPlayer() : nullptr;
    if (!player || !inv::cursorEmpty(ctx.mgr)) return false;
    if (!gJob.bookStale) gJob.bookStale = std::make_shared<int>(0);
    if (*gJob.bookStale >= kStaleTries) {
        logger.info("massCraft: the inventory keeps changing, using the grid for now");
        return gJob.book = false;
    }
    if (!gJob.bookEntry) {
        // the containers left over (buckets, bottles) are the grid's business
        bool leftovers = std::any_of(r.cells.begin(), r.cells.end(), [](RecipeItem const& c) {
            return c.key.type.ends_with("_bucket") || c.key.type == "minecraft:honey_bottle";
        });
        std::vector<RecipeIngredient const*> wants;
        gJob.bookEntry = leftovers ? nullptr : findBookEntry(player->getLevel().getRecipes(), r, wants);
        if (!gJob.bookEntry) {
            logger.info("massCraft: {} is not a recipe book recipe, using the grid", r.result.key.type);
            return gJob.book = false;
        }
        logger.info("massCraft: recipe book entry {}", gJob.bookEntry->mRecipeId.get());
    }

    auto batch = std::make_shared<request::Batch>();
    batch->loadPlayer(*player);
    // throwAllCraftingResultsToGround: also the ones picked up again since
    // (one request each, so that one that changed does not hold up the others)
    for (int i = 0; i < 36 && batch->actions() < 8; ++i) {
        auto const* c = batch->at(request::player(i));
        if (!c || !c->stack || !inv::matches(*c->stack, r.result.key)) continue;
        batch->begin();
        batch->drop(request::player(i), c->count);
    }
    // Items picked up are added to stacks that are not full, and a request that
    // names such a slot is then refused. Crafts from full stacks go first, in
    // requests of their own.
    std::array<bool, 36> steady{};
    for (int i = 0; i < 36; ++i) {
        auto const* c = batch->at(request::player(i));
        steady[static_cast<size_t>(i)] = c && c->count >= c->max;
    }
    // Results go over the cursor: a full inventory has no slot for them.
    // A third of the grid way's budget: every request here is a craft of a whole
    // stack that is also thrown.
    int const     requestsPerPacket = std::max(1, num(opt::massCraftRequestBudget) / 3);
    int const     perRequest = std::clamp(static_cast<int>(gJob.bookEntry->getResultItems().front().getMaxStackSize()) / std::max(1, r.result.count), 1, 255);
    int           crafted    = 0;
    while (batch->requests() < requestsPerPacket) {
        // every request names the items it uses: one kind per cell
        Plan plan(r);
        for (int i = 0; i < 36; ++i) {
            if (auto const* c = batch->at(request::player(i)); c && c->stack) plan.add(r, *c->stack, c->count);
        }
        plan.assign(r);
        int              crafts = perRequest;
        std::vector<int> want;
        for (auto const& k : plan.kinds) {
            if (k.used) crafts = std::min(crafts, k.count / k.used);
        }
        if (crafts <= 0) break;
        std::vector<int> full(plan.kinds.size(), 0);
        for (int i = 0; i < 36; ++i) {
            auto const* c = batch->at(request::player(i));
            int const   k = steady[static_cast<size_t>(i)] && c && c->stack ? plan.find(*c->stack) : -1;
            if (k >= 0) full[static_cast<size_t>(k)] += c->count;
        }
        int fromFull = crafts;
        for (size_t k = 0; k < full.size(); ++k) {
            if (plan.kinds[k].used) fromFull = std::min(fromFull, full[k] / plan.kinds[k].used);
        }
        if (fromFull > 0) crafts = fromFull;
        for (auto const& k : plan.kinds) want.push_back(k.used * crafts);
        std::vector<std::pair<std::string, int>> cells;
        for (int k : plan.cells) {
            if (k >= 0) cells.emplace_back(plan.kinds[static_cast<size_t>(k)].key.type, plan.kinds[static_cast<size_t>(k)].key.aux);
        }
        std::vector<std::pair<request::Loc, int>> consume;
        for (bool wantSteady : {true, false}) {
            for (int i = 0; i < 36; ++i) {
                if (steady[static_cast<size_t>(i)] != wantSteady) continue;
                auto const* c = batch->at(request::player(i));
                int const   k = c && c->stack ? plan.find(*c->stack) : -1;
                if (k < 0 || want[static_cast<size_t>(k)] <= 0) continue;
                int take = std::min(want[static_cast<size_t>(k)], c->count);
                consume.emplace_back(request::player(i), take);
                want[static_cast<size_t>(k)] -= take;
            }
        }
        batch->begin();
        if (!batch->craft(*gJob.bookEntry, crafts, cells, consume) || !batch->place(request::created(), request::cursor(), crafts * r.result.count)
            || !batch->drop(request::cursor(), crafts * r.result.count)) {
            logger.info("massCraft: could not build a recipe book request, using the grid");
            return gJob.book = false;
        }
        crafted += crafts;
    }
    if (batch->actions() == 0) { // out of ingredients
        gJob.nextRun = now + std::chrono::milliseconds(100);
        return true;
    }
    int requests = batch->requests(), actions = batch->actions();
    gJob.bookWait = std::make_shared<bool>(true);
    gJob.nextRun  = now + std::chrono::milliseconds(50 * num(opt::massCraftInterval));
    bool log      = gJob.bookLogs++ < 6;
    bool fewLogs  = gJob.bookLogs <= 12;
    bool sent     = batch->send([wait = gJob.bookWait, stale = gJob.bookStale, crafted, requests, actions, log, fewLogs](request::Result const& result) {
        *wait = false;
        if (log || (!result.ok && (result.code != request::kStaleSlot || fewLogs))) {
            ItemScrollerMod::getInstance().getSelf().getLogger().info(
                "massCraft: recipe book - {} crafts in {} requests, {} actions: {} ({} ms)",
                crafted, requests, actions,
                result.ok ? "done" : std::to_string(result.refused) + " refused, code " + std::to_string(result.code), result.ms
            );
        }
        if (result.ok || (result.refused > 0 && result.refused < requests)) gBookRefused = *stale = 0;
        else if (result.code == request::kStaleSlot) ++*stale; // just try again
        else ++gBookRefused;
    });
    if (!sent) return gJob.book = false;
    return true;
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
    gWorld       = worldName;
    gBookRefused = 0;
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
    auto const& r = resolved(id);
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
    auto const& r   = resolved(gSelected);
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
    auto const& r = resolved(gSelected);
    if (!r.valid()) return;
    clearGrid(ctx, &r, false);
    tryMoveItemsToGrid(ctx, r, true);
    startJob(JobType::CraftAsMany, r.result, &r, 1);
}

void startMassCraft(Ctx& ctx) {
    if (!isCraftingScreen(ctx.mgr) || gJob.type == JobType::MassCraft) return;
    auto const& r = resolved(gSelected);
    if (!r.valid()) {
        ItemScrollerMod::getInstance().getSelf().getLogger().info("massCraft: selected recipe {} is empty", gSelected + 1);
        return;
    }
    startJob(JobType::MassCraft, r.result, &r);
    ItemScrollerMod::getInstance().getSelf().getLogger().info("massCraft: start with recipe {} ({})", gSelected + 1, r.result.key.type);
}

// moveAllCraftingResultsToOtherInventory
void moveCraftResults(Ctx& ctx) {
    auto const& r = ready(gSelected);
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
    auto const& r = ready(gSelected);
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
        if (bookStep(ctx)) return 1;
        bool followUp = gJob.followUp > 0;
        if (followUp) --gJob.followUp;
        if (!followUp && !netsync::settled(gJob.actionAt)) return 1;
        auto players       = inv::playerCollections(ctx.mgr);
        int  resultsBefore = inv::countMatching(ctx.mgr, players, r.result.key);
        long long const issuedAtStart = inv::issued(); // everything until the end of this step is one packet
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
            if (used > 0 && gJob.stepIssued > 0) {
                double sent       = static_cast<double>(used) / static_cast<double>(gJob.stepIssued);
                gJob.issueFactor = std::max({1.2, sent * 1.1, gJob.issueFactor * 0.9});
            }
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
        // counted as well: small crafts and refills cost more than was measured before,
        // and a refill of the whole grid still has to fit
        auto packetFull = [&](int next) { return static_cast<double>(inv::issued() - issuedAtStart + next) * gJob.issueFactor > budget; };
        // A refill + craft round costs about one request per grid slot plus the
        // craft: as many rounds go into one packet as the budget allows.
        int const kMaxRefillsPerStep = std::max(1, budget / 12);
        int refillCost = (!gridMatchesRecipe(ctx, r) || !outputMatches(ctx, r.result)) ? 9 : 0;
        // results straight from the cursor, unless that takes more than a few packets
        bool const bulk       = craftsLeft(ctx, r) * std::max(1.0, gJob.costPerCraft[1]) > 3.0 * budget;
        gJob.requestsPerCraft = gJob.costPerCraft[bulk && !gJob.stepDropped ? 0 : 1];
        int fit     = static_cast<int>((budget - refillCost) / std::max(1.0, gJob.requestsPerCraft));
        int  crafted = 0;
        int  lim     = std::clamp(fit, 1, std::max(1, num(opt::massCraftIterations)));
        int  refills = followUp ? kMaxRefillsPerStep : 0; // a follow-up only crafts; the next refill waits for the server
        bool dropped = false, refilled = false;
        for (int round = 0; round < 16 && crafted < lim && throws < kMaxThrowsPerStep; ++round) {
            if (!gridMatchesRecipe(ctx, r) || !outputMatches(ctx, r.result)) {
                if (refills++ >= kMaxRefillsPerStep || (refilled && packetFull(18))) break;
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
            while (crafted < lim && throws < kMaxThrowsPerStep && !packetFull(4) && gridMatchesRecipe(ctx, r) && outputMatches(ctx, r.result)) {
                if (!on(opt::massCraftSwapsOnly) && dropOutput(ctx, false)) { // dropStacksWhileHasItem
                    ++throws;
                    dropped = true;
                    ++crafted;
                    ++roundCrafted;
                    continue;
                }
                int before = gridTotal(ctx);
                if (int n = on(opt::massCraftSwapsOnly) ? 0 : throwViaCursor(ctx, r, std::min({lim - crafted, kMaxThrowsPerStep - throws, std::max(1, static_cast<int>(budget / gJob.issueFactor - static_cast<double>(inv::issued() - issuedAtStart)) - 2)}), bulk);
                    n > 0) { // throw it (Java)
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
        gJob.stepIssued        = inv::issued() - issuedAtStart;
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
