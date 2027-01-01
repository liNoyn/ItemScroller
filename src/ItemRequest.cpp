#include "ItemRequest.h"

#include "Inv.h"
#include "mod/ItemScrollerMod.h"

#include <algorithm>
#include <chrono>
#include <set>

#include "ll/api/event/EventBus.h"
#include "ll/api/event/ListenerBase.h"
#include "ll/api/event/world/ClientLevelTickEvent.h"
#include "ll/api/memory/Hook.h"
#include "ll/api/service/TargetedBedrock.h"

#include "mc/client/game/ClientInstance.h"
#include "mc/client/network/ClientNetworkHandler.h"
#include "mc/client/player/LocalPlayer.h"
#include "mc/network/MinecraftPacketIds.h"
#include "mc/network/MinecraftPackets.h"
#include "mc/network/NetworkIdentifier.h"
#include "mc/network/PacketSender.h"
#include "mc/network/packet/ContainerClosePacket.h"
#include "mc/network/packet/InventoryContentPacket.h"
#include "mc/network/packet/ItemStackRequestPacket.h"
#include "mc/network/packet/ItemStackResponseContainerInfo.h"
#include "mc/network/packet/ItemStackResponseInfo.h"
#include "mc/network/packet/ItemStackResponsePacket.h"
#include "mc/network/packet/ItemStackResponseSlotInfo.h"
#include "mc/world/actor/player/Inventory.h"
#include "mc/world/containers/FullContainerName.h"
#include "mc/world/inventory/network/ItemStackNetResult.h"
#include "mc/world/item/ItemInstance.h"
#include "mc/world/item/ItemStack.h"
#include "mc/world/item/NetworkItemStackDescriptor.h"
#include "mc/world/item/crafting/Recipe.h"
#include "mc/world/item/crafting/RecipeIngredient.h"

