// Item Scroller for LeviLamina (Minecraft Bedrock client).
//
// Threading model
//   * Mouse / key events arrive on the window thread. They decide whether to
//     swallow the input (from atomics and a hotkey snapshot) and push an Event.
//   * Slot-hover hooks, the screen tick and UI rendering run on the client (UI)
//     thread. The tick drains the queue in order and moves items through the
//     vanilla client-prediction API, so vanilla builds and sends the
//     ItemStackRequest packets itself.

#include "Scroller.h"

#include "Config.h"
#include "Crafting.h"
#include "HarnessLink.h"
#include "Hotkey.h"
#include "MenuLink.h"
#include "Lang.h"
#include "Inv.h"
#include "ItemRequest.h"
#include "Overlay.h"
#include "Movement.h"
#include "Suppress.h"
#include "Trading.h"
#include "ShulkerHint.h"
#include "NameTags.h"
#include "Tweaks.h"
#include "Ama.h"
#include "SilentRestock.h"
#include "NetSync.h"
#include "mod/ItemScrollerMod.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <deque>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <Windows.h>

#include "ll/api/event/EventBus.h"
#include "ll/api/event/ListenerBase.h"
#include "ll/api/event/client/ClientExitLevelEvent.h"
#include "ll/api/event/client/ClientJoinLevelEvent.h"
#include "ll/api/event/input/KeyInputEvent.h"
#include "ll/api/event/input/MouseInputEvent.h"
#include "ll/api/memory/Hook.h"
#include "ll/api/service/TargetedBedrock.h"

#include "mc/client/game/ClientInstance.h"
#include "mc/client/gui/DirtyFlag.h"
#include "mc/client/gui/GuiData.h"
#include "mc/client/gui/ViewRequest.h"
#include "mc/client/gui/screens/controllers/ContainerScreenController.h"
#include "mc/client/gui/screens/controllers/CraftingScreenController.h"
#include "mc/client/gui/screens/controllers/FurnaceScreenController.h"
#include "mc/client/gui/screens/controllers/Trade2ScreenController.h"
#include "mc/deps/input/HIDController.h"
#include "mc/deps/input/MouseAction.h"
#include "mc/world/actor/player/Player.h"
#include "mc/world/containers/managers/controllers/ContainerManagerController.h"
#include "mc/world/item/ItemStack.h"
#include "mc/world/level/Level.h"
#include "mc/world/level/storage/LevelData.h"

