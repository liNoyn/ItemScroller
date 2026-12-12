// tweakAutoRestockInventory without a container screen.
//
// The technique follows LHolo's client-only material grab (rometet/LHolo,
// "UIを開かない"), written anew here: when the player right-clicks a container
// while restocking applies, the server's ContainerOpen and InventoryContent
// packets are taken by this mod instead of the UI (no screen is created at
// all), one ItemStackRequest moves the needed amounts straight from container
// slots onto the inventory's own non-full stacks, the server's response is
// applied to the local inventory, and a ContainerClose packet ends the session.
// When the container holds nothing to restock, the two packets are handed on
// and the container opens normally (AmaTweaks leaves the GUI open then).
#include "SilentRestock.h"

#include "Lang.h"
#include "Config.h"
#include "Tweaks.h"
#include "mod/ItemScrollerMod.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <optional>
#include <string>
#include <vector>

#include <Windows.h>

#include "ll/api/event/EventBus.h"
#include "ll/api/event/ListenerBase.h"
#include "ll/api/event/world/ClientLevelTickEvent.h"
#include "ll/api/memory/Hook.h"
#include "ll/api/service/TargetedBedrock.h"

#include "mc/client/game/ClientInstance.h"
#include "mc/client/network/ClientNetworkHandler.h"
#include "mc/client/network/LegacyClientNetworkHandler.h"
#include "mc/client/player/LocalPlayer.h"
#include "mc/deps/shared_types/legacy/ContainerType.h"
#include "mc/network/MinecraftPacketIds.h"
#include "mc/network/MinecraftPackets.h"
#include "mc/network/NetworkIdentifier.h"
#include "mc/network/LoopbackPacketSender.h"
#include "mc/network/packet/InventoryTransactionPacket.h"
#include "mc/network/packet/PlayerAuthInputPacket.h"
#include "mc/entity/components/PackedItemUseLegacyInventoryTransaction.h"
#include "mc/world/inventory/transaction/ItemUseInventoryTransaction.h"
#include "mc/world/inventory/transaction/ItemUseOnActorInventoryTransaction.h"
#include "mc/world/inventory/transaction/ItemReleaseInventoryTransaction.h"
#include "mc/network/packet/InventoryMismatchData.h"
#include "mc/network/packet/NormalTransactionData.h"
#include "mc/world/level/BlockSource.h"
#include "mc/network/PacketSender.h"
#include "mc/network/packet/ContainerClosePacket.h"
#include "mc/network/packet/ContainerOpenPacket.h"
#include "mc/network/packet/InventoryContentPacket.h"
#include "mc/network/packet/InventorySlotPacket.h"
#include "mc/network/packet/ItemStackRequestPacket.h"
#include "mc/network/packet/ItemStackResponseContainerInfo.h"
#include "mc/network/packet/ItemStackResponseInfo.h"
#include "mc/network/packet/ItemStackResponsePacket.h"
#include "mc/network/packet/ItemStackResponseSlotInfo.h"
#include "mc/network/packet/cerealize/types/item_stack_request_cereal/PlaceActionData.h"
#include "mc/network/packet/cerealize/types/item_stack_request_cereal/SwapActionData.h"
#include "mc/network/packet/item_stack_request_packet_data/RequestData.h"
#include "mc/world/ContainerID.h"
#include "mc/world/actor/player/Inventory.h"
#include "mc/world/containers/ContainerEnumName.h"
#include "mc/world/containers/FullContainerName.h"
#include "mc/world/gamemode/GameMode.h"
#include "mc/world/gamemode/InteractionResult.h"
#include "mc/world/gamemode/SurvivalMode.h"
#include "mc/world/inventory/network/ItemStackNetIdVariant.h"
#include "mc/world/inventory/network/ItemStackNetResult.h"
#include "mc/world/item/HandSlot.h"
#include "mc/world/item/ItemStack.h"
#include "mc/world/item/NetworkItemStackDescriptor.h"
#include "mc/world/level/BlockPos.h"
#include "mc/world/level/block/Block.h"

