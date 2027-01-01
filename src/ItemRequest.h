#pragma once

#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

#include "mc/network/packet/item_stack_request_packet_data/RequestData.h"
#include "mc/deps/shared_types/legacy/ContainerType.h"
#include "mc/world/ContainerID.h"
#include "mc/world/containers/ContainerEnumName.h"
#include "mc/world/inventory/network/ItemStackNetIdVariant.h"

class InventoryContentPacket;
class ItemStack;
class ItemStackBase;
class LocalPlayer;
class Recipe;

// Item operations sent straight to the server as ItemStackRequests, without a
// container screen. One request holds many moves (the screen's own click
// handlers send one request per move) and is accepted or refused as a whole.
namespace item_scroller::request {

struct Loc {
    ContainerEnumName container{};
    int               slot = 0;

    auto operator<=>(Loc const&) const = default;
};

inline Loc player(int slot) { return {ContainerEnumName::CombinedHotbarAndInventoryContainer, slot}; }
inline Loc cursor() { return {ContainerEnumName::CursorContainer, 0}; }
// where the result of craft() and trade() waits to be placed
inline Loc created() { return {ContainerEnumName::CreatedOutputContainer, 50}; }
inline Loc tradeInput(int index) {
    return index == 0 ? Loc{ContainerEnumName::Trade2Ingredient1Container, 4} : Loc{ContainerEnumName::Trade2Ingredient2Container, 5};
}

// Item identity with all of its data (enchantments, name, damage, contents).
struct Ident {
    std::string id;
    int         aux = 0;
    std::string userData;

    bool operator==(Ident const&) const = default;
};
Ident identOf(ItemStack const& stack);

struct Cell {
    Ident                            ident;
    int                              count = 0;
    int                              max   = 64;
    ItemStackNetIdVariant            net;
    std::shared_ptr<ItemStack const> stack; // the local stack (player slots and craft results)
};

// ItemStackNetResult: the slot holds something else by now, such as an item
// picked up after the request was made. Nothing is wrong with the request itself.
constexpr int kStaleSlot = 49;

struct Result {
    bool ok    = false;
    int  code  = 0; // ItemStackNetResult of the first refused request, -1 = no answer
    long long ms = 0; // round trip
    int  refused = 0; // requests refused; the others were carried out
};

// The slots as they will be once everything queued has been carried out.
class Batch : public std::enable_shared_from_this<Batch> {
public:
    void loadPlayer(LocalPlayer& player);
    void loadContainer(ContainerEnumName name, InventoryContentPacket const& packet);

    [[nodiscard]] Cell const* at(Loc const& loc) const; // nullptr = empty
    [[nodiscard]] int         containerSize() const { return mContainerSize; }

    void begin(); // the following actions form one request
    bool place(Loc const& from, Loc const& to, int amount);
    bool drop(Loc const& from, int amount);
    // Recipe book crafting: `crafts` times, the ingredients taken from `consume`
    // (slot, amount). `ingredients` names what one craft uses (item, aux), one entry
    // per grid cell: the server wants the items themselves, not "any planks".
    // The result is in created() and has to be moved from there.
    bool craft(
        Recipe const&                                   recipe,
        int                                             crafts,
        std::vector<std::pair<std::string, int>> const& ingredients,
        std::vector<std::pair<Loc, int>> const&         consume
    );
    // A villager's trade `trades` times, paid from tradeInput(); result as above.
    bool trade(int recipeNetId, int trades, std::vector<std::pair<Loc, int>> const& consume, ItemStack const& sell);

    [[nodiscard]] int actions() const { return mActions; }   // queued, not sent
    [[nodiscard]] int requests() const { return static_cast<int>(mRequests.size()); }
    void              discard() { mRequests.clear(), mActions = 0; }

    // Sends what is queued in one packet. The answer updates this batch and the
    // local inventory, then `done` is called (on the client thread).
    bool send(std::function<void(Result const&)> done);

private:
    friend struct Access;
    bool make(int times, std::vector<std::pair<Loc, int>> const& consume, ItemStackBase const& result, std::function<void()> const& action);
    // deques: growing them never copies an action (the game does not export that)
    using Action = std::remove_reference_t<decltype(*std::declval<ItemStackRequestPacketData::RequestData&>().mActions)>::value_type;
    struct Request {
        ItemStackRequestId id{};
        std::deque<Action> actions;
    };

    std::map<Loc, Cell>  mCells;
    std::deque<Request>  mRequests;
    int                  mActions       = 0;
    int                  mContainerSize = 0;
};

// tells the server that a container it opened for us is closed
void closeContainer(ContainerID id, SharedTypes::Legacy::ContainerType type);

bool busy(); // a packet is waiting for its answer

bool install();
void uninstall();

} // namespace item_scroller::request