namespace item_scroller::scroller {

namespace {

// ---------------------------------------------------------------------------
// Types
// ---------------------------------------------------------------------------

enum class Gesture {
    None,
    MoveStacks,
    MoveLeaveOne,
    MoveMatching,
    MoveOne,
    MoveEverything,
    DropLeaveOne,
    DropSingle,
    DropStacks,
    WsLeaveOne,
    WsMatching,
    WsSingle,
    WsStacks,
};

enum class WheelMode { Single, Stack, Matching, Everything };

enum class EventKind {
    ButtonDown,
    ButtonUp,
    Wheel,
    Visit,
    Hotkey,
    StoreRecipe,
    RecipeClick,
    RecipeScroll,
    RecipeKey,
    TradeMiddle,
    TradeRight,
    RightClickCraft,
    ShiftPlace,
};

struct Event {
    EventKind   kind;
    int         button  = 0;
    int         value   = 0; // wheel dir / key / recipe id / action id / row
    int         value2  = 0; // tier / ws direction
    Gesture     gesture = Gesture::None;
    WheelMode   mode    = WheelMode::Single;
    bool        shift   = false;
    bool        flag    = false;
    std::string collection;
    int         index = -1;
};

enum class JobType {
    AutoPlaceAll,
    AutoPlaceOne,
    AutoPlaceLeaveOne,
    PullOne,
    PullFill,
    DropOne,
    DropAll,
    DropLeaveOne,
    VertOne,
    VertAll,
    VertLeaveOne,
};

struct Job {
    JobType type;
    Slot    slot;
    int     dir = 0; // vertical moves: -1 up, +1 down
};

// ---------------------------------------------------------------------------
// Shared state
// ---------------------------------------------------------------------------

std::mutex        gQueueMutex;
std::deque<Event> gEvents;

std::atomic<bool> gScreenOpen{false};
std::atomic<bool> gHovering{false};
std::atomic<bool> gHoverCraftOutput{false};
std::atomic<bool> gHoverTradeOutput{false};
std::atomic<bool> gHoverEmpty{true};
std::atomic<bool> gCursorEmpty{true};
std::atomic<bool> gCraftingScreen{false};
std::atomic<bool> gTradeScreen{false};
std::atomic<int>  gOwnedButtons{0}; // window thread: buttons whose press we swallowed
std::atomic<int>  gQueued{0};

// UI thread only
ContainerScreenController* gActive = nullptr;
std::deque<Job>            gJobs;
Gesture                    gDragGesture = Gesture::None;
int                        gDragDir     = 0;
std::set<Slot>             gDragVisited;
Slot                       gLastVisit;
thread_local int           gTickDepth = 0;

ll::event::ListenerPtr gMouseListener, gKeyListener, gRenderListener, gJoinListener, gExitListener;

void push(Event ev) {
    std::lock_guard lock(gQueueMutex);
    if (gEvents.size() > 4096) gEvents.pop_front();
    gEvents.push_back(std::move(ev));
}

void chat(std::string const& msg) {
    try {
        if (auto client = ll::service::getClientInstance()) client->getGuiData()->displayClientMessage(msg, std::nullopt, false);
    } catch (...) {}
}

// ---------------------------------------------------------------------------
// Vertical regions (W / S moves): top -> bottom
// ---------------------------------------------------------------------------

std::vector<std::vector<std::string>> regions(ContainerManagerController& mgr) {
    std::vector<std::vector<std::string>> out;
    for (auto& n : inv::collectionNames(mgr)) {
        if (inv::isExcluded(n) || inv::isPlayerCollection(n) || n == inv::kCraftGrid || n.starts_with("trade")) continue;
        out.push_back({n});
    }
    if (inv::has(mgr, "inventory_items")) out.push_back({"inventory_items"});
    if (inv::has(mgr, "hotbar_items")) out.push_back({"hotbar_items"});
    if (!inv::has(mgr, "inventory_items") && inv::has(mgr, "combined_hotbar_and_inventory_items")) {
        out.push_back({"combined_hotbar_and_inventory_items"});
    }
    return out;
}

int regionOf(std::vector<std::vector<std::string>> const& rs, std::string const& coll) {
    for (size_t i = 0; i < rs.size(); ++i) {
        if (std::find(rs[i].begin(), rs[i].end(), coll) != rs[i].end()) return static_cast<int>(i);
    }
    return -1;
}

// Is there another inventory drawn above this slot? (non-player inventories sit on top)
bool inventoryExistsAbove(ContainerManagerController& mgr, Slot const& slot) {
    if (!inv::isPlayerCollection(slot.collection)) return false;
    return !inv::outsideGroup(mgr, "player").empty();
}

// ---------------------------------------------------------------------------
// Jobs (UI thread)
// ---------------------------------------------------------------------------

int runJob(Ctx& ctx, Job& job, int budget) {
    auto const* stack = inv::stackAt(ctx.mgr, job.slot);
    switch (job.type) {
    case JobType::AutoPlaceAll:
        if (!stack) return 0;
        inv::autoPlace(ctx, job.slot, stack->mCount);
        return 1;
    case JobType::AutoPlaceOne:
        if (!stack) return 0;
        inv::autoPlace(ctx, job.slot, 1);
        return 1;
    case JobType::AutoPlaceLeaveOne:
        if (!stack || stack->mCount <= 1) return 0;
        inv::autoPlace(ctx, job.slot, stack->mCount - 1);
        return 1;
    case JobType::DropOne:
        if (!stack) return 0;
        inv::drop(ctx, job.slot, true);
        return 1;
    case JobType::DropAll:
        if (!stack) return 0;
        inv::drop(ctx, job.slot, false);
        return 1;
    case JobType::DropLeaveOne: {
        int used = 0;
        while (used < budget) {
            auto const* cur = inv::stackAt(ctx.mgr, job.slot);
            if (!cur || cur->mCount <= 1) break;
            inv::drop(ctx, job.slot, true);
            ++used;
        }
        return used;
    }
    case JobType::PullOne:
    case JobType::PullFill: {
        if (!stack) return 0;
        int amount = job.type == JobType::PullOne ? 1 : static_cast<int>(stack->getMaxStackSize()) - stack->mCount;
        if (amount <= 0) return 0;
        auto key = inv::keyOf(*stack, ItemKey::Data::Same);
        return inv::pullInto(ctx, job.slot, key, amount, inv::outsideGroup(ctx.mgr, inv::groupOf(job.slot.collection)), budget);
    }
    case JobType::VertOne:
    case JobType::VertAll:
    case JobType::VertLeaveOne: {
        if (!stack) return 0;
        auto rs   = regions(ctx.mgr);
        int  from = regionOf(rs, job.slot.collection);
        int  to   = from + job.dir;
        if (from < 0 || job.dir == 0 || to < 0 || to >= static_cast<int>(rs.size())) return 0;
        int amount = job.type == JobType::VertOne ? 1 : job.type == JobType::VertAll ? stack->mCount : stack->mCount - 1;
        if (amount <= 0) return 0;
        return inv::moveInto(ctx, job.slot, amount, rs[static_cast<size_t>(to)], budget);
    }
    }
    return 0;
}

void enqueue(JobType type, Slot const& slot, int dir = 0) { gJobs.push_back({type, slot, dir}); }

void enqueueAll(Ctx& ctx, std::vector<std::string> const& collections, ItemStackBase const* like, JobType type, int dir = 0) {
    std::optional<ItemKey> key;
    if (like) key = inv::keyOf(*like, ItemKey::Data::Same);
    for (auto const& c : collections) {
        int size = ctx.mgr.getContainerSize(c);
        for (int i = 0; i < size; ++i) {
            Slot        slot{c, i};
            auto const* stack = inv::stackAt(ctx.mgr, slot);
            if (!stack || (key && !inv::matches(*stack, *key))) continue;
            enqueue(type, slot, dir);
        }
    }
}

// ---------------------------------------------------------------------------
// Gestures / wheel (UI thread)
// ---------------------------------------------------------------------------

void applyGesture(Ctx& ctx, Gesture g, Slot const& slot, int dir) {
    if (!slot.valid() || inv::isExcluded(slot.collection) || !gDragVisited.insert(slot).second) return;
    auto const* stack = inv::stackAt(ctx.mgr, slot);
    auto        group = inv::groupOf(slot.collection);
    switch (g) {
    case Gesture::MoveStacks:
        enqueue(JobType::AutoPlaceAll, slot);
        break;
    case Gesture::MoveOne:
        enqueue(JobType::AutoPlaceOne, slot);
        break;
    case Gesture::MoveLeaveOne:
        enqueue(JobType::AutoPlaceLeaveOne, slot);
        break;
    case Gesture::MoveMatching:
        if (stack) enqueueAll(ctx, inv::inGroup(ctx.mgr, group), stack, JobType::AutoPlaceAll);
        break;
    case Gesture::MoveEverything:
        enqueueAll(ctx, inv::inGroup(ctx.mgr, group), nullptr, JobType::AutoPlaceAll);
        break;
    case Gesture::DropSingle:
        enqueue(JobType::DropOne, slot);
        break;
    case Gesture::DropStacks:
        enqueue(JobType::DropAll, slot);
        break;
    case Gesture::DropLeaveOne:
        enqueue(JobType::DropLeaveOne, slot);
        break;
    case Gesture::WsSingle:
        enqueue(JobType::VertOne, slot, dir);
        break;
    case Gesture::WsStacks:
        enqueue(JobType::VertAll, slot, dir);
        break;
    case Gesture::WsLeaveOne:
        enqueue(JobType::VertLeaveOne, slot, dir);
        break;
    case Gesture::WsMatching:
        if (stack) enqueueAll(ctx, {slot.collection}, stack, JobType::VertAll, dir);
        break;
    case Gesture::None:
        break;
    }
}

void handleWheel(Ctx& ctx, Slot const& slot, int dir, WheelMode mode) {
    if (!slot.valid()) return;
    bool up          = dir > 0;
    bool moveToOther = up;
    if (on(opt::useSlotPositionAwareScrollDirection)) moveToOther = inventoryExistsAbove(ctx.mgr, slot) == up;
    bool reverse = mode == WheelMode::Single ? on(opt::reverseScrollDirectionSingle) : on(opt::reverseScrollDirectionStacks);
    if (reverse) moveToOther = !moveToOther;

    if (slot.collection == inv::kCraftOutput) {
        if (on(opt::enableCraftingFeatures)) {
            crafting::scrollOverOutput(ctx, moveToOther, mode == WheelMode::Stack, mode == WheelMode::Everything);
        }
        return;
    }
    if (slot.collection == inv::kTradeOut) {
        if (on(opt::enableScrollingVillager)) trading::scrollOverOutput(ctx, moveToOther, mode == WheelMode::Stack);
        return;
    }
    if (inv::isExcluded(slot.collection)) return;
    auto        group = inv::groupOf(slot.collection);
    auto const* stack = inv::stackAt(ctx.mgr, slot);

    switch (mode) {
    case WheelMode::Everything:
        if (!on(opt::enableScrollingEverything)) return;
        if (moveToOther) enqueueAll(ctx, inv::inGroup(ctx.mgr, group), nullptr, JobType::AutoPlaceAll);
        else enqueueAll(ctx, inv::outsideGroup(ctx.mgr, group), nullptr, JobType::AutoPlaceAll);
        break;
    case WheelMode::Matching:
        if (!on(opt::enableScrollingMatchingStacks) || !stack) return;
        if (moveToOther) enqueueAll(ctx, inv::inGroup(ctx.mgr, group), stack, JobType::AutoPlaceAll);
        else enqueueAll(ctx, inv::outsideGroup(ctx.mgr, group), stack, JobType::AutoPlaceAll);
        break;
    case WheelMode::Stack:
        if (!on(opt::enableScrollingStacks) || !stack) return;
        enqueue(moveToOther ? JobType::AutoPlaceAll : JobType::PullFill, slot);
        break;
    case WheelMode::Single:
        if (!on(opt::enableScrollingSingle) || !stack) return;
        enqueue(moveToOther ? JobType::AutoPlaceOne : JobType::PullOne, slot);
        break;
    }
}

void slotDebug(Ctx& ctx, Slot const& hovered) {
    std::string msg = "Item Scroller: ";
    if (!hovered.valid()) {
        msg += "no slot hovered; collections:";
        for (auto const& c : inv::collectionNames(ctx.mgr)) msg += " " + c + "(" + std::to_string(ctx.mgr.getContainerSize(c)) + ")";
    } else {
        msg += hovered.collection + "[" + std::to_string(hovered.index) + "] ";
        if (auto const* s = inv::stackAt(ctx.mgr, hovered)) {
            msg += s->getTypeName() + ":" + std::to_string(s->getAuxValue()) + " x" + std::to_string(s->mCount);
        } else {
            msg += "<empty>";
        }
    }
    chat(msg);
    ItemScrollerMod::getInstance().getSelf().getLogger().info("{}", msg);
}

// green "ON" / red "OFF"
std::string onOff(bool on) {
    return (on ? "\xC2\xA7" "a" : "\xC2\xA7" "c") + lang::tr(on ? "itemscroller.message.on" : "itemscroller.message.off") + "\xC2\xA7" "r";
}

void handleAction(Ctx& ctx, opt::Id action, Slot const& hovered) {
    switch (action) {
    case opt::toggleModOnOff: {
        auto& o = option(opt::modMainToggle);
        o.b     = !o.b;
        saveConfig();
        // itemscroller.message.toggled_mod_on / _off (InfoUtils.printActionbarMessage)
        tweaks::actionbar(lang::tr("itemscroller.message.toggled_mod", {onOff(o.b)}));
        break;
    }
    case opt::craftEverything:
        crafting::craftEverything(ctx);
        break;
    case opt::massCraft:
        crafting::startMassCraft(ctx);
        break;
    case opt::moveCraftResults:
        crafting::moveCraftResults(ctx);
        break;
    case opt::throwCraftResults:
        crafting::throwCraftResults(ctx);
        break;
    case opt::dropAllMatching:
        if (auto const* stack = inv::stackAt(ctx.mgr, hovered); stack && !inv::isExcluded(hovered.collection)) {
            enqueueAll(ctx, inv::inGroup(ctx.mgr, inv::groupOf(hovered.collection)), stack, JobType::DropAll);
        }
        break;
    case opt::villagerTradeFavorites:
        trading::tradeAllFavorites(ctx);
        break;
    case opt::slotDebug:
        slotDebug(ctx, hovered);
        break;
    case opt::storeRecipe:
        if (hovered.collection == inv::kCraftOutput) crafting::storeToSelection(ctx);
        break;
    default:
        break;
    }
}

void resetState() {
    tweaks::reset();
    gJobs.clear();
    gDragGesture = Gesture::None;
    gDragVisited.clear();
    gLastVisit = {};
    crafting::cancel();
    trading::cancel();
}

// TweakerMore toggle hotkeys: requested on the input thread, applied on the UI thread.
std::atomic<unsigned> gPendingToggles{0};
constexpr std::pair<opt::Id, opt::Id> kToggles[] = {
    {opt::autoCleanContainerToggle, opt::autoCleanContainer},
    {opt::autoFillContainerToggle, opt::autoFillContainer},
    {opt::autoPutBackExistedItemToggle, opt::autoPutBackExistedItem},
    {opt::autoVillagerTradeFavoritesToggle, opt::autoVillagerTradeFavorites},
    // AmaTweaks FeatureToggle hotkeys
    {opt::tweakAutoEatKey, opt::tweakAutoEat},
    {opt::tweakAutoFireworkGlideKey, opt::tweakAutoFireworkGlide},
    {opt::tweakAutoRestockInventoryKey, opt::tweakAutoRestockInventory},
    {opt::tweakCompactScoreboardKey, opt::tweakCompactScoreboard},
    {opt::tweakHoldBackKey, opt::tweakHoldBack},
    {opt::tweakHoldForwardKey, opt::tweakHoldForward},
    {opt::tweakHoldLeftKey, opt::tweakHoldLeft},
    {opt::tweakHoldRightKey, opt::tweakHoldRight},
    {opt::tweakMonoTeamColorKey, opt::tweakMonoTeamColor},
    {opt::tweakPreventBreakingAdjacentPortalKey, opt::tweakPreventBreakingAdjacentPortal},
    {opt::tweakPreventPlacementOnPortalSidesKey, opt::tweakPreventPlacementOnPortalSides},
    {opt::tweakSafeStepProtectionKey, opt::tweakSafeStepProtection},
    {opt::tweakShowOwnNameTagKey, opt::tweakShowOwnNameTag},
};

void applyToggles() {
    unsigned bits = gPendingToggles.exchange(0);
    if (!bits) return;
    for (size_t i = 0; i < std::size(kToggles); ++i) {
        if (!(bits & (1u << i))) continue;
        auto& o = option(kToggles[i].second);
        o.b     = !o.b;
        // malilib InfoUtils.printBooleanConfigToggleMessage: "Toggled %s %s" with the pretty name
        tweaks::actionbar(lang::tr("itemscroller.message.toggled", {tweaks::prettyName(kToggles[i].second), onOff(o.b)}));
    }
    saveConfig();
}

int budgetPerTick() { return on(opt::rateLimitClickPackets) ? num(opt::packetRateLimit) : 64; }

void processTick(ContainerScreenController& s) {
    pollConfigFile();
    std::shared_ptr<ContainerManagerController> mgr = s.mContainerManagerController;
    if (!mgr || mgr->mContainersClosed) {
        resetState();
        return;
    }
    if (gActive != &s) {
        resetState();
        gActive = &s;
    }
    inv::RegistryScope registry; // item names / SNBT / stack copies need the item registry
    inv::ScreenScope   screenScope(&s); // result slots are read through the screen
    Ctx                ctx{s, *mgr};
    gScreenOpen       = true;
    auto hovered      = inv::hovered(s);
    gHovering         = hovered.valid();
    gHoverCraftOutput = hovered.collection == inv::kCraftOutput;
    gHoverTradeOutput = hovered.collection == inv::kTradeOut;
    gHoverEmpty       = inv::stackAt(*mgr, hovered) == nullptr;
    gCursorEmpty      = inv::cursorEmpty(*mgr);
    gCraftingScreen   = crafting::isCraftingScreen(*mgr);
    gTradeScreen      = trading::isTradeScreen(*mgr);

    std::deque<Event> events;
    {
        std::lock_guard lock(gQueueMutex);
        events.swap(gEvents);
    }
    bool modOn = on(opt::modMainToggle);
    for (auto& ev : events) {
        if (ev.kind == EventKind::Hotkey && ev.value == opt::toggleModOnOff) {
            handleAction(ctx, opt::toggleModOnOff, hovered);
            modOn = on(opt::modMainToggle);
            continue;
        }
        if (!modOn) continue;
        bool cursorEmpty = inv::cursorEmpty(*mgr);
        switch (ev.kind) {
        case EventKind::ButtonDown:
            gDragGesture = ev.gesture;
            gDragDir     = ev.value2;
            gDragVisited.clear();
            if (cursorEmpty) applyGesture(ctx, gDragGesture, hovered, gDragDir);
            if (gDragGesture == Gesture::MoveEverything) gDragGesture = Gesture::None;
            gLastVisit = hovered;
            break;
        case EventKind::ButtonUp:
            gDragGesture = Gesture::None;
            gDragVisited.clear();
            break;
        case EventKind::Visit: {
            Slot slot{ev.collection, ev.index};
            if (slot == gLastVisit) break;
            gLastVisit = slot;
            if (gDragGesture != Gesture::None && cursorEmpty) applyGesture(ctx, gDragGesture, slot, gDragDir);
            break;
        }
        case EventKind::Wheel:
            if (cursorEmpty) handleWheel(ctx, hovered, ev.value, ev.mode);
            break;
        case EventKind::Hotkey:
            if (cursorEmpty || ev.value == opt::slotDebug) handleAction(ctx, static_cast<opt::Id>(ev.value), hovered);
            break;
        case EventKind::StoreRecipe:
            if (hovered.collection == inv::kCraftOutput) crafting::storeToSelection(ctx);
            break;
        case EventKind::RecipeClick:
            if (cursorEmpty) crafting::clickRecipe(ctx, ev.value, ev.button, ev.shift, ev.flag);
            break;
        case EventKind::RecipeScroll:
            crafting::scrollSelection(ev.value != 0);
            break;
        case EventKind::RecipeKey:
            crafting::handleSelectionKey(ev.value, ev.shift);
            break;
        case EventKind::TradeMiddle:
            trading::middleClickRow(ctx, ev.value2, ev.value, ev.flag);
            break;
        case EventKind::TradeRight:
            if (cursorEmpty) trading::rightClickRow(ctx, ev.value2, ev.value);
            break;
        case EventKind::RightClickCraft:
            crafting::rightClickCraftOneStack(ctx);
            break;
        case EventKind::ShiftPlace: {
            // enableShiftPlaceItems: place the held stack, then move all matching stacks over
            if (cursorEmpty || !hovered.valid() || inv::stackAt(*mgr, hovered)) break;
            auto const& cursorData = ContainerScreenController::mCursorSlotData();
            Slot        cursor{cursorData.mCollectionName.get(), cursorData.mCollectionIndex};
            if (!cursor.valid()) cursor = {"cursor_items", 0};
            auto const* held = inv::stackAt(*mgr, cursor);
            if (!held) break;
            auto key = inv::keyOf(*held, ItemKey::Data::Same);
            s._handlePlaceAll(hovered.collection, hovered.index);
            for (auto const& c : inv::outsideGroup(*mgr, inv::groupOf(hovered.collection))) {
                int size = mgr->getContainerSize(c);
                for (int i = 0; i < size; ++i) {
                    if (auto const* st = inv::stackAt(*mgr, {c, i}); st && inv::matches(*st, key)) enqueue(JobType::AutoPlaceAll, {c, i});
                }
            }
            break;
        }
        }
    }
    if (!modOn) {
        resetState();
        gQueued = 0;
        return;
    }

    int budget = budgetPerTick();
    while (budget > 0 && !gJobs.empty()) {
        if (mgr->mContainersClosed || !inv::cursorEmpty(*mgr)) {
            gJobs.clear();
            break;
        }
        Job job = gJobs.front();
        gJobs.pop_front();
        budget -= runJob(ctx, job, budget);
    }
    tweaks::tick(ctx);
    if (budget > 0) budget -= crafting::tick(ctx, budget);
    if (budget > 0 && inv::cursorEmpty(*mgr)) budget -= trading::tick(ctx, budget);
    gQueued = static_cast<int>(gJobs.size());
}

void onScreenLeave(ContainerScreenController* s) {
    if (gActive == s || gActive == nullptr) {
        gActive = nullptr;
        resetState();
        gScreenOpen               = false;
        gHovering                 = false;
        gHoverCraftOutput         = false;
        gHoverTradeOutput         = false;
        gCraftingScreen           = false;
        gTradeScreen              = false;
        gCursorEmpty              = true;
        trading::gHoveredRow      = -1;
        overlay::gRecipeViewShown = false;
        overlay::gHoveredRecipe   = -1;
        std::lock_guard lock(gQueueMutex);
        gEvents.clear();
    }
}

void onHover(ContainerScreenController& s, std::string const& collection, int index) {
    gScreenOpen = true;
    gHovering   = true;
    if (gActive != nullptr && gActive != &s) return;
    push({.kind = EventKind::Visit, .collection = collection, .index = index});
}

// ---------------------------------------------------------------------------
// Input (window thread)
// ---------------------------------------------------------------------------

// The config screen needs the OS cursor. Releasing the mouse in the game is not
// enough: ShowCursor is per-thread and the game keeps the cursor clipped, so the
// window thread raises the display counter itself while the screen is open and
// gives back exactly what it added afterwards (as LHolo does for its menu).
int gCursorShows = 0; // window thread only

void syncCursor() {} // the cursor is handled on the game window's thread (Suppress.cpp)

struct GestureKey {
    opt::Id id;
    Gesture gesture;
    int     dir;
};

constexpr GestureKey kGestures[] = {
    {opt::keyMoveEverything, Gesture::MoveEverything, 0},
    {opt::keyDragDropLeaveOne, Gesture::DropLeaveOne, 0},
    {opt::keyDragDropStacks, Gesture::DropStacks, 0},
    {opt::keyDragDropSingle, Gesture::DropSingle, 0},
    {opt::wsMoveUpMatching, Gesture::WsMatching, -1},
    {opt::wsMoveUpStacks, Gesture::WsStacks, -1},
    {opt::wsMoveUpLeaveOne, Gesture::WsLeaveOne, -1},
    {opt::wsMoveUpSingle, Gesture::WsSingle, -1},
    {opt::wsMoveDownMatching, Gesture::WsMatching, 1},
    {opt::wsMoveDownStacks, Gesture::WsStacks, 1},
    {opt::wsMoveDownLeaveOne, Gesture::WsLeaveOne, 1},
    {opt::wsMoveDownSingle, Gesture::WsSingle, 1},
    {opt::keyDragMoveMatching, Gesture::MoveMatching, 0},
    {opt::keyDragMoveLeaveOne, Gesture::MoveLeaveOne, 0},
    {opt::keyDragMoveStacks, Gesture::MoveStacks, 0},
    {opt::keyDragMoveOne, Gesture::MoveOne, 0},
};

void onMouse(ll::event::MouseInputEvent& ev) {
    syncCursor();
    int action = static_cast<unsigned char>(ev.actionButtonId());
    int data   = ev.buttonData();
    int x = ev.x(), y = ev.y();

    // the config screen is modal and owns all mouse input
    if (overlay::gConfigOpen) {
        if (action == MouseAction::ActionWheel) {
            if (data != 0) overlay::configWheel(data > 0 ? 1 : -1, x, y);
        } else if (action == MouseAction::ActionLeft || action == MouseAction::ActionRight || action == MouseAction::ActionMiddle) {
            int button = action == MouseAction::ActionLeft ? 1 : action == MouseAction::ActionRight ? 2 : 3;
            overlay::configMouse(button, data == MouseAction::DataDown, x, y);
        } else if (action == MouseAction::ActionMove) {
            overlay::configMove(x, y);
        }
        ev.cancel();
        return;
    }
    if (!gScreenOpen) return;
    auto hk = hotkeys();
    if (!hk.modOn) return;
    auto held = [&](opt::Id id) { return hotkey::active(hk.combo(id), hk.allowExtra[id]); };

    if (action == MouseAction::ActionWheel) {
        if (data == 0) return;
        if (overlay::gRecipeViewShown) {
            push({.kind = EventKind::RecipeScroll, .value = data < 0 ? 1 : 0}); // wheel down = forward
            ev.cancel();
            return;
        }
        if (!gHovering) return;
        WheelMode mode = held(opt::modifierMoveEverything) ? WheelMode::Everything
                       : held(opt::modifierMoveMatching)   ? WheelMode::Matching
                       : held(opt::modifierMoveStack)      ? WheelMode::Stack
                                                           : WheelMode::Single;
        push({.kind = EventKind::Wheel, .value = data > 0 ? 1 : -1, .mode = mode});
        ev.cancel();
        return;
    }
    if (action != MouseAction::ActionLeft && action != MouseAction::ActionRight && action != MouseAction::ActionMiddle) return;

    int  bit    = action == MouseAction::ActionLeft ? 1 : action == MouseAction::ActionRight ? 2 : 4;
    int  vk     = action == MouseAction::ActionLeft ? VK_LBUTTON : action == MouseAction::ActionRight ? VK_RBUTTON : VK_MBUTTON;
    int  button = action == MouseAction::ActionLeft ? 1 : action == MouseAction::ActionRight ? 2 : 3;
    bool down   = data == MouseAction::DataDown;
    if (!down) {
        if (gOwnedButtons & bit) {
            gOwnedButtons &= ~bit;
            push({.kind = EventKind::ButtonUp, .button = bit});
            ev.cancel();
        }
        return;
    }
    auto own = [&](Event e) {
        gOwnedButtons |= bit;
        push(std::move(e));
        ev.cancel();
    };
    bool shift = hotkey::keyHeld(VK_SHIFT);

    // clicks in the recipe view
    if (overlay::gRecipeViewShown) {
        int id = overlay::gHoveredRecipe;
        if (id >= 0) {
            return own({.kind = EventKind::RecipeClick, .button = button, .value = id, .shift = shift, .flag = hotkey::keyHeld('Q')});
        }
        // storeRecipe (pick block / BUTTON_3) over the output while the view is open
        if (gHoverCraftOutput && (action == MouseAction::ActionMiddle || hotkey::pressedBy(hk.combo(opt::storeRecipe), vk, true))) {
            return own({.kind = EventKind::StoreRecipe});
        }
    }
    // trade list: middle click = favorite, right click = trade everything
    if (gTradeScreen && on(opt::enableVillagerTradeFeatures) && trading::gHoveredRow >= 0 && action != MouseAction::ActionLeft) {
        int tier = trading::gHoveredTier, row = trading::gHoveredRow;
        if (action == MouseAction::ActionMiddle) {
            bool global = hotkey::active(hk.combo(opt::modifierToggleVillagerGlobalFavorite), true, VK_MBUTTON);
            return own({.kind = EventKind::TradeMiddle, .value = row, .value2 = tier, .flag = global});
        }
        return own({.kind = EventKind::TradeRight, .value = row, .value2 = tier});
    }
    if (!gHovering) return;

    // right click on the crafting output: craft up to one stack
    if (action == MouseAction::ActionRight && gHoverCraftOutput && on(opt::enableCraftingFeatures)
        && on(opt::enableRightClickCraftingOneStack) && !shift) {
        return own({.kind = EventKind::RightClickCraft});
    }

    for (auto const& g : kGestures) {
        if (!hotkey::pressedBy(hk.combo(g.id), vk, hk.allowExtra[g.id])) continue;
        if (!gCursorEmpty) {
            if (g.gesture == Gesture::MoveStacks && gHoverEmpty && on(opt::enableShiftPlaceItems)) {
                return own({.kind = EventKind::ShiftPlace});
            }
            return; // vanilla handles clicks with a held stack
        }
        return own({.kind = EventKind::ButtonDown, .button = bit, .value2 = g.dir, .gesture = g.gesture});
    }
}

void onKey(ll::event::KeyInputEvent& ev) {
    syncCursor();
    overlay::gTextFocus = ev.controller().mTextboxIsFocused || ev.controller().mTextboxIsSelected;
    int vk = ev.keyCode();
    hotkey::noteKeyEvent(vk, ev.isDown());
    if (overlay::gConfigOpen) {
        overlay::configKey(vk, ev.isDown());
        ev.cancel();
        return;
    }
    if (!ev.isDown()) return;
    auto hk = hotkeys();

    // TweakerMore toggles work everywhere
    if (!overlay::gTextFocus) {
        for (size_t i = 0; i < std::size(kToggles); ++i) {
            if (hotkey::pressedBy(hk.combo(kToggles[i].first), vk, false)) {
                gPendingToggles |= 1u << i;
                ev.cancel();
                return;
            }
        }
    }

    // openConfigGui: context INGAME (no screen open)
    if (!gScreenOpen && !overlay::gTextFocus && hotkey::pressedBy(hk.combo(opt::openConfigGui), vk, false)) {
        overlay::requestOpenConfig();
        ev.cancel();
        return;
    }
    if (!gScreenOpen || overlay::gTextFocus) return;

    auto fire = [&](opt::Id id) {
        push({.kind = EventKind::Hotkey, .value = id});
        ev.cancel();
        if (id != opt::slotDebug) ItemScrollerMod::getInstance().getSelf().getLogger().info("hotkey {}", option(id).name);
    };
    if (hotkey::pressedBy(hk.combo(opt::toggleModOnOff), vk, false)) return fire(opt::toggleModOnOff);
    if (!hk.modOn) return;

    if (overlay::gRecipeViewShown && ((vk >= '1' && vk <= '9') || (vk >= VK_LEFT && vk <= VK_DOWN))) {
        push({.kind = EventKind::RecipeKey, .value = vk, .shift = hotkey::keyHeld(VK_SHIFT)});
        ev.cancel();
        return;
    }
    auto pressed = [&](opt::Id id) { return hotkey::pressedBy(hk.combo(id), vk, hk.allowExtra[id]); };
    if (on(opt::enableCraftingFeatures)) {
        for (auto id : {opt::craftEverything, opt::massCraft, opt::moveCraftResults, opt::throwCraftResults}) {
            if (pressed(id) && (gCraftingScreen || id == opt::moveCraftResults)) return fire(id);
        }
        if (overlay::gRecipeViewShown && gHoverCraftOutput && pressed(opt::storeRecipe)) return fire(opt::storeRecipe);
    }
    if (on(opt::enableDropkeyDropMatching) && gHovering && pressed(opt::dropAllMatching)) return fire(opt::dropAllMatching);
    if (gTradeScreen && pressed(opt::villagerTradeFavorites)) return fire(opt::villagerTradeFavorites);
    if (pressed(opt::slotDebug)) return fire(opt::slotDebug);
}

void onRender(ll::event::AfterUIRenderEvent& ev) {
    try {
        lang::refresh(option(opt::language).keys);
        harness_link::onFrame();
        if (menu_link::onFrame() && !overlay::gConfigOpen) overlay::requestOpenConfig();
        applyToggles();
        overlay::render(ev, gScreenOpen ? gActive : nullptr, gQueued);
    } catch (...) {}
}

std::string worldNameOf(Player& player) {
    try {
        return player.getLevel().getLevelData().mLevelName.get();
    } catch (...) {
        return {};
    }
}

// ---------------------------------------------------------------------------
// Hooks
// ---------------------------------------------------------------------------

template <class Origin>
ui::DirtyFlag tickWrapper(ContainerScreenController& self, Origin&& origin) {
    ++gTickDepth;
    auto result = origin();
    --gTickDepth;
    if (gTickDepth == 0) {
        try {
            processTick(self);
        } catch (std::exception const& e) {
            static int n = 0;
            if (n++ < 20) ItemScrollerMod::getInstance().getSelf().getLogger().warn("screen tick failed: {}", e.what());
            resetState();
        } catch (...) {
            static int n = 0;
            if (n++ < 20) ItemScrollerMod::getInstance().getSelf().getLogger().warn("screen tick failed (unknown exception)");
            resetState();
        }
    }
    return result;
}

LL_TYPE_INSTANCE_HOOK(ContainerTickHook, ll::memory::HookPriority::Normal, ContainerScreenController, &ContainerScreenController::$tick, ui::DirtyFlag) {
    return tickWrapper(*this, [&] { return origin(); });
}
LL_TYPE_INSTANCE_HOOK(CraftingTickHook, ll::memory::HookPriority::Normal, CraftingScreenController, &CraftingScreenController::$tick, ui::DirtyFlag) {
    return tickWrapper(*this, [&] { return origin(); });
}
LL_TYPE_INSTANCE_HOOK(FurnaceTickHook, ll::memory::HookPriority::Normal, FurnaceScreenController, &FurnaceScreenController::$tick, ui::DirtyFlag) {
    return tickWrapper(*this, [&] { return origin(); });
}
LL_TYPE_INSTANCE_HOOK(Trade2TickHook, ll::memory::HookPriority::Normal, Trade2ScreenController, &Trade2ScreenController::$tick, ui::DirtyFlag) {
    auto result = tickWrapper(*this, [&] { return origin(); });
    if (trading::takeRelayoutRequest()) {
        result = static_cast<ui::DirtyFlag>(
            static_cast<uint>(result) | static_cast<uint>(ui::DirtyFlag::All) | static_cast<uint>(ui::DirtyFlag::LayoutChanged)
        );
    }
    return result;
}

LL_TYPE_INSTANCE_HOOK(
    ContainerHoverHook,
    ll::memory::HookPriority::Normal,
    ContainerScreenController,
    &ContainerScreenController::$_onContainerSlotHovered,
    ui::ViewRequest,
    std::string const& collectionName,
    int                index
) {
    auto result = origin(collectionName, index);
    onHover(*this, collectionName, index);
    return result;
}

LL_TYPE_INSTANCE_HOOK(
    CraftingHoverHook,
    ll::memory::HookPriority::Normal,
    CraftingScreenController,
    &CraftingScreenController::$_onContainerSlotHovered,
    ui::ViewRequest,
    std::string const& collectionName,
    int                index
) {
    auto result = origin(collectionName, index);
    onHover(*this, collectionName, index);
    return result;
}

LL_TYPE_INSTANCE_HOOK(
    ContainerUnhoverHook,
    ll::memory::HookPriority::Normal,
    ContainerScreenController,
    &ContainerScreenController::$_onContainerSlotUnhovered,
    ui::ViewRequest,
    std::string const& collectionName,
    int                index
) {
    auto result       = origin(collectionName, index);
    auto hovered      = inv::hovered(*this);
    gHovering         = hovered.valid();
    gHoverCraftOutput = hovered.collection == inv::kCraftOutput;
    gHoverTradeOutput = hovered.collection == inv::kTradeOut;
    return result;
}

LL_TYPE_INSTANCE_HOOK(ContainerLeaveHook, ll::memory::HookPriority::Normal, ContainerScreenController, &ContainerScreenController::$onLeave, void) {
    onScreenLeave(this);
    suppress::left(this);
    origin();
}
LL_TYPE_INSTANCE_HOOK(Trade2LeaveHook, ll::memory::HookPriority::Normal, Trade2ScreenController, &Trade2ScreenController::$onLeave, void) {
    onScreenLeave(this);
    suppress::left(this);
    origin();
}
LL_TYPE_INSTANCE_HOOK(ContainerDtorHook, ll::memory::HookPriority::Normal, ContainerScreenController, &ContainerScreenController::$dtor, void) {
    onScreenLeave(this);
    trading::screenGone(this);
    suppress::forget(this);
    origin();
}

// enableShiftDropItems: Shift + click outside the window with a held stack drops
// every matching stack. ItemTransferAmount (12 bytes) arrives by address.
uintptr_t dropSelectedTarget() {
    return reinterpret_cast<uintptr_t>(ll::memory::toFuncPtr(&ContainerScreenController::_handleDropSelectedItem));
}

LL_TYPE_INSTANCE_HOOK(DropSelectedHook, ll::memory::HookPriority::Normal, ContainerScreenController, dropSelectedTarget(), void, void const* amount) {
    std::optional<ItemKey> key;
    try {
        if (on(opt::modMainToggle) && on(opt::enableShiftDropItems) && hotkey::keyHeld(VK_SHIFT)) {
            if (auto mgr = mContainerManagerController; mgr && !mgr->mContainersClosed) {
                if (auto const* held = inv::stackAt(*mgr, {"cursor_items", 0})) key = inv::keyOf(*held, ItemKey::Data::Same);
            }
        }
    } catch (...) {}
    origin(amount);
    if (key && gActive == this) {
        if (auto mgr = mContainerManagerController) {
            for (auto const& c : inv::playerCollections(*mgr)) {
                int size = mgr->getContainerSize(c);
                for (int i = 0; i < size; ++i) {
                    if (auto const* s = inv::stackAt(*mgr, {c, i}); s && inv::matches(*s, *key)) enqueue(JobType::DropAll, {c, i});
                }
            }
        }
    }
}

struct HookEntry {
    char const* name;
    int (*hook)(bool);
    bool (*unhook)(bool);
    bool installed = false;
};

std::array<HookEntry, 11> gHooks{
    {
     {"ContainerScreenController::tick", &ContainerTickHook::hook, &ContainerTickHook::unhook},
     {"CraftingScreenController::tick", &CraftingTickHook::hook, &CraftingTickHook::unhook},
     {"FurnaceScreenController::tick", &FurnaceTickHook::hook, &FurnaceTickHook::unhook},
     {"Trade2ScreenController::tick", &Trade2TickHook::hook, &Trade2TickHook::unhook},
     {"ContainerScreenController::_onContainerSlotHovered", &ContainerHoverHook::hook, &ContainerHoverHook::unhook},
     {"CraftingScreenController::_onContainerSlotHovered", &CraftingHoverHook::hook, &CraftingHoverHook::unhook},
     {"ContainerScreenController::_onContainerSlotUnhovered", &ContainerUnhoverHook::hook, &ContainerUnhoverHook::unhook},
     {"ContainerScreenController::onLeave", &ContainerLeaveHook::hook, &ContainerLeaveHook::unhook},
     {"Trade2ScreenController::onLeave", &Trade2LeaveHook::hook, &Trade2LeaveHook::unhook},
     {"ContainerScreenController::~ContainerScreenController", &ContainerDtorHook::hook, &ContainerDtorHook::unhook},
     {"ContainerScreenController::_handleDropSelectedItem (optional)", &DropSelectedHook::hook, &DropSelectedHook::unhook},
     }
};

} // namespace

bool install() {
    auto& logger = ItemScrollerMod::getInstance().getSelf().getLogger();
    bool  ok     = true;
    for (auto& h : gHooks) {
        if (h.installed) continue;
        if (h.hook(true) == 0) {
            h.installed = true;
        } else {
            logger.error("Hook failed: {}", h.name);
            std::string_view name = h.name;
            if (name.starts_with("ContainerScreenController::") && !name.ends_with("(optional)")) ok = false;
        }
    }
    if (!movement::install()) logger.warn("Hook failed: movement carry over auto-processed screens");
    if (!suppress::install()) logger.warn("Hook failed: screen hiding for auto-processed containers");
    if (!tweaks::install()) logger.warn("Hook failed: container contents packet (auto clean / fill timing)");
    if (!ama::install()) logger.warn("Some AmaTweaks hooks failed");
    if (!request::install()) logger.warn("Hook failed: item request answers (containers without a screen, recipe book crafting)");
    if (!silent::install()) logger.warn("Some silent restock hooks failed");
    if (!netsync::install()) logger.warn("Hook failed: inventory request tracking (mass craft pacing)");
    if (!trading::installHooks()) logger.warn("Hook failed: ScreenController::handleEvent (trade row hover fallback)");
    if (!shulker_hint::install()) logger.warn("Hook failed: InventoryItemRenderer::_render (shulker box content hint)");
    if (!name_tags::install()) logger.warn("Hook failed: ActorRenderDispatcher::extractRenderTextObjects (name tags)");

    auto& bus       = ll::event::EventBus::getInstance();
    gMouseListener  = bus.emplaceListener<ll::event::MouseInputEvent>(onMouse);
    gKeyListener    = bus.emplaceListener<ll::event::KeyInputEvent>(onKey);
    gRenderListener = bus.emplaceListener<ll::event::AfterUIRenderEvent>(onRender);
    gJoinListener   = bus.emplaceListener<ll::event::ClientJoinLevelEvent>([](ll::event::ClientJoinLevelEvent& ev) {
        auto name = worldNameOf(ev.player());
        shulker_hint::clear();
        crafting::onWorldJoin(name);
        trading::onWorldJoin(name);
    });
    gExitListener   = bus.emplaceListener<ll::event::ClientExitLevelEvent>([](ll::event::ClientExitLevelEvent&) {
        shulker_hint::clear();
        crafting::onWorldLeave();
        trading::onWorldLeave();
        overlay::closeConfig();
    });
    return ok;
}

ContainerScreenController* activeScreen() { return gActive; }

bool canPress(opt::Id id) {
    return id == opt::openConfigGui || std::any_of(std::begin(kToggles), std::end(kToggles), [id](auto const& t) { return t.first == id; });
}

void press(opt::Id id) {
    if (id == opt::openConfigGui && !gScreenOpen) overlay::requestOpenConfig();
    for (size_t i = 0; i < std::size(kToggles); ++i) {
        if (kToggles[i].first == id) gPendingToggles |= 1u << i;
    }
}

void uninstall() {
    auto& bus = ll::event::EventBus::getInstance();
    for (auto* l : {&gMouseListener, &gKeyListener, &gRenderListener, &gJoinListener, &gExitListener}) {
        if (*l) bus.removeListener(*l);
        l->reset();
    }
    trading::uninstallHooks();
    suppress::uninstall();
    tweaks::uninstall();
    ama::uninstall();
    silent::uninstall();
    request::uninstall();
    netsync::uninstall();
    shulker_hint::uninstall();
    name_tags::uninstall();
    movement::uninstall();
    for (auto it = gHooks.rbegin(); it != gHooks.rend(); ++it) {
        if (it->installed && it->unhook(true)) it->installed = false;
    }
    gActive     = nullptr;
    gScreenOpen = false;
    gHovering   = false;
    resetState();
    crafting::save();
    trading::save();
    std::lock_guard lock(gQueueMutex);
    gEvents.clear();
}

} // namespace item_scroller::scroller
