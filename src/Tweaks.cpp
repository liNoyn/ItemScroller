// TweakerMore (Fallen-Breath) container processors, ported to Bedrock:
// autoCleanContainer (ContainerCleaner) and autoFillContainer (ContainerFiller).

#include "Tweaks.h"

#include "Lang.h"
#include "Config.h"
#include "Crafting.h"
#include "NetSync.h"
#include "Suppress.h"
#include "Trading.h"
#include "mod/ItemScrollerMod.h"

#include <algorithm>
#include <cctype>
#include <atomic>
#include <chrono>
#include <deque>
#include <functional>
#include <map>
#include <optional>
#include <utility>

#include <Windows.h>

#include "ll/api/service/TargetedBedrock.h"

#include "mc/client/game/ClientInstance.h"
#include "mc/client/gui/GuiData.h"
#include "mc/client/gui/screens/controllers/ContainerScreenController.h"
#include "mc/client/player/LocalPlayer.h"
#include "mc/world/containers/managers/controllers/ContainerManagerController.h"
#include "mc/world/item/ItemStack.h"
#include "mc/world/level/BlockSource.h"
#include "mc/world/level/block/Block.h"
#include "mc/deps/shared_types/legacy/ContainerType.h"
#include "mc/client/network/LegacyClientNetworkHandler.h"
#include "mc/network/packet/InventoryContentPacket.h"
#include "mc/world/ContainerID.h"

#include "ll/api/memory/Hook.h"

