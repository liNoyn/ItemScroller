// Containers worked on without a screen: tweakAutoRestockInventory and TweakerMore's
// autoCleanContainer / autoFillContainer / autoPutBackExistedItem.
//
// The technique follows LHolo's client-only material grab (rometet/LHolo,
// "UIを開かない"), written anew here: when the player right-clicks a container
// while one of them applies, the server's ContainerOpen and InventoryContent
// packets are taken by this mod instead of the UI (no screen is created at
// all), the moves go out as ItemStackRequests (ItemRequest.h) and a
// ContainerClose packet ends the session. When there is nothing to restock and
// nothing else is on, the two packets are handed on and the container opens
// normally (AmaTweaks leaves the GUI open then).
#include "SilentRestock.h"

#include "Inv.h"
#include "ItemRequest.h"
#include "Lang.h"
#include "Config.h"
#include "Tweaks.h"
#include "mod/ItemScrollerMod.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <memory>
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
#include "mc/network/packet/ContainerOpenPacket.h"
#include "mc/network/packet/InventoryContentPacket.h"
#include "mc/network/packet/InventorySlotPacket.h"
#include "mc/network/packet/ItemStackRequestPacket.h"
#include "mc/network/packet/ItemStackResponseContainerInfo.h"
#include "mc/network/packet/ItemStackResponseInfo.h"
#include "mc/network/packet/ItemStackResponsePacket.h"
#include "mc/network/packet/ItemStackResponseSlotInfo.h"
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

struct SlotResult {
    int slot = 0, amount = 0, netRaw = 0;
};

constexpr long long kOpenTimeout = 5000, kContentTimeout = 3000, kRequestTimeout = 3500, kMaxSession = 15000;

enum class Phase { Idle, Armed, Open, Ready, Waiting, Closing };
enum class Work { None, Restock, Clean, Fill, PutBack };

struct Session {
    Phase                              phase = Phase::Idle;
    Work                               work  = Work::None;
    bool                               mayRestock = false, mayProcess = false;
    long long                          begun = 0;
    ContainerID                        containerId = ContainerID::None;
    SharedTypes::Legacy::ContainerType type        = SharedTypes::Legacy::ContainerType::Container;
    BlockPos                           pos{};
    ActorUniqueID                      owner{};
    ContainerEnumName                  sourceName = ContainerEnumName::LevelEntityContainer;
    std::string                        block, title;
    std::shared_ptr<request::Batch>    batch;
    std::vector<std::pair<std::string, int>> done; // restocked: name, amount
    std::vector<int>                   from;       // fill / put back: the inventory slots to empty
    std::string                        item;       // fill: its name
    int                                count = 0, queued = 0, packets = 0;
} gS;

// Refused in a row by the server: after two the screen does these jobs until the
// world is left. (One can be bad luck: an item picked up at the same moment.)
int gRefused = 0;

bool listed(std::vector<std::string> const& list, std::string const& id) { return std::find(list.begin(), list.end(), id) != list.end(); }

bool containerBlock(std::string const& id) {
    return id == "minecraft:chest" || id.ends_with("_chest") || id == "minecraft:barrel"
        || (id.starts_with("minecraft:") && id.ends_with("shulker_box"));
}