namespace item_scroller::silent {

namespace {

auto& logger() { return ItemScrollerMod::getInstance().getSelf().getLogger(); }

long long nowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

constexpr long long kOpenTimeout = 5000, kContentTimeout = 3000, kRequestTimeout = 3500, kMaxSession = 15000;

struct Source {
    int                   slot = 0, count = 0;
    std::string           id, userData;
    int                   aux = 0;
    ItemStackNetIdVariant net;
};
struct Move {
    int         src = 0, dst = 0, amount = 0;
    std::string name;
};
struct SlotResult {
    int slot = 0, amount = 0, netRaw = 0;
};

enum class Phase { Idle, Armed, Open, Ready, Waiting, Apply, Closing };

struct Session {
    Phase                              phase = Phase::Idle;
    long long                          begun = 0, sent = 0;
    ContainerID                        containerId = ContainerID::None;
    SharedTypes::Legacy::ContainerType type        = SharedTypes::Legacy::ContainerType::Container;
    BlockPos                           pos{};
    ActorUniqueID                      owner{};
    ContainerEnumName                  sourceName = ContainerEnumName::LevelEntityContainer;
    std::vector<Source>                slots;
    std::vector<Move>                  batch;
    std::vector<SlotResult>            results;
    int                                requestRaw = 0;
    std::vector<std::pair<std::string, int>> done;
} gS;

// ---------------------------------------------------------------------------
std::vector<std::string> restockList() {
    std::vector<std::string> list;
    std::string              part;
    for (char c : option(opt::inventoryRestockList).keys + ",") {
        if (c == ',') {
            auto b = part.find_first_not_of(' '), e = part.find_last_not_of(' ');
            if (b != std::string::npos) {
                auto id = part.substr(b, e - b + 1);
                if (id.find(':') == std::string::npos) id = "minecraft:" + id;
                list.push_back(id);
            }
            part.clear();
        } else part += c;
    }
    return list;
}
bool listed(std::vector<std::string> const& list, std::string const& id) { return std::find(list.begin(), list.end(), id) != list.end(); }

bool containerBlock(std::string const& id) {
    return id == "minecraft:chest" || id == "minecraft:trapped_chest" || id == "minecraft:barrel"
        || (id.starts_with("minecraft:") && id.ends_with("shulker_box"));
}

// An inventory stack (0..35) of a listed item that is not full.
bool hasRestockable(LocalPlayer& player) {
    auto  list = restockList();
    auto& inv  = player.getInventory();
    for (int i = 0; i < 36 && i < inv.getContainerSize(); ++i) {
        auto const& s = inv.getItem(i);
        if (!s.isNull() && s.mCount < s.getMaxStackSize() && listed(list, s.getTypeName())) return true;
    }
    return false;
}

long long gLastReject = 0;
void rejected(char const* why, std::string const& block) {
    auto now = nowMs();
    if (now - gLastReject < 1000) return;
    gLastReject = now;
    logger().info("tweakAutoRestockInventory: not armed ({}, {})", why, block);
}

long long gBypassUntil = 0; // the container is being opened normally: do not arm again

void arm(Player& who, Block const* target, BlockPos const& pos) {
    try {
        if (nowMs() < gBypassUntil) return;
        if (!on(opt::modMainToggle) || !on(opt::tweakAutoRestockInventory) || !target) return;
        // onAutoRestockCloseGui off: the screen stays open, so restocking happens in it (Tweaks.cpp)
        if (!on(opt::onAutoRestockCloseGui)) return;
        if (GetAsyncKeyState(VK_MENU) & 0x8000) return; // Alt + right click: open it normally
        auto client = ll::service::getClientInstance();
        auto* local = client ? client->getLocalPlayer() : nullptr;
        // the integrated server has its own Player for the same person
        if (!local || who.getOrCreateUniqueID() != local->getOrCreateUniqueID()) return;
        auto id = target->getTypeName();
        if (!containerBlock(id)) return;
        bool shulker = id.ends_with("shulker_box");
        if (on(opt::inventoryRestockOnlyAllowShulkerBox) && !shulker) return rejected("only shulker boxes", id);
        if (!hasRestockable(*local)) return rejected("no non-full stack of a listed item", id);
        if (gS.phase != Phase::Idle) return;
        gS            = Session{};
        gS.phase      = Phase::Armed;
        gS.begun      = nowMs();
        gS.sourceName = id == "minecraft:barrel" ? ContainerEnumName::BarrelContainer
                      : shulker                  ? ContainerEnumName::ShulkerBoxContainer
                                                 : ContainerEnumName::LevelEntityContainer;
        (void)pos;
        logger().info("tweakAutoRestockInventory: armed on {}", id);
    } catch (...) {}
}

// The moves of one request: every non-full listed inventory stack takes from one
// unused container stack of the very same item (same data: rocket flight level).
std::vector<Move> plan(LocalPlayer& player) {
    std::vector<Move> moves;
    auto              list = restockList();
    auto&             inv  = player.getInventory();
    std::vector<bool> used(gS.slots.size(), false);
    std::vector<int>  order;
    for (int i = 9; i < 36; ++i) order.push_back(i); // as the container screen lists them
    for (int i = 0; i < 9; ++i) order.push_back(i);
    for (int i : order) {
        if (i >= inv.getContainerSize()) continue;
        auto const& s = inv.getItem(i);
        if (s.isNull() || !listed(list, s.getTypeName())) continue;
        int need = static_cast<int>(s.getMaxStackSize()) - s.mCount;
        if (need <= 0) continue;
        NetworkItemStackDescriptor mine(s);
        for (size_t kk = gS.slots.size(); kk-- > 0;) { // from the end, as AutoRestockInventory does
            size_t      k   = kk;
            auto const& src = gS.slots[k];
            if (used[k] || src.id != s.getTypeName() || src.aux != static_cast<int>(s.getAuxValue())) continue;
            if (src.userData != mine.mUserDataBuffer.get()) continue;
            used[k] = true;
            moves.push_back({src.slot, i, std::min(need, src.count), s.getTypeName()});
            break;
        }
    }
    return moves;
}

void sendClose() {
    try {
        auto client = ll::service::getClientInstance();
        if (!client || gS.containerId == ContainerID::None) return;
        auto packet = MinecraftPackets::createPacket(MinecraftPacketIds::ContainerClose);
        if (!packet) return;
        auto& close                 = static_cast<ContainerClosePacket&>(*packet);
        close.mContainerId          = gS.containerId;
        close.mContainerType        = gS.type;
        close.mServerInitiatedClose = false;
        client->getPacketSender().sendToServer(*packet);
    } catch (...) {}
}

void finish(char const* why) {
    if (gS.phase == Phase::Idle) return;
    if (gS.containerId != ContainerID::None) sendClose();
    if (!gS.done.empty()) {
        std::string text;
        for (size_t i = 0; i < gS.done.size(); ++i) {
            if (i) text += ", ";
            text += gS.done[i].first + " +\xC2\xA7" "a" + std::to_string(gS.done[i].second) + "\xC2\xA7" "r";
        }
        tweaks::actionbar(lang::tr("itemscroller.message.restocked", {text}));
    }
    logger().info("tweakAutoRestockInventory: done without a screen ({}, {} ms)", why, nowMs() - gS.begun);
    gS = Session{};
}

bool sendBatch(LocalPlayer& player) {
    auto moves = plan(player);
    if (moves.empty()) return false;
    auto client = ll::service::getClientInstance();
    if (!client) return false;
    auto packet = MinecraftPackets::createPacket(MinecraftPacketIds::ItemStackRequest);
    if (!packet) return false;
    auto& req = static_cast<ItemStackRequestPacket&>(*packet);

    std::vector<ItemStackRequestPacketData::RequestData> requests(1);
    auto&                                                 entry = requests.front();
    ItemStackRequestId                                    id{};
    id.clientInit();
    entry.mClientRequestId = id;
    using Action           = std::remove_reference_t<decltype(*entry.mActions)>::value_type;
    std::vector<Action> actions(moves.size());
    auto&               inv = player.getInventory();
    for (size_t i = 0; i < moves.size(); ++i) {
        auto const& m   = moves[i];
        auto const  src = std::find_if(gS.slots.begin(), gS.slots.end(), [&](Source const& s) { return s.slot == m.src; });
        auto&       place = actions[i].emplace<ItemStackRequestCereal::PlaceActionData>();
        place.mAmount                                 = static_cast<uchar>(m.amount);
        place.mSource->mFullContainerName->mName      = gS.sourceName;
        place.mSource->mFullContainerName->mDynamicId = std::nullopt;
        place.mSource->mSlot                          = static_cast<uchar>(m.src);
        place.mSource->mNetIdVariant                  = src->net;
        place.mDestination->mFullContainerName->mName = ContainerEnumName::CombinedHotbarAndInventoryContainer;
        place.mDestination->mFullContainerName->mDynamicId = std::nullopt;
        place.mDestination->mSlot                     = static_cast<uchar>(m.dst);
        place.mDestination->mNetIdVariant             = inv.getItem(m.dst).mNetIdVariant.get(); // the stack it joins
    }
    entry.mActions->swap(actions);
    req.mRequests->swap(requests);
    gS.batch      = moves;
    gS.requestRaw = id.mRawId;
    gS.phase      = Phase::Waiting;
    gS.sent       = nowMs();
    client->getPacketSender().sendToServer(*packet);
    logger().info("tweakAutoRestockInventory: request with {} moves", moves.size());
    return true;
}

// The server's slot results for the inventory, applied to the local stacks.
void applyResults(LocalPlayer& player) {
    auto& inv = player.getInventory();
    for (auto const& r : gS.results) {
        if (r.slot < 0 || r.slot >= inv.getContainerSize()) continue;
        auto const& existing = inv.getItem(r.slot);
        if (existing.isNull() || r.amount <= existing.mCount) continue;
        int       added = r.amount - existing.mCount;
        ItemStack copy(existing);
        copy.mCount = static_cast<uchar>(r.amount);
        copy.mNetIdVariant->mVariant = ItemStackNetId(r.netRaw);
        std::string name;
        try {
            name = copy.getHoverName();
        } catch (...) {}
        if (name.empty()) name = copy.getTypeName();
        inv.setItem(r.slot, copy);
        auto it = std::find_if(gS.done.begin(), gS.done.end(), [&](auto const& d) { return d.first == name; });
        if (it != gS.done.end()) it->second += added;
        else gS.done.emplace_back(name, added);
    }
    // never reuse a container stack's net id after a take
    for (auto const& m : gS.batch) std::erase_if(gS.slots, [&](Source const& s) { return s.slot == m.src; });
    gS.batch.clear();
    gS.results.clear();
}

// ---------------------------------------------------------------------------
// Slot swaps (AmaTweaks AutoEat / AutoFireworkGlide take items to a hotbar slot)
// ---------------------------------------------------------------------------
struct Swap {
    bool      pending = false;
    int       a = 0, b = 0, requestRaw = 0, state = 0;
    long long sent = 0;
    std::vector<SlotResult> results;
    bool      answered = false, accepted = false;
} gSwap;

void applySwap(LocalPlayer& player) {
    auto&     inv = player.getInventory();
    ItemStack sa(inv.getItem(gSwap.a)), sb(inv.getItem(gSwap.b));
    for (auto const& r : gSwap.results) { // the net ids the server gave the moved stacks
        if (r.slot == gSwap.a && !sb.isNull()) sb.mNetIdVariant->mVariant = ItemStackNetId(r.netRaw);
        if (r.slot == gSwap.b && !sa.isNull()) sa.mNetIdVariant->mVariant = ItemStackNetId(r.netRaw);
    }
    inv.setItem(gSwap.a, sb);
    inv.setItem(gSwap.b, sa);
}

// ---------------------------------------------------------------------------
// Hooks
// ---------------------------------------------------------------------------
LL_TYPE_INSTANCE_HOOK(ArmUseHook, ll::memory::HookPriority::High, GameMode, &GameMode::$useItemOn, InteractionResult, ItemStack& item, BlockPos const& at, uchar face, Vec3 const& hit, HandSlot hand, Block const* target, bool first) {
    if (first && hand == HandSlot::Mainhand) arm(mPlayer, target, at);
    return origin(item, at, face, hit, hand, target, first);
}
LL_TYPE_INSTANCE_HOOK(ArmSurvivalUseHook, ll::memory::HookPriority::High, SurvivalMode, &SurvivalMode::$useItemOn, InteractionResult, ItemStack& item, BlockPos const& at, uchar face, Vec3 const& hit, HandSlot hand, Block const* target, bool first) {
    if (first && hand == HandSlot::Mainhand) arm(mPlayer, target, at);
    return origin(item, at, face, hit, hand, target, first);
}

// On servers GameMode::useItemOn is not always reached; the right click is also
// seen where it leaves for the server (as LHolo arms its client-only grab).
std::atomic<long long> gLastUseClick{0}; // the use (right) button, physically

void armAt(BlockPos const& pos) {
    try {
        auto client = ll::service::getClientInstance();
        auto* local = client ? client->getLocalPlayer() : nullptr;
        auto* region = client ? client->getRegion() : nullptr;
        if (!local || !region) return;
        arm(*local, &region->getBlock(pos), pos);
    } catch (...) {}
}

LL_TYPE_INSTANCE_HOOK(ArmPacketHook, ll::memory::HookPriority::Normal, LoopbackPacketSender, &LoopbackPacketSender::$sendToServer, void, Packet& packet) {
    try {
        if (gS.phase == Phase::Idle && on(opt::tweakAutoRestockInventory)) {
            if (packet.getId() == MinecraftPacketIds::InventoryTransaction) {
                auto& tx = static_cast<InventoryTransactionPacket&>(packet);
                if (auto* use = std::get_if<ItemUseInventoryTransaction>(&*tx.mVariantTransaction)) {
                    if (use->mActionType == ItemUseInventoryTransaction::ActionType::Use) armAt(use->mPos);
                }
            } else if (packet.getId() == MinecraftPacketIds::PlayerAuthInputPacket) {
                auto& input = static_cast<PlayerAuthInputPacket&>(packet);
                if (auto const& tx = input.mItemUseTransaction.get()) {
                    auto const& use = tx->mTransaction.get();
                    if (use.mActionType == ItemUseInventoryTransaction::ActionType::Use) armAt(use.mPos);
                }
            }
        }
    } catch (...) {}
    origin(packet);
}

LL_TYPE_INSTANCE_HOOK(SilentOpenHook, ll::memory::HookPriority::Normal, LegacyClientNetworkHandler, &LegacyClientNetworkHandler::$handle, void, NetworkIdentifier const& source, ContainerOpenPacket const& packet) {
    try {
        // Last chance (LHolo arms here too): the open the server sends for a real
        // container block the player has just right-clicked. Server menus opened
        // without a click (or at no container block) are left alone.
        if (gS.phase == Phase::Idle && packet.mType == SharedTypes::Legacy::ContainerType::Container
            && (nowMs() - gLastUseClick.load() < 1500 || (GetAsyncKeyState(VK_RBUTTON) & 0x8000))) {
            armAt(packet.mPos);
        }
        if (gS.phase == Phase::Armed && nowMs() - gS.begun < kOpenTimeout && packet.mType == SharedTypes::Legacy::ContainerType::Container) {
            gS.phase       = Phase::Open;
            gS.containerId = packet.mContainerId;
            gS.type        = packet.mType;
            gS.pos         = packet.mPos;
            gS.owner       = packet.mEntityUniqueID;
            return; // no screen
        }
    } catch (...) {}
    origin(source, packet);
}

LL_TYPE_INSTANCE_HOOK(SilentContentHook, ll::memory::HookPriority::Normal, LegacyClientNetworkHandler, &LegacyClientNetworkHandler::$handle, void, NetworkIdentifier const& source, InventoryContentPacket const& packet) {
    bool consumed = false;
    try {
        if (gS.phase == Phase::Open && gS.containerId == packet.mInventoryId) {
            gS.slots.clear();
            int index = 0;
            for (auto const& desc : *packet.mSlots) {
                if (index >= 108) break;
                if (desc.mStackSize > 0 && desc.mImpl && desc.mImpl->isValid()) {
                    Source s;
                    s.slot     = index;
                    s.count    = desc.mStackSize;
                    s.id       = desc.mImpl->getFullName();
                    s.aux      = desc.mImpl->getItem().mAuxValue;
                    s.userData = desc.mUserDataBuffer.get();
                    s.net      = desc.mNetIdVariant.get();
                    gS.slots.push_back(std::move(s));
                }
                ++index;
            }
            auto client = ll::service::getClientInstance();
            auto* local = client ? client->getLocalPlayer() : nullptr;
            if (local && !plan(*local).empty()) {
                gS.phase = Phase::Ready;
                consumed = true;
            } else {
                // nothing to restock: open the container normally after all
                logger().info("tweakAutoRestockInventory: nothing to restock, opening the container");
                auto open  = MinecraftPackets::createPacket(MinecraftPacketIds::ContainerOpen);
                auto saved    = gS;
                gS            = Session{};
                gBypassUntil  = nowMs() + 1500; // the replayed open must not be taken again
                if (open) {
                    auto& o           = static_cast<ContainerOpenPacket&>(*open);
                    o.mContainerId    = saved.containerId;
                    o.mType           = saved.type;
                    o.mPos            = saved.pos;
                    o.mEntityUniqueID = saved.owner;
                    this->handle(source, o); // through SilentOpenHook (now idle) to the game
                }
            }
        }
    } catch (...) {}
    if (!consumed) origin(source, packet);
}

LL_TYPE_INSTANCE_HOOK(SilentSlotHook, ll::memory::HookPriority::Normal, LegacyClientNetworkHandler, &LegacyClientNetworkHandler::$handle, void, NetworkIdentifier const& source, InventorySlotPacket const& packet) {
    if (gS.phase != Phase::Idle && gS.containerId != ContainerID::None && gS.containerId == packet.mInventoryId) return;
    origin(source, packet);
}

LL_TYPE_INSTANCE_HOOK(SilentResponseHook, ll::memory::HookPriority::Normal, ClientNetworkHandler, &ClientNetworkHandler::$handle, void, NetworkIdentifier const& source, ItemStackResponsePacket const& packet) {
    try {
        if (gSwap.pending && !gSwap.answered) {
            for (auto const& resp : *packet.mResponses) {
                if (resp.mClientRequestId->mRawId != gSwap.requestRaw) continue;
                gSwap.answered = true;
                gSwap.accepted = resp.mResult == ItemStackNetResult::Success;
                for (auto const& c : *resp.mContainers) {
                    for (auto const& slot : *c.mSlots) {
                        gSwap.results.push_back({static_cast<int>(slot.mSlot), static_cast<int>(slot.mAmount), slot.mItemStackNetId->mRawId});
                    }
                }
            }
        }
        if (gS.phase == Phase::Waiting) {
            for (auto const& resp : *packet.mResponses) {
                if (resp.mClientRequestId->mRawId != gS.requestRaw) continue;
                if (resp.mResult != ItemStackNetResult::Success) {
                    logger().info("tweakAutoRestockInventory: the server refused the request ({})", static_cast<int>(static_cast<ItemStackNetResult>(resp.mResult)));
                    gS.phase = Phase::Closing;
                    break;
                }
                for (auto const& c : *resp.mContainers) {
                    auto n = c.mFullContainerName->mName;
                    if (n != ContainerEnumName::CombinedHotbarAndInventoryContainer && n != ContainerEnumName::HotbarContainer
                        && n != ContainerEnumName::InventoryContainer)
                        continue;
                    for (auto const& slot : *c.mSlots) {
                        gS.results.push_back({static_cast<int>(slot.mSlot), static_cast<int>(slot.mAmount), slot.mItemStackNetId->mRawId});
                    }
                }
                gS.phase = Phase::Apply;
                break;
            }
        }
    } catch (...) {}
    origin(source, packet);
}

void swapTick(LocalPlayer* local) {
    if (!gSwap.pending) return;
    if (gSwap.answered) {
        if (gSwap.accepted && local) applySwap(*local);
        gSwap.state   = gSwap.accepted ? 0 : -1;
        gSwap.pending = false;
        logger().info("AmaTweaks: slot swap {} <-> {} {}", gSwap.a, gSwap.b, gSwap.accepted ? "done" : "refused");
    } else if (nowMs() - gSwap.sent > kRequestTimeout) {
        gSwap.state   = -1;
        gSwap.pending = false;
    }
}

void onTick(ll::event::ClientLevelTickEvent&) {
    try {
        if (GetAsyncKeyState(VK_RBUTTON) & 0x8000) gLastUseClick = nowMs();
        {
            auto client = ll::service::getClientInstance();
            swapTick(client ? client->getLocalPlayer() : nullptr);
        }
        if (gS.phase == Phase::Idle) return;
        auto now    = nowMs();
        auto client = ll::service::getClientInstance();
        auto* local = client ? client->getLocalPlayer() : nullptr;
        if (!local) {
            gS = Session{};
            return;
        }
        if (now - gS.begun > kMaxSession) return finish("time limit");
        switch (gS.phase) {
        case Phase::Armed:
            if (now - gS.begun > kOpenTimeout) gS = Session{}; // the container never opened
            return;
        case Phase::Open:
            if (now - gS.begun > kContentTimeout) finish("no contents");
            return;
        case Phase::Ready:
            if (!sendBatch(*local)) finish("restocked");
            return;
        case Phase::Waiting:
            if (now - gS.sent > kRequestTimeout) finish("no response");
            return;
        case Phase::Apply:
            applyResults(*local);
            gS.phase = Phase::Ready; // more stacks to top up from other container stacks?
            return;
        case Phase::Closing:
            finish("refused");
            return;
        default:
            return;
        }
    } catch (...) {
        finish("error");
    }
}

ll::event::ListenerPtr gTick;
bool                   gInstalled = false;

} // namespace

bool requestSwap(int a, int b) {
    try {
        if (gSwap.pending || gS.phase != Phase::Idle || a == b) return false;
        auto client = ll::service::getClientInstance();
        auto* local = client ? client->getLocalPlayer() : nullptr;
        if (!local) return false;
        auto& inv    = local->getInventory();
        auto  packet = MinecraftPackets::createPacket(MinecraftPacketIds::ItemStackRequest);
        if (!packet) return false;
        auto& req = static_cast<ItemStackRequestPacket&>(*packet);
        std::vector<ItemStackRequestPacketData::RequestData> requests(1);
        auto&                                                 entry = requests.front();
        ItemStackRequestId                                    id{};
        id.clientInit();
        entry.mClientRequestId = id;
        using Action           = std::remove_reference_t<decltype(*entry.mActions)>::value_type;
        std::vector<Action> actions(1);
        auto&               swap = actions[0].emplace<ItemStackRequestCereal::SwapActionData>();
        for (auto [slotInfo, slot] : {std::pair{&*swap.mSource, a}, std::pair{&*swap.mDestination, b}}) {
            slotInfo->mFullContainerName->mName      = ContainerEnumName::CombinedHotbarAndInventoryContainer;
            slotInfo->mFullContainerName->mDynamicId = std::nullopt;
            slotInfo->mSlot                          = static_cast<uchar>(slot);
            slotInfo->mNetIdVariant                  = inv.getItem(slot).mNetIdVariant.get();
        }
        entry.mActions->swap(actions);
        req.mRequests->swap(requests);
        gSwap            = Swap{};
        gSwap.pending    = true;
        gSwap.a          = a;
        gSwap.b          = b;
        gSwap.requestRaw = id.mRawId;
        gSwap.sent       = nowMs();
        gSwap.state      = 1;
        client->getPacketSender().sendToServer(*packet);
        return true;
    } catch (...) {
        return false;
    }
}

int swapState() {
    int st = gSwap.state;
    if (st == -1) gSwap.state = 0;
    return st;
}

bool install() {
    if (gInstalled) return true;
    int failed = 0;
    failed += ArmUseHook::hook(true) != 0;
    failed += ArmSurvivalUseHook::hook(true) != 0;
    failed += SilentOpenHook::hook(true) != 0;
    failed += ArmPacketHook::hook(true) != 0;
    failed += SilentContentHook::hook(true) != 0;
    failed += SilentSlotHook::hook(true) != 0;
    failed += SilentResponseHook::hook(true) != 0;
    gTick      = ll::event::EventBus::getInstance().emplaceListener<ll::event::ClientLevelTickEvent>(onTick);
    gInstalled = true;
    if (failed) logger().warn("tweakAutoRestockInventory: {} silent restock hooks failed", failed);
    return failed == 0;
}

void uninstall() {
    if (!gInstalled) return;
    if (gTick) ll::event::EventBus::getInstance().removeListener(gTick);
    gTick.reset();
    ArmUseHook::unhook(true);
    ArmSurvivalUseHook::unhook(true);
    SilentOpenHook::unhook(true);
    ArmPacketHook::unhook(true);
    SilentContentHook::unhook(true);
    SilentSlotHook::unhook(true);
    SilentResponseHook::unhook(true);
    gInstalled = false;
}

} // namespace item_scroller::silent