namespace item_scroller::tweaks {

namespace {

ContainerScreenController* gScreen   = nullptr;
long long                  gOpenedAt = 0;
bool                       gDone     = false;
bool                       gProcessing = false; // a processor's moves are going out
bool                       gRestockChecked = false; // the restock session ran for this screen
long long                  gCloseAt  = -1;
int                        gCloseTries = 0;

// The screen tick runs every frame: wait in real time for the container
// contents to arrive, and never close within the screen's first frames.
// Java processes in AbstractContainerMenu.setAll (the contents packet) and
// closes in the same tick. Bedrock sends the contents right with the open
// packet: process on the first tick that has items, or after a short wait for
// an empty container; leave right after the requests went out.
constexpr long long kEmptyWaitMs  = 60;
constexpr long long kPlayerWaitMs = 250; // an empty inventory needs no waiting beyond this
constexpr long long kCloseAfterMs = 30; // a screen left within its first frames crashes
constexpr long long kSettleMs     = 10;

long long nowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

// Time the contents of an opened container (ids 1..100) last arrived.
std::atomic<long long> gContentsAt{0};

LL_TYPE_INSTANCE_HOOK(
    ContainerContentsHook,
    ll::memory::HookPriority::Normal,
    LegacyClientNetworkHandler,
    &LegacyClientNetworkHandler::$handle,
    void,
    NetworkIdentifier const&      source,
    InventoryContentPacket const& packet
) {
    origin(source, packet);
    try {
        auto id = static_cast<int>(static_cast<signed char>(packet.mInventoryId));
        if (id >= static_cast<int>(ContainerID::First) && id <= static_cast<int>(ContainerID::Last)) gContentsAt = nowMs();
    } catch (...) {}
}
bool gContentsHook = false;

bool isStorage(std::string const& n) {
    for (auto const* part : {"container", "barrel", "shulker", "hopper", "dispenser", "dropper", "chest"}) {
        if (n.find(part) != std::string::npos) return true;
    }
    return false;
}

std::vector<std::string> storageCollections(ContainerManagerController& mgr) {
    std::vector<std::string> out;
    for (auto const& c : inv::outsideGroup(mgr, "player")) {
        if (isStorage(c)) out.push_back(c);
    }
    return out;
}

// The container's title, as the screen shows it (the block's name).
std::string containerTitle(Ctx& ctx) {
    try {
        auto client = ll::service::getClientInstance();
        auto* region = client ? client->getRegion() : nullptr;
        if (region) {
            auto name = region->getBlock(ctx.screen.mBlockPos.get()).buildDescriptionName();
            if (!name.empty()) return name;
        }
    } catch (...) {}
    return "the container";
}

bool isSpectator() {
    try {
        auto client = ll::service::getClientInstance();
        auto* player = client ? client->getLocalPlayer() : nullptr;
        return player && player->isSpectator();
    } catch (...) {
        return false;
    }
}

// The opened block's type ("minecraft:white_shulker_box" ...); Bedrock's container
// collection names do not tell a shulker box from a chest.
std::string openedBlock(Ctx& ctx) {
    try {
        auto client = ll::service::getClientInstance();
        auto* region = client ? client->getRegion() : nullptr;
        if (region) return region->getBlock(ctx.screen.mBlockPos.get()).getTypeName();
    } catch (...) {}
    return {};
}
bool isShulkerBox(Ctx& ctx) { return openedBlock(ctx).find("shulker_box") != std::string::npos; }

bool isEnderChest(Ctx& ctx) {
    try {
        auto client = ll::service::getClientInstance();
        auto* region = client ? client->getRegion() : nullptr;
        if (!region) return false;
        return region->getBlock(ctx.screen.mBlockPos.get()).getTypeName() == "minecraft:ender_chest";
    } catch (...) {
        return false;
    }
}

// AmaTweaks AutoRestockInventory, done the way LHolo's MaterialGrabber takes
// items out of a container: one vanilla auto-place (shift-click) of the needed
// amount from a container slot at a time, each verified (the container slot
// went down and the inventory went up) before the next one 100 ms later; at the
// end the container is closed with LocalPlayer::closeContainerScreen and the
// screen stays undrawn through its exit transition.
struct RestockReceipt {
    Slot      from;
    ItemKey   key;
    int       sourceBefore = 0, inventoryBefore = 0, amount = 0;
    long long since = 0;
};
struct RestockSession {
    bool                                     active = false, finished = false, closeIssued = false;
    long long                                nextAction = 0, closeAt = 0;
    std::optional<RestockReceipt>            pending;
    std::vector<std::pair<std::string, int>> done; // display name, amount
} gRestock;

bool restockAllowed(Ctx& ctx, std::vector<std::string> const& storage) {
    (void)storage;
    if (GetAsyncKeyState(VK_MENU) & 0x8000) return false; // Alt + right click: open it normally
    if (on(opt::inventoryRestockOnlyAllowShulkerBox) && !isShulkerBox(ctx)) return false;
    return !isEnderChest(ctx);
}

// The next transfer: a container stack of a listed item the inventory has a
// non-full stack of; the amount is what the inventory's stacks of it still take.
bool restockNext(Ctx& ctx, std::vector<std::string> const& storage, RestockReceipt& out) {
    auto list    = idList(opt::inventoryRestockList);
    auto players = inv::playerCollections(ctx.mgr);
    for (auto const& c : storage) {
        for (int ci = ctx.mgr.getContainerSize(c) - 1; ci >= 0; --ci) { // from the end, as Java does
            auto const* s = inv::stackAt(ctx.mgr, {c, ci});
            if (!s || std::find(list.begin(), list.end(), s->getTypeName()) == list.end()) continue;
            auto key  = inv::keyOf(*s);
            int  need = 0;
            for (auto const& pc : players) {
                int size = ctx.mgr.getContainerSize(pc);
                for (int pi = 0; pi < size; ++pi) {
                    auto const* mine = inv::stackAt(ctx.mgr, {pc, pi});
                    // Java InventoryUtils.areStacksEqual: the same item with the same data
                    // (a flight 1 rocket is not topped up with flight 3 rockets)
                    if (mine && !mine->isNull() && mine->isStackable(*s))
                        need += std::max(0, static_cast<int>(mine->getMaxStackSize()) - mine->mCount);
                }
            }
            if (need <= 0) continue;
            out.from            = {c, ci};
            out.key             = key;
            out.sourceBefore    = s->mCount;
            out.inventoryBefore = inv::countMatching(ctx.mgr, players, key);
            out.amount          = std::min(need, static_cast<int>(s->mCount));
            return true;
        }
    }
    return false;
}

void restockStep(Ctx& ctx, std::vector<std::string> const& storage) {
    auto now = nowMs();
    if (now < gRestock.nextAction) return;
    auto players = inv::playerCollections(ctx.mgr);
    if (gRestock.pending) { // MaterialGrabber's transfer receipt
        auto const& r         = *gRestock.pending;
        auto const* left      = inv::stackAt(ctx.mgr, r.from);
        bool        reduced   = !left || !inv::matches(*left, r.key) || left->mCount <= r.sourceBefore - r.amount;
        int         have      = inv::countMatching(ctx.mgr, players, r.key);
        bool        increased = have >= r.inventoryBefore + r.amount;
        if (reduced && increased) {
            gRestock.pending.reset();
            gRestock.nextAction = now + 100;
        } else if (now - r.since > 1200) {
            gRestock.finished = true; // no verified receipt: never repeat an ambiguous move
        }
        return;
    }
    RestockReceipt next;
    if (!restockNext(ctx, storage, next)) {
        if (gRestock.done.empty()) {
            ItemScrollerMod::getInstance().getSelf().getLogger().info(
                "tweakAutoRestockInventory: nothing to restock (list: {})",
                option(opt::inventoryRestockList).keys
            );
        }
        gRestock.finished = true;
        return;
    }
    // the name for the message, from the source stack before it moves
    std::string name;
    if (auto const* s = inv::stackAt(ctx.mgr, next.from)) name = inv::displayName(*s);
    ItemScrollerMod::getInstance().getSelf().getLogger().info(
        "tweakAutoRestockInventory: take {} x{} from {}[{}]",
        next.key.type,
        next.amount,
        next.from.collection,
        next.from.index
    );
    ctx.screen._handleAutoPlace(next.amount, next.from.collection, next.from.index);
    next.since       = now;
    gRestock.pending = next;
    auto it = std::find_if(gRestock.done.begin(), gRestock.done.end(), [&](auto const& d) { return d.first == name; });
    if (it != gRestock.done.end()) it->second += next.amount;
    else gRestock.done.emplace_back(name, next.amount);
    gRestock.nextAction = now + 100;
}

// The moves of a processor. They leave a few at a time, each group after the
// server answered the one before: too many in one packet gets the player disconnected.
struct Op {
    Slot slot;
    bool drop = false;
};
std::deque<Op>        gOps;
std::function<void()> gOpsDone; // the message, once all of them went out
long long             gOpsAt = 0;
constexpr int         kDropsPerPacket = 8, kMovesPerPacket = 32;

// true when nothing is left to do
bool runOps(Ctx& ctx) {
    if (!netsync::settled(gOpsAt)) return false;
    int budget = kMovesPerPacket;
    if (on(opt::rateLimitClickPackets)) budget = std::min(budget, num(opt::packetRateLimit));
    bool sent = false;
    while (budget > 0 && !gOps.empty()) {
        auto op = gOps.front();
        gOps.pop_front();
        auto const* st = inv::stackAt(ctx.mgr, op.slot);
        if (!st) continue;
        if (op.drop) inv::drop(ctx, op.slot, false);
        else inv::autoPlace(ctx, op.slot, st->mCount);
        budget -= op.drop ? kMovesPerPacket / kDropsPerPacket : 1;
        sent    = true;
    }
    if (sent) gOpsAt = nowMs();
    if (sent || !gOps.empty()) return false;
    if (gOpsDone) std::exchange(gOpsDone, nullptr)();
    return true;
}

// ContainerCleaner.process
bool clean(Ctx& ctx, std::vector<std::string> const& storage) {
    if (on(opt::autoCleanContainerIgnoreEnderChest) && isEnderChest(ctx)) return false;
    int counter = 0;
    for (auto const& c : storage) {
        int size = ctx.mgr.getContainerSize(c);
        for (int i = 0; i < size; ++i) {
            if (auto const* s = inv::stackAt(ctx.mgr, {c, i}); s && mayClean(s->getTypeName())) {
                gOps.push_back({{c, i}, true});
                ++counter;
            }
        }
    }
    gOpsDone = [counter, title = containerTitle(ctx)] {
        actionbar(lang::tr("itemscroller.message.container_cleaned", {std::to_string(counter), title}));
    };
    return true;
}

// ContainerFiller.process: the item occupying the most inventory slots, if it
// is the only one with that count and reaches autoFillContainerThreshold.
bool fill(Ctx& ctx, std::vector<std::string> const& storage) {
    if (on(opt::autoFillContainerIgnoreEnderChest) && isEnderChest(ctx)) return false;
    auto                       players = inv::playerCollections(ctx.mgr);
    bool                       intoShulker = isShulkerBox(ctx);
    std::map<std::string, int> slots;
    std::map<std::string, ItemKey> keys;
    std::map<std::string, std::string> names;
    for (auto const& c : players) {
        int size = ctx.mgr.getContainerSize(c);
        for (int i = 0; i < size; ++i) {
            if (auto const* s = inv::stackAt(ctx.mgr, {c, i})) {
                auto key = inv::keyOf(*s, ItemKey::Data::Same);
                if (intoShulker && key.type.find("shulker_box") != std::string::npos) continue; // mayPlace
                auto id  = key.type + "#" + std::to_string(key.aux) + "#" + std::to_string(key.dataHash);
                ++slots[id];
                keys[id] = key;
                if (!names.count(id)) names[id] = inv::displayName(*s);
            }
        }
    }
    int                        best = num(opt::autoFillContainerThreshold) - 1;
    std::optional<std::string> bestId;
    for (auto const& [id, count] : slots) {
        if (count > best) {
            best   = count;
            bestId = id;
        } else if (count == best && bestId) {
            bestId.reset(); // not the only most numerous one
        }
    }
    if (!bestId) {
        ItemScrollerMod::getInstance().getSelf().getLogger().info("autoFillContainer: no item for it ({} kinds in the inventory)", slots.size());
        actionbar(lang::tr("itemscroller.message.fill_not_found"));
        // Java leaves the screen open here; this port never shows the screen,
        // so it is closed as well instead of popping up the chest.
        return true;
    }
    auto const& key = keys[*bestId];
    for (auto const& c : players) {
        int size = ctx.mgr.getContainerSize(c);
        for (int i = 0; i < size; ++i) {
            if (auto const* s = inv::stackAt(ctx.mgr, {c, i}); s && inv::matches(*s, key)) {
                gOps.push_back({{c, i}});
            }
        }
    }
    gOpsDone = [&mgr = ctx.mgr, storage, title = containerTitle(ctx), name = names[*bestId]] {
        int used = 0, total = 0;
        for (auto const& c : storage) {
            int size = mgr.getContainerSize(c);
            total += size;
            for (int i = 0; i < size; ++i) used += inv::stackAt(mgr, {c, i}) ? 1 : 0;
        }
        actionbar(filledMessage(title, name, used, total));
    };
    return true;
}

// ContainerItemPutBackProcessor.process: shift-click every inventory stack whose
// item also exists in the container.
bool putBack(Ctx& ctx, std::vector<std::string> const& storage) {
    std::vector<ItemKey> inside;
    for (auto const& c : storage) {
        int size = ctx.mgr.getContainerSize(c);
        for (int i = 0; i < size; ++i) {
            if (auto const* s = inv::stackAt(ctx.mgr, {c, i})) {
                auto key = inv::keyOf(*s, ItemKey::Data::Same);
                if (std::find(inside.begin(), inside.end(), key) == inside.end()) inside.push_back(key);
            }
        }
    }
    std::vector<Slot> from;
    for (auto const& c : inv::playerCollections(ctx.mgr)) {
        int size = ctx.mgr.getContainerSize(c);
        for (int i = 0; i < size; ++i) {
            auto const* s = inv::stackAt(ctx.mgr, {c, i});
            if (!s || std::find(inside.begin(), inside.end(), inv::keyOf(*s, ItemKey::Data::Same)) == inside.end()) continue;
            from.push_back({c, i});
            gOps.push_back({{c, i}});
        }
    }
    gOpsDone = [&mgr = ctx.mgr, from, title = containerTitle(ctx)] {
        int moved = 0;
        for (auto const& slot : from) moved += inv::stackAt(mgr, slot) ? 0 : 1;
        actionbar(putBackMessage(title, moved, static_cast<int>(from.size())));
    };
    return true;
}

} // namespace

void message(std::string const& text) {
    try {
        if (auto client = ll::service::getClientInstance()) client->getGuiData()->displayClientMessage(text, std::nullopt, false);
    } catch (...) {}
}

bool mayClean(std::string const& id) {
    auto listed = [&](opt::Id list) {
        auto l = idList(list);
        return std::find(l.begin(), l.end(), id) != l.end();
    };
    switch (num(opt::autoCleanContainerListType)) {
    case 1: return !listed(opt::autoCleanContainerBlackList);
    case 2: return listed(opt::autoCleanContainerWhiteList);
    default: return true;
    }
}

// tweakermore.impl.autoFillContainer.container_filled, green when full, gold otherwise
std::string filledMessage(std::string const& container, std::string const& item, int used, int total) {
    std::string pct = std::string(used >= total ? "\xC2\xA7" "a" : "\xC2\xA7" "6") + std::to_string(used) + "/" + std::to_string(total) + "\xC2\xA7" "r";
    return lang::tr("itemscroller.message.container_filled", {container, item, pct});
}

// tweakermore.impl.autoPutBackExistedItem.result, green / gold / red as in Java
std::string putBackMessage(std::string const& container, int moved, int matched) {
    char const* color = matched > 0 ? (moved == matched ? "\xC2\xA7" "a" : "\xC2\xA7" "6") : "\xC2\xA7" "c";
    return lang::tr("itemscroller.message.put_back", {std::string(color) + std::to_string(moved) + "/" + std::to_string(matched) + "\xC2\xA7" "r", container});
}

std::string prettyName(opt::Id id) { return lang::tr(std::string("itemscroller.config.name.") + option(id).name); }

void actionbar(std::string const& text) {
    try {
        if (auto client = ll::service::getClientInstance()) client->getGuiData()->setActionBarMessage(text, std::nullopt);
    } catch (...) {}
}

// Leave the screen the way Esc does (ScreenController::leaveScreen); the game then
// closes the container itself. LocalPlayer::closeContainerScreen tore the villager
// screen's data down while it was still being drawn and crashed the game.
bool closeScreen(Ctx& ctx, bool waitForEntered) {
    if (waitForEntered && !suppress::entered(&ctx.screen)) return false;
    try {
        auto client = ll::service::getClientInstance();
        if (!client) return false;
        ctx.screen.leaveScreen(client->getTopScreenName());
    } catch (...) {}
    return true;
}

bool install() {
    if (!gContentsHook) gContentsHook = ContainerContentsHook::hook(true) == 0;
    return gContentsHook;
}

void uninstall() {
    if (gContentsHook && ContainerContentsHook::unhook(true)) gContentsHook = false;
}

void reset() {
    gScreen   = nullptr;
    gOpenedAt = 0;
    gDone       = false;
    gCloseAt    = -1;
    gCloseTries = 0;
    gRestock    = RestockSession{};
    gRestockChecked = false;
    gOps.clear();
    gOpsDone = nullptr;
    gProcessing = false;
}

void tick(Ctx& ctx) {
    if (gScreen != &ctx.screen) {
        reset();
        gScreen   = &ctx.screen;
        gOpenedAt = nowMs();
        ItemScrollerMod::getInstance().getSelf().getLogger().info(
            "autoContainer: screen opened (restock {}, clean {}, fill {}, storage {})",
            on(opt::tweakAutoRestockInventory),
            on(opt::autoCleanContainer),
            on(opt::autoFillContainer),
            storageCollections(ctx.mgr).size()
        );
    }
    // ---- tweakAutoRestockInventory session (LHolo MaterialGrabber) ----
    if (gRestock.active) {
        auto storage = storageCollections(ctx.mgr);
        if (!gRestock.finished) restockStep(ctx, storage);
        if (gRestock.finished && !gRestock.closeIssued) {
            gRestock.active = false;
            if (gRestock.done.empty()) {
                // nothing to restock: the other processors may still run (or the chest shows)
                gRestock.done.clear();
            } else {
                std::string text;
                for (size_t i = 0; i < gRestock.done.size(); ++i) {
                    if (i) text += ", ";
                    text += gRestock.done[i].first + " +\xC2\xA7" "a" + std::to_string(gRestock.done[i].second) + "\xC2\xA7" "r";
                }
                actionbar(lang::tr("itemscroller.message.restocked", {text}));
                if (on(opt::onAutoRestockCloseGui)) {
                    gRestock.active      = true;
                    gRestock.closeIssued = true;
                    gRestock.closeAt     = nowMs();
                    ItemScrollerMod::getInstance().getSelf().getLogger().info("tweakAutoRestockInventory: close request");
                    // as LHolo: ask Bedrock to close the UI and the server container
                    try {
                        auto client = ll::service::getClientInstance();
                        if (auto* player = client ? client->getLocalPlayer() : nullptr) {
                            player->closeContainerScreen(SharedTypes::Legacy::ContainerType::Container);
                        }
                    } catch (...) {}
                    return;
                }
                suppress::reveal(&ctx.screen);
                gDone = true;
                return;
            }
            gRestockChecked = true; // fall through to clean / fill
        } else {
            if (gRestock.closeIssued && nowMs() - gRestock.closeAt > 2400) {
                // never strand the player inside an invisible screen
                gRestock.active = false;
                suppress::reveal(&ctx.screen);
            }
            return;
        }
    }

    if (gProcessing) {
        suppress::keepHidden(&ctx.screen);
        if (!runOps(ctx)) return;
        gProcessing = false;
        gCloseAt    = std::max(nowMs() + kSettleMs, gOpenedAt + kCloseAfterMs);
        return;
    }

    if (gCloseAt >= 0) {
        // Leave right away like Java (no waiting for the opening transition),
        // then again every 150 ms while it is still here. If it never goes, show it.
        if (nowMs() < gCloseAt) return;
        bool entered = suppress::entered(&ctx.screen);
        if (gCloseTries >= 12) {
            if (gCloseTries++ == 12) {
                ItemScrollerMod::getInstance().getSelf().getLogger().warn("autoContainer: the screen did not close, showing it");
                suppress::reveal(&ctx.screen);
            }
            return;
        }
        if (closeScreen(ctx, false)) {
            ++gCloseTries;
            ItemScrollerMod::getInstance().getSelf().getLogger().info(
                "autoContainer: close #{} ({} ms after open, opening transition {})",
                gCloseTries,
                nowMs() - gOpenedAt,
                entered ? "done" : "running"
            );
            gCloseAt = nowMs() + 150;
        }
        return;
    }
    if (gDone) return;
    {
        // Wait for the contents of both sides (Java: AbstractContainerMenu.setAll).
        // Right after the screen opens the player's inventory can still be empty.
        auto hasAny = [&](std::vector<std::string> const& cols) {
            for (auto const& c : cols) {
                int size = ctx.mgr.getContainerSize(c);
                for (int i = 0; i < size; ++i) {
                    if (inv::stackAt(ctx.mgr, {c, i})) return true;
                }
            }
            return false;
        };
        long long age     = nowMs() - gOpenedAt;
        bool      arrived = gContentsAt.load() >= gOpenedAt - 100; // the contents packet came with the open
        if (!arrived && !hasAny(storageCollections(ctx.mgr)) && age < kEmptyWaitMs) return; // not here yet
        ItemScrollerMod::getInstance().getSelf().getLogger().info("autoContainer: contents ready ({} ms, packet {})", age, arrived);
        (void)kPlayerWaitMs; // the player's own inventory is always there
    }
    gDone       = true;
    auto reveal = [&] { suppress::reveal(&ctx.screen); };
    // with onAutoRestockCloseGui on, restocking happens without a screen (SilentRestock.cpp);
    // off, the opened screen is restocked and stays open, as in AmaTweaks
    bool restockOn = on(opt::tweakAutoRestockInventory) && !on(opt::onAutoRestockCloseGui);
    bool processors = on(opt::autoCleanContainer) || on(opt::autoFillContainer) || on(opt::autoPutBackExistedItem);
    if (!processors && !restockOn) return reveal();
    // not the inventory, crafting table or villager screens (ContainerProcessorManager.isInBlackList)
    if (crafting::isCraftingScreen(ctx.mgr) || trading::isTradeScreen(ctx.mgr)) {
        ItemScrollerMod::getInstance().getSelf().getLogger().info("autoContainer: crafting / trade screen, skipped");
        return reveal();
    }
    if (isSpectator()) return reveal(); // ContainerProcessorManager.process skips spectators
    auto storage = storageCollections(ctx.mgr);
    if (storage.empty()) return reveal();

    // AmaTweaks restock first, as its own session over several ticks
    if (restockOn && !gRestockChecked && !restockAllowed(ctx, storage)) {
        ItemScrollerMod::getInstance().getSelf().getLogger().info("tweakAutoRestockInventory: not for this container ({})", openedBlock(ctx));
    }
    if (restockOn && !gRestockChecked && restockAllowed(ctx, storage)) {
        gRestock            = RestockSession{};
        gRestock.active     = true;
        gRestock.nextAction = gOpenedAt + 150; // MaterialGrabber starts 150 ms after open
        ItemScrollerMod::getInstance().getSelf().getLogger().info("tweakAutoRestockInventory: session start ({} ms after open)", nowMs() - gOpenedAt);
        gDone               = false;           // processing continues in the session
        return;
    }
    if (!processors) return reveal();

    // a processor that ran ends the processing (ProcessResult.terminated)
    bool close = false;
    if (on(opt::autoCleanContainer)) close = clean(ctx, storage);
    if (!close && on(opt::autoFillContainer)) close = fill(ctx, storage);
    if (!close && on(opt::autoPutBackExistedItem)) close = putBack(ctx, storage);
    ItemScrollerMod::getInstance().getSelf().getLogger().info("autoContainer: processed {} ms after open", nowMs() - gOpenedAt);
    if (close) gProcessing = true; // close once everything went out
    else reveal();
}

} // namespace item_scroller::tweaks
