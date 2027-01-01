#pragma once

#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

class ContainerScreenController;
class ContainerManagerController;
class ItemStack;
class ItemStackBase;

namespace item_scroller {

struct Slot {
    std::string collection;
    int         index = -1;

    [[nodiscard]] bool valid() const { return !collection.empty() && index >= 0; }
    bool operator<(Slot const& o) const {
        return collection != o.collection ? collection < o.collection : index < o.index;
    }
    bool operator==(Slot const& o) const { return index == o.index && collection == o.collection; }
};

// Which item a stack is: namespaced type name + aux value, and how its data
// (enchantments, name, damage, box contents) counts.
struct ItemKey {
    enum class Data {
        Any,         // ignored
        Same,        // the very same data (Java areStacksEqual)
        PlainOrSame, // no data worth keeping, or the same data (recipe items)
    };
    std::string        type;
    int                aux      = 0;
    Data               data     = Data::Any;
    unsigned long long dataHash = 0; // 0 = no data

    [[nodiscard]] bool empty() const { return type.empty(); }
    bool operator==(ItemKey const& o) const { return aux == o.aux && data == o.data && dataHash == o.dataHash && type == o.type; }
};

// Everything the UI thread needs to act on the open container screen.
struct Ctx {
    ContainerScreenController&  screen;
    ContainerManagerController& mgr;
};

namespace inv {

// Item registry lookups (item names, SNBT, ItemStack::reinit) only work while the
// client item registry is bound to the thread; hold one of these around item work.
class RegistryScope {
public:
    RegistryScope();
    ~RegistryScope();
    RegistryScope(RegistryScope const&)            = delete;
    RegistryScope& operator=(RegistryScope const&) = delete;

private:
    struct Impl;
    std::unique_ptr<Impl> mImpl;
};

std::string                toSnbt(ItemStackBase const& stack);
std::unique_ptr<ItemStack> fromSnbt(std::string const& snbt);

constexpr char kCraftGrid[]   = "crafting_input_items";
constexpr char kCraftOutput[] = "crafting_output_items";
constexpr char kTradeIn1[]    = "trade2_ingredient1_item";
constexpr char kTradeIn2[]    = "trade2_ingredient2_item";
constexpr char kTradeOut[]    = "trade2_result_item";

ItemKey keyOf(ItemStackBase const& stack, ItemKey::Data data = ItemKey::Data::Any);
unsigned long long dataHash(ItemStackBase const& stack);
bool    plain(ItemStackBase const& stack); // no data that would be lost with it
bool    matches(ItemStackBase const& stack, ItemKey const& key);
std::string displayName(ItemStackBase const& stack);

bool        isPlayerCollection(std::string_view name);
bool        isExcluded(std::string_view name);
std::string groupOf(std::string_view name);

std::vector<std::string> collectionNames(ContainerManagerController& mgr);
std::vector<std::string> inGroup(ContainerManagerController& mgr, std::string const& group);
std::vector<std::string> outsideGroup(ContainerManagerController& mgr, std::string const& group);
std::vector<std::string> playerCollections(ContainerManagerController& mgr);
bool                     has(ContainerManagerController& mgr, std::string const& collection);

// Result slots (crafting output, trade result, ...) are not stored in the container
// manager on Bedrock; they are read through the screen's visual stack. Set the
// screen for the duration of the UI work with ScreenScope.
bool isOutputCollection(std::string_view name);
class ScreenScope {
public:
    explicit ScreenScope(ContainerScreenController* screen);
    ~ScreenScope();
    ScreenScope(ScreenScope const&)            = delete;
    ScreenScope& operator=(ScreenScope const&) = delete;

private:
    ContainerScreenController* mPrev;
};

ItemStackBase const* stackAt(ContainerManagerController& mgr, Slot const& slot);
int              countOf(ContainerManagerController& mgr, Slot const& slot);
bool             cursorEmpty(ContainerManagerController& mgr);
Slot             hovered(ContainerScreenController& screen);

int countMatching(ContainerManagerController& mgr, std::vector<std::string> const& collections, ItemKey const& key);
// room for `key` (max stack `maxStack`) in the collections
int roomFor(ContainerManagerController& mgr, std::vector<std::string> const& collections, ItemKey const& key, int maxStack);

// The item requests asked for by the calls below so far (each is at least one).
long long issued();

void autoPlace(Ctx& ctx, Slot const& slot, int amount);
// shift-click the crafting / trade output: vanilla crafts as many as fit
void quickMoveOutput(Ctx& ctx, Slot const& output);
void drop(Ctx& ctx, Slot const& slot, bool one);
bool dropAmount(Ctx& ctx, Slot const& slot, int amount);
// take the whole output into the cursor (left click on a result slot)
bool takeOutputToCursor(Ctx& ctx, Slot const& output);
bool place(Ctx& ctx, Slot const& from, int amount, Slot const& to);

// Moves up to `amount` items from `src` into `targets`: first onto matching stacks, then empty slots.
// Returns the number of requests issued.
int moveInto(Ctx& ctx, Slot const& src, int amount, std::vector<std::string> const& targets, int budget);

// Pulls up to `amount` items matching `key` from `sources` into `dst`. Returns requests issued.
int pullInto(Ctx& ctx, Slot const& dst, ItemKey const& key, int amount, std::vector<std::string> const& sources, int budget, bool fullFirst = false);

} // namespace inv
} // namespace item_scroller