namespace item_scroller::request {

namespace {

namespace cereal_ = ItemStackRequestCereal;

auto& logger() { return ItemScrollerMod::getInstance().getSelf().getLogger(); }

long long nowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

constexpr long long kTimeout = 3500;

bool isPlayer(ContainerEnumName n) {
    return n == ContainerEnumName::CombinedHotbarAndInventoryContainer || n == ContainerEnumName::HotbarContainer
        || n == ContainerEnumName::InventoryContainer;
}

LocalPlayer* localPlayer() {
    auto client = ll::service::getClientInstance();
    return client ? client->getLocalPlayer() : nullptr;
}

void fill(cereal_::SlotInfoData& info, Loc const& loc, ItemStackNetIdVariant const& net) {
    info.mFullContainerName->mName      = loc.container;
    info.mFullContainerName->mDynamicId = std::nullopt;
    info.mSlot                          = static_cast<uchar>(loc.slot);
    info.mNetIdVariant                  = net;
}

struct Pending {
    std::shared_ptr<Batch>             batch;
    std::set<int>                      ids; // unanswered requests
    std::function<void(Result const&)> done;
    Result                             result{true, 0, 0};
    long long                          sent = 0;
};
std::vector<Pending> gPending;

} // namespace

struct Access {
    static std::map<Loc, Cell>& cells(Batch& b) { return b.mCells; }
};

Ident identOf(ItemStack const& stack) {
    if (stack.isNull() || stack.mCount == 0) return {};
    NetworkItemStackDescriptor d(stack);
    return {stack.getTypeName(), static_cast<int>(stack.getAuxValue()), d.mUserDataBuffer.get()};
}

void Batch::loadPlayer(LocalPlayer& player_) {
    auto& inv = player_.getInventory();
    for (int i = 0; i < 36; ++i) {
        mCells.erase(player(i));
        if (i >= inv.getContainerSize()) continue;
        auto const& s = inv.getItem(i);
        if (s.isNull() || s.mCount == 0) continue;
        Cell c;
        c.ident = identOf(s);
        c.count = s.mCount;
        c.max   = s.getMaxStackSize();
        c.net   = s.mNetIdVariant.get();
        c.stack = std::make_shared<ItemStack const>(s);
        mCells.emplace(player(i), std::move(c));
    }
}

void Batch::loadContainer(ContainerEnumName name, InventoryContentPacket const& packet) {
    mContainerSize = static_cast<int>(std::min<size_t>(packet.mSlots->size(), 108));
    int index      = 0;
    for (auto const& desc : *packet.mSlots) {
        if (index >= mContainerSize) break;
        if (desc.mStackSize > 0 && desc.mImpl && desc.mImpl->isValid()) {
            Cell c;
            c.ident = {desc.mImpl->getFullName(), desc.mImpl->getItem().mAuxValue, desc.mUserDataBuffer.get()};
            c.count = desc.mStackSize;
            c.net   = desc.mNetIdVariant.get();
            mCells.emplace(Loc{name, index}, std::move(c));
        }
        ++index;
    }
}

Cell const* Batch::at(Loc const& loc) const {
    auto it = mCells.find(loc);
    return it == mCells.end() ? nullptr : &it->second;
}

void Batch::begin() {
    mRequests.emplace_back().id.clientInit();
}

bool Batch::place(Loc const& from, Loc const& to, int amount) {
    auto src = mCells.find(from);
    if (mRequests.empty() || src == mCells.end() || amount <= 0 || amount > src->second.count || from == to) return false;
    auto dst = mCells.find(to);
    if (dst != mCells.end() && !(dst->second.ident == src->second.ident)) return false;

    auto& request = mRequests.back();
    auto& action  = request.actions.emplace_back().emplace<cereal_::PlaceActionData>();
    action.mAmount = static_cast<uchar>(amount);
    fill(*action.mSource, from, src->second.net);
    fill(*action.mDestination, to, dst != mCells.end() ? dst->second.net : ItemStackNetIdVariant{});
    ++mActions;

    // a slot changed by a request that is not answered yet is named by that request
    ItemStackNetIdVariant touched;
    touched.mVariant = request.id;
    if (dst == mCells.end()) {
        Cell c   = src->second;
        c.count  = 0;
        dst      = mCells.emplace(to, std::move(c)).first;
    }
    dst->second.count += amount;
    dst->second.net    = touched;
    src->second.count -= amount;
    src->second.net    = touched;
    if (src->second.count == 0) mCells.erase(src);
    return true;
}

bool Batch::drop(Loc const& from, int amount) {
    auto src = mCells.find(from);
    if (mRequests.empty() || src == mCells.end() || amount <= 0 || amount > src->second.count) return false;
    auto& request  = mRequests.back();
    auto& action   = request.actions.emplace_back().emplace<cereal_::DropActionData>();
    action.mAmount = static_cast<uchar>(amount);
    fill(*action.mSource, from, src->second.net);
    action.mRandomly = false;
    ++mActions;
    src->second.count        -= amount;
    src->second.net.mVariant  = request.id;
    if (src->second.count == 0) mCells.erase(src);
    return true;
}

// Takes `consume` and leaves `times` results in created(); `action` queues the
// action that names what is made.
bool Batch::make(int times, std::vector<std::pair<Loc, int>> const& consume, ItemStackBase const& result, std::function<void()> const& action) {
    if (mRequests.empty() || times <= 0 || times > 255 || mCells.contains(created())) return false;
    auto stack = std::make_shared<ItemStack>();
    static_cast<ItemStackBase&>(*stack) = result;
    int total = times * std::max<int>(1, result.mCount);
    if (stack->isNull() || total > stack->getMaxStackSize()) return false;
    std::map<Loc, int> taken;
    for (auto const& [loc, n] : consume) {
        auto const* c = at(loc);
        if (!c || n <= 0 || n > 255 || (taken[loc] += n) > c->count) return false;
    }

    auto&                 request = mRequests.back();
    ItemStackNetIdVariant touched;
    touched.mVariant = request.id;
    action();
    ++mActions;
    for (auto const& [loc, n] : consume) {
        auto  it       = mCells.find(loc);
        auto& used     = request.actions.emplace_back().emplace<cereal_::ConsumeActionData>();
        used.mAmount   = static_cast<uchar>(n);
        fill(*used.mSource, loc, it->second.net);
        ++mActions;
        it->second.count -= n;
        it->second.net    = touched;
        if (it->second.count == 0) mCells.erase(it);
    }
    Cell made;
    stack->mCount     = static_cast<uchar>(total);
    made.ident        = identOf(*stack);
    made.count        = total;
    made.max          = stack->getMaxStackSize();
    made.net          = touched;
    made.stack        = std::move(stack);
    mCells[created()] = std::move(made);
    return true;
}

bool Batch::craft(
    Recipe const&                                   recipe,
    int                                             crafts,
    std::vector<std::pair<std::string, int>> const& ingredients,
    std::vector<std::pair<Loc, int>> const&         consume
) {
    auto const& results = recipe.getResultItems();
    if (results.size() != 1) return false;
    return make(crafts, consume, results.front(), [&] {
        cereal_::CraftRecipeAutoActionData craft{recipe.mRecipeNetId.get(), static_cast<uchar>(crafts), {}};
        for (auto const& [name_, aux] : ingredients) {
            cereal_::RecipeIngredientData data;
            auto& name      = data.mItemDescriptor->emplace<cereal_::ItemNameDescriptorData>();
            name.mFullName  = name_;
            name.mAuxValue  = aux;
            data.mStackSize = 1;
            craft.mIngredients->push_back(std::move(data));
        }
        mRequests.back().actions.emplace_back(std::move(craft));
    });
}

bool Batch::trade(int recipeNetId, int trades, std::vector<std::pair<Loc, int>> const& consume, ItemStack const& sell) {
    return make(trades, consume, sell, [&] {
        mRequests.back().actions.emplace_back(
            cereal_::CraftRecipeActionData{RecipeNetId(static_cast<uint>(recipeNetId)), static_cast<uchar>(trades)}
        );
    });
}

void closeContainer(ContainerID id, SharedTypes::Legacy::ContainerType type) {
    auto client = ll::service::getClientInstance();
    auto packet = MinecraftPackets::createPacket(MinecraftPacketIds::ContainerClose);
    if (!client || !packet || id == ContainerID::None) return;
    auto& close                 = static_cast<ContainerClosePacket&>(*packet);
    close.mContainerId          = id;
    close.mContainerType        = type;
    close.mServerInitiatedClose = false;
    client->getPacketSender().sendToServer(*packet);
}

bool Batch::send(std::function<void(Result const&)> done) {
    std::erase_if(mRequests, [](Request const& r) { return r.actions.empty(); });
    auto client = ll::service::getClientInstance();
    if (mRequests.empty() || !client) return false;
    auto packet = MinecraftPackets::createPacket(MinecraftPacketIds::ItemStackRequest);
    if (!packet) return false;
    Pending p;
    p.batch = shared_from_this();
    p.done  = std::move(done);
    p.sent  = nowMs();
    std::vector<ItemStackRequestPacketData::RequestData> requests(mRequests.size());
    for (size_t i = 0; i < requests.size(); ++i) {
        auto& r = mRequests[i];
        p.ids.insert(r.id.mRawId);
        requests[i].mClientRequestId = r.id;
        std::vector<Action> actions(r.actions.size());
        std::move(r.actions.begin(), r.actions.end(), actions.begin());
        requests[i].mActions->swap(actions);
    }
    static_cast<ItemStackRequestPacket&>(*packet).mRequests->swap(requests);
    mRequests.clear();
    mActions = 0;
    gPending.push_back(std::move(p));
    client->getPacketSender().sendToServer(*packet);
    return true;
}

namespace {

void applyResponse(Pending& p, ItemStackResponseInfo const& resp) {
    auto* local = localPlayer();
    auto& cells = Access::cells(*p.batch);
    for (auto const& c : *resp.mContainers) {
        auto name = c.mFullContainerName->mName;
        for (auto const& slot : *c.mSlots) {
            Loc  loc{isPlayer(name) ? ContainerEnumName::CombinedHotbarAndInventoryContainer : name, static_cast<int>(slot.mSlot)};
            auto it = cells.find(loc);
            if (it != cells.end()) it->second.net.mVariant = slot.mItemStackNetId.get();
            if (!isPlayer(name) || !local || loc.slot >= local->getInventory().getContainerSize()) continue;
            auto& inv = local->getInventory();
            if (slot.mAmount == 0) {
                inv.setItem(loc.slot, ItemStack::EMPTY_ITEM());
                continue;
            }
            // what the slot holds: the batch's stack, or what is there already
            ItemStack next(it != cells.end() && it->second.stack ? *it->second.stack : inv.getItem(loc.slot));
            if (next.isNull()) continue;
            next.mCount                  = slot.mAmount;
            next.mNetIdVariant->mVariant = slot.mItemStackNetId.get();
            inv.setItem(loc.slot, next);
        }
    }
}

void finish(size_t index) {
    auto p = std::move(gPending[index]);
    gPending.erase(gPending.begin() + static_cast<long long>(index));
    p.result.ms = nowMs() - p.sent;
    if (p.done) p.done(p.result);
}

LL_TYPE_INSTANCE_HOOK(
    RequestResponseHook,
    ll::memory::HookPriority::Normal,
    ClientNetworkHandler,
    &ClientNetworkHandler::$handle,
    void,
    NetworkIdentifier const&       source,
    ItemStackResponsePacket const& packet
) {
    origin(source, packet);
    if (gPending.empty()) return;
    try {
        inv::RegistryScope registry;
        for (auto const& resp : *packet.mResponses) {
            for (auto& p : gPending) {
                if (!p.ids.erase(resp.mClientRequestId->mRawId)) continue;
                if (resp.mResult == ItemStackNetResult::Success) {
                    applyResponse(p, resp);
                } else {
                    auto code = static_cast<int>(static_cast<ItemStackNetResult>(resp.mResult));
                    if (p.result.ok) p.result.ok = false, p.result.code = code;
                    ++p.result.refused;
                    // a slot that changed meanwhile is common and tried again
                    static int staleLogs = 0;
                    if (code != kStaleSlot || ++staleLogs <= 20) logger().info("item request refused ({})", code);
                }
                break;
            }
        }
        for (size_t i = gPending.size(); i-- > 0;) {
            if (i < gPending.size() && gPending[i].ids.empty()) finish(i);
        }
    } catch (...) {}
}

void onTick(ll::event::ClientLevelTickEvent&) {
    for (size_t i = gPending.size(); i-- > 0;) {
        if (i >= gPending.size() || nowMs() - gPending[i].sent <= kTimeout) continue;
        gPending[i].result = {false, -1, 0};
        try {
            finish(i);
        } catch (...) {}
    }
}

ll::event::ListenerPtr gTick;
bool                   gInstalled = false;

} // namespace

bool busy() { return !gPending.empty(); }

bool install() {
    if (gInstalled) return true;
    gInstalled = RequestResponseHook::hook(true) == 0;
    gTick      = ll::event::EventBus::getInstance().emplaceListener<ll::event::ClientLevelTickEvent>(onTick);
    return gInstalled;
}

void uninstall() {
    if (gTick) ll::event::EventBus::getInstance().removeListener(gTick);
    gTick.reset();
    if (gInstalled && RequestResponseHook::unhook(true)) gInstalled = false;
    gPending.clear();
}

} // namespace item_scroller::request