// An inventory stack (0..35) of a listed item that is not full.
bool hasRestockable(LocalPlayer& player) {
    auto  list = idList(opt::inventoryRestockList);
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

bool processorsOn() { return on(opt::autoCleanContainer) || on(opt::autoFillContainer) || on(opt::autoPutBackExistedItem); }

long long gBypassUntil = 0; // the container is being opened normally: do not arm again

void arm(Player& who, Block const* target, BlockPos const& pos) {
    try {
        if (nowMs() < gBypassUntil) return;
        if (!on(opt::modMainToggle) || !target || gS.phase != Phase::Idle) return;
        // onAutoRestockCloseGui off: the screen stays open, so restocking happens in it (Tweaks.cpp)
        bool restock = on(opt::tweakAutoRestockInventory) && on(opt::onAutoRestockCloseGui)
                    && !(GetAsyncKeyState(VK_MENU) & 0x8000); // Alt + right click: open it normally
        // restocking in the screen comes first there: leave the others to it as well
        bool process = gRefused < 2 && processorsOn() && !(on(opt::tweakAutoRestockInventory) && !on(opt::onAutoRestockCloseGui));
        if (!restock && !process) return;
        auto client = ll::service::getClientInstance();
        auto* local = client ? client->getLocalPlayer() : nullptr;
        // the integrated server has its own Player for the same person
        if (!local || who.getOrCreateUniqueID() != local->getOrCreateUniqueID()) return;
        auto id = target->getTypeName();
        if (!containerBlock(id)) return;
        bool shulker = id.ends_with("shulker_box");
        if (local->isSpectator()) process = false; // ContainerProcessorManager.process skips spectators
        if (restock) {
            char const* why = id == "minecraft:ender_chest"                              ? "ender chest"
                            : on(opt::inventoryRestockOnlyAllowShulkerBox) && !shulker ? "only shulker boxes"
                            : !hasRestockable(*local)                                  ? "no non-full stack of a listed item"
                                                                                       : nullptr;
            if (why) {
                restock = false;
                if (!process) return rejected(why, id);
            }
        }
        if (!restock && !process) return;
        gS            = Session{};
        gS.phase      = Phase::Armed;
        gS.begun      = nowMs();
        gS.mayRestock = restock;
        gS.mayProcess = process;
        gS.block      = id;
        gS.title      = target->buildDescriptionName();
        gS.sourceName = id == "minecraft:barrel" ? ContainerEnumName::BarrelContainer
                      : shulker                  ? ContainerEnumName::ShulkerBoxContainer
                                                 : ContainerEnumName::LevelEntityContainer;
        (void)pos;
        logger().info("silent container: armed on {} (restock {}, processors {})", id, restock, process);
    } catch (...) {}
}

void finish(char const* why, bool ok = true) {
    if (gS.phase == Phase::Idle) return;
    try {
        request::closeContainer(gS.containerId, gS.type);
    } catch (...) {}
    auto s = std::move(gS); // the messages below must not see a running session
    gS     = Session{};
    if (!s.done.empty()) {
        std::string text;
        for (size_t i = 0; i < s.done.size(); ++i) {
            if (i) text += ", ";
            text += s.done[i].first + " +\xC2\xA7" "a" + std::to_string(s.done[i].second) + "\xC2\xA7" "r";
        }
        tweaks::actionbar(lang::tr("itemscroller.message.restocked", {text}));
    } else if (ok && s.batch) {
        if (s.work == Work::Clean) {
            tweaks::actionbar(lang::tr("itemscroller.message.container_cleaned", {std::to_string(s.count), s.title}));
        } else if (s.work == Work::Fill && s.from.empty()) {
            tweaks::actionbar(lang::tr("itemscroller.message.fill_not_found"));
        } else if (s.work == Work::Fill) {
            int used = 0;
            for (int i = 0; i < s.batch->containerSize(); ++i) used += s.batch->at({s.sourceName, i}) ? 1 : 0;
            tweaks::actionbar(tweaks::filledMessage(s.title, s.item, used, s.batch->containerSize()));
        } else if (s.work == Work::PutBack) {
            int moved = 0;
            for (int i : s.from) moved += s.batch->at(request::player(i)) ? 0 : 1;
            tweaks::actionbar(tweaks::putBackMessage(s.title, moved, static_cast<int>(s.from.size())));
        }
    }
    static char const* const names[] = {"none", "restock", "clean", "fill", "put back"};
    logger().info("silent container: {} done ({}, {} packets, {} ms)", names[static_cast<int>(s.work)], why, s.packets, nowMs() - s.begun);
}

std::string nameOf(LocalPlayer& player, int slot) { return inv::displayName(player.getInventory().getItem(slot)); }

// the inventory as the container screen lists it: the hotbar last
std::vector<int> const& inventoryOrder() {
    static std::vector<int> const order = [] {
        std::vector<int> v;
        for (int i = 9; i < 36; ++i) v.push_back(i);
        for (int i = 0; i < 9; ++i) v.push_back(i);
        return v;
    }();
    return order;
}

// Every non-full listed inventory stack takes from one container stack of the
// very same item (same data: rocket flight level). The rest follows next time.
bool queueRestock(LocalPlayer& player) {
    auto& b    = *gS.batch;
    auto  list = idList(opt::inventoryRestockList);
    std::vector<bool> used(static_cast<size_t>(b.containerSize()), false);
    b.begin();
    gS.queued = 0;
    for (int i : inventoryOrder()) {
        auto const* mine = b.at(request::player(i));
        if (!mine || mine->count >= mine->max || !listed(list, mine->ident.id)) continue;
        for (int k = b.containerSize(); k-- > 0;) { // from the end, as AutoRestockInventory does
            auto const* src = b.at({gS.sourceName, k});
            if (!src || used[static_cast<size_t>(k)] || !(src->ident == mine->ident)) continue;
            used[static_cast<size_t>(k)] = true;
            int  n    = std::min(mine->max - mine->count, src->count);
            auto name = nameOf(player, i);
            if (!b.place({gS.sourceName, k}, request::player(i), n)) break;
            auto it = std::find_if(gS.done.begin(), gS.done.end(), [&](auto const& d) { return d.first == name; });
            if (it != gS.done.end()) it->second += n;
            else gS.done.emplace_back(name, n);
            break;
        }
    }
    return b.actions() > 0;
}

// Drops are entities the server has to make: fewer of them per packet than moves.
constexpr int kDropsPerPacket = 27, kMovesPerPacket = 64;

// ContainerCleaner.process
bool queueClean() {
    auto& b = *gS.batch;
    b.begin();
    for (int i = 0; i < b.containerSize() && b.actions() < kDropsPerPacket; ++i) {
        request::Loc at{gS.sourceName, i};
        if (auto const* c = b.at(at); c && tweaks::mayClean(c->ident.id) && b.drop(at, c->count)) ++gS.count;
    }
    return b.actions() > 0;
}

// The inventory slots in gS.from go into the container: onto the same item
// first, then into empty slots (a shift-click).
bool queueStore() {
    auto& b = *gS.batch;
    b.begin();
    for (int i : gS.from) {
        auto from = request::player(i);
        for (int pass = 0; pass < 2; ++pass) {
            for (int k = 0; k < b.containerSize() && b.actions() < kMovesPerPacket; ++k) {
                auto const* mine = b.at(from);
                if (!mine) break;
                request::Loc to{gS.sourceName, k};
                auto const*  there = b.at(to);
                if (pass == 0 ? !there || !(there->ident == mine->ident) || there->count >= mine->max : there != nullptr) continue;
                b.place(from, to, std::min(mine->count, mine->max - (there ? there->count : 0)));
            }
        }
    }
    return b.actions() > 0;
}

// ContainerFiller.process: the item occupying the most inventory slots, if it is
// the only one with that count and reaches autoFillContainerThreshold.
void chooseFill(LocalPlayer& player) {
    bool intoShulker = gS.block.ends_with("shulker_box");
    std::vector<std::pair<request::Ident, std::vector<int>>> kinds;
    for (int i : inventoryOrder()) {
        auto const* c = gS.batch->at(request::player(i));
        if (!c || (intoShulker && c->ident.id.ends_with("shulker_box"))) continue; // mayPlace
        auto it = std::find_if(kinds.begin(), kinds.end(), [&](auto const& k) { return k.first == c->ident; });
        if (it == kinds.end()) kinds.push_back({c->ident, {i}});
        else it->second.push_back(i);
    }
    size_t best = static_cast<size_t>(std::max(1, num(opt::autoFillContainerThreshold))) - 1;
    std::vector<int> const* slots = nullptr;
    for (auto const& [ident, at] : kinds) {
        if (at.size() > best) {
            best  = at.size();
            slots = &at;
        } else if (at.size() == best) {
            slots = nullptr; // not the only most numerous one
        }
    }
    if (!slots) return;
    gS.from = *slots;
    gS.item = nameOf(player, slots->front());
}

// ContainerItemPutBackProcessor.process: every inventory stack whose item, with
// the same data, also exists in the container.
void choosePutBack() {
    auto& b = *gS.batch;
    for (int i : inventoryOrder()) {
        auto const* mine = b.at(request::player(i));
        if (!mine) continue;
        for (int k = 0; k < b.containerSize(); ++k) {
            auto const* there = b.at({gS.sourceName, k});
            if (!there || !(there->ident == mine->ident)) continue;
            gS.from.push_back(i);
            break;
        }
    }
}

bool canRestock() {
    auto& b    = *gS.batch;
    auto  list = idList(opt::inventoryRestockList);
    for (int i : inventoryOrder()) {
        auto const* mine = b.at(request::player(i));
        if (!mine || mine->count >= mine->max || !listed(list, mine->ident.id)) continue;
        for (int k = 0; k < b.containerSize(); ++k) {
            if (auto const* src = b.at({gS.sourceName, k}); src && src->ident == mine->ident) return true;
        }
    }
    return false;
}

// What to do with the contents that just arrived; false = open the container normally.
bool chooseWork(LocalPlayer& player) {
    if (gS.mayRestock) {
        gS.work = Work::Restock;
        if (canRestock()) return true;
    }
    if (!gS.mayProcess) return false;
    // a processor that ran ends the processing (ProcessResult.terminated)
    bool ender = gS.block == "minecraft:ender_chest";
    if (on(opt::autoCleanContainer) && !(ender && on(opt::autoCleanContainerIgnoreEnderChest))) {
        gS.work = Work::Clean;
    } else if (on(opt::autoFillContainer) && !(ender && on(opt::autoFillContainerIgnoreEnderChest))) {
        gS.work = Work::Fill;
        chooseFill(player);
    } else if (on(opt::autoPutBackExistedItem)) {
        gS.work = Work::PutBack;
        choosePutBack();
    } else {
        return false;
    }
    return true;
}

// Sends the next packet of the job; ends the session when nothing is left.
void step(LocalPlayer& player) {
    bool more = gS.work == Work::Restock ? queueRestock(player) : gS.work == Work::Clean ? queueClean() : queueStore();
    if (!more) {
        gS.batch->discard();
        return finish("complete");
    }
    int actions = gS.batch->actions();
    gS.phase    = Phase::Waiting;
    ++gS.packets;
    bool sent = gS.batch->send([](request::Result const& r) {
        if (gS.phase != Phase::Waiting) return;
        if (r.ok) {
            gS.phase = Phase::Ready;
            gRefused = 0;
            // go on at once rather than with the next tick
            auto client = ll::service::getClientInstance();
            if (auto* local = client ? client->getLocalPlayer() : nullptr) step(*local);
            return;
        }
        if (gS.work != Work::Restock) ++gRefused;
        gS.done.clear();
        gS.phase = Phase::Closing;
        logger().warn("silent container: not carried out ({})", r.code);
    });
    if (!sent) return finish("not sent", false);
    logger().info("silent container: packet {} with {} actions", gS.packets, actions);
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
        if (gS.phase == Phase::Idle && (on(opt::tweakAutoRestockInventory) || processorsOn())) {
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
            inv::RegistryScope registry;
            auto client = ll::service::getClientInstance();
            auto* local = client ? client->getLocalPlayer() : nullptr;
            gS.batch    = std::make_shared<request::Batch>();
            gS.batch->loadContainer(gS.sourceName, packet);
            if (local) gS.batch->loadPlayer(*local);
            if (local && chooseWork(*local)) {
                gS.phase = Phase::Ready;
                consumed = true;
            } else {
                // nothing to restock: open the container normally after all
                logger().info("silent container: nothing to do, opening the container");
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
        auto now    = nowMs();
        auto client = ll::service::getClientInstance();
        auto* local = client ? client->getLocalPlayer() : nullptr;
        if (!local) {
            gS       = Session{};
            gRefused = 0; // another world, another server
            return;
        }
        if (gS.phase == Phase::Idle) return;
        if (now - gS.begun > kMaxSession) return finish("time limit", false);
        switch (gS.phase) {
        case Phase::Armed:
            if (now - gS.begun > kOpenTimeout) gS = Session{}; // the container never opened
            return;
        case Phase::Open:
            if (now - gS.begun > kContentTimeout) finish("no contents", false);
            return;
        case Phase::Ready: {
            inv::RegistryScope registry;
            step(*local);
            return;
        }
        case Phase::Closing:
            finish("refused", false);
            return;
        default:
            return;
        }
    } catch (...) {
        finish("error", false);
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
