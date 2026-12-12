#include "Ama.h"

#include "Config.h"
#include "Lang.h"
#include "Inv.h"
#include "SilentRestock.h"
#include "Tweaks.h"
#include "mod/ItemScrollerMod.h"

#include <cmath>
#include <cstring>
#include <optional>
#include <map>
#include <unordered_map>
#include <string>
#include <vector>

#include <Windows.h>

#include "ll/api/event/EventBus.h"
#include "ll/api/event/ListenerBase.h"
#include "ll/api/event/world/ClientLevelTickEvent.h"
#include "ll/api/memory/Hook.h"
#include "ll/api/service/TargetedBedrock.h"

#include "Overlay.h" // UIRenderEvent.h (no include guard of its own)

#include "mc/client/game/ClientInstance.h"
#include "mc/client/gui/CaretMeasureData.h"
#include "mc/client/gui/Font.h"
#include "mc/client/gui/TextAlignment.h"
#include "mc/client/gui/TextMeasureData.h"
#include "mc/client/renderer/screen/MinecraftUIRenderContext.h"
#include "mc/deps/input/RectangleArea.h"
#include "ll/api/memory/Memory.h"
#include "mc/client/gui/screens/ScreenView.h"
#include "mc/client/gui/screens/controllers/HudScreenController.h"
#include "mc/client/gui/screens/controllers/ScoreboardCacheData.h"
#include "mc/client/gui/screens/controllers/ScoreboardScreenController.h"
#include "mc/client/player/LocalPlayer.h"
#include "mc/deps/input/InputHandler.h"
#include "mc/deps/input/enums/FocusImpact.h"
#include "mc/world/ContainerID.h"
#include "mc/world/actor/player/Inventory.h"
#include "mc/world/actor/player/PlayerInventory.h"
#include "mc/world/attribute/AttributeInstance.h"
#include "mc/world/attribute/AttributeInstanceConstRef.h"
#include "mc/world/gamemode/GameMode.h"
#include "mc/world/gamemode/InteractionResult.h"
#include "mc/world/gamemode/SurvivalMode.h"
#include "mc/world/item/Item.h"
#include "mc/world/item/ItemStack.h"
#include "mc/world/level/BlockPos.h"
#include "mc/world/level/BlockSource.h"
#include "mc/world/level/Level.h"
#include "mc/world/level/block/Block.h"
#include "mc/world/phys/HitResult.h"

namespace item_scroller::ama {

namespace {

auto& logger() { return ItemScrollerMod::getInstance().getSelf().getLogger(); }

bool held(int vk) { return (GetAsyncKeyState(vk) & 0x8000) != 0; }

bool gameplay(ClientInstance& client) {
    try {
        auto top = client.getTopScreenName();
        return top.starts_with("hud_screen") || top.starts_with("in_game_play_screen");
    } catch (...) {
        return false;
    }
}

bool isLocal(Player& player) {
    auto client = ll::service::getClientInstance();
    return client && client->getLocalPlayer() == &player;
}

// ---------------------------------------------------------------------------
// The game's own "use" button (button.build_or_interact): its handlers are
// captured when registered and called to press / hold / release it, so eating
// and rocket use go through vanilla input exactly as a right click does.
// ---------------------------------------------------------------------------
using Callback = std::function<void(::FocusImpact, ::IClientInstance&)>;
struct UseButton {
    std::vector<Callback> down, up;
};
std::map<InputHandler*, UseButton> gUse;
bool gWantHold  = false; // auto eat
bool gHeld      = false; // our press is down
int  gPressOnce = 0;     // 1: press this update, 2: release next update

LL_TYPE_INSTANCE_HOOK(
    UseDownHook,
    ll::memory::HookPriority::Normal,
    InputHandler,
    &InputHandler::registerButtonDownHandler,
    void,
    std::string name,
    Callback    handler,
    bool        suspendable
) {
    if (name == "button.build_or_interact" && handler) {
        gUse[this].down.push_back(handler);
        logger().info("AmaTweaks: use button captured ({} handlers)", gUse[this].down.size());
    }
    origin(std::move(name), std::move(handler), suspendable);
}
LL_TYPE_INSTANCE_HOOK(
    UseUpHook,
    ll::memory::HookPriority::Normal,
    InputHandler,
    &InputHandler::registerButtonUpHandler,
    void,
    std::string name,
    Callback    handler,
    bool        suspendable
) {
    if (name == "button.build_or_interact" && handler) gUse[this].up.push_back(handler);
    origin(std::move(name), std::move(handler), suspendable);
}
LL_TYPE_INSTANCE_HOOK(InputDtorHook, ll::memory::HookPriority::Normal, InputHandler, &InputHandler::$dtor, void) {
    gUse.erase(this);
    origin();
}
std::string gLastEatState;
void eatState(std::string const& st) {
    if (st == gLastEatState) return;
    gLastEatState = st;
    logger().info("tweakAutoEat: {}", st);
}

void emit(UseButton& b, bool down, IClientInstance& client) {
    static int logs = 0;
    if (logs++ < 10) logger().info("AmaTweaks: use button {} ({} handlers)", down ? "press" : "release", (down ? b.down : b.up).size());
    auto list = down ? b.down : b.up; // copy: a callback may register more
    for (auto const& cb : list) {
        try {
            cb(FocusImpact::DeactivateFocus, client);
        } catch (...) {}
    }
}
// Presses go out on the native input update.
LL_TYPE_INSTANCE_HOOK(
    InputTickHook,
    ll::memory::HookPriority::Normal,
    InputHandler,
    &InputHandler::tick,
    void,
    IMinecraftGame*                                               game,
    IClientInstance&                                              primary,
    Bedrock::NotNullNonOwnerPtr<ControllerIDtoClientMap> const& map,
    bool                                                          multiple
) {
    origin(game, primary, map, multiple);
    auto it = gUse.find(this);
    if (it == gUse.end()) {
        static bool warned = false;
        if ((gWantHold || gPressOnce) && !warned && gUse.empty()) {
            warned = true;
            logger().warn("AmaTweaks: the use button was not captured; auto eat / firework cannot press it");
        }
        return;
    }
    try {
        if (gPressOnce == 1) {
            emit(it->second, true, primary);
            gPressOnce = 2;
            return;
        }
        if (gPressOnce == 2) {
            emit(it->second, false, primary);
            gPressOnce = 0;
            return;
        }
        if (gWantHold && !gHeld) {
            emit(it->second, true, primary);
            gHeld = true;
        } else if (!gWantHold && gHeld) {
            emit(it->second, false, primary);
            gHeld = false;
        }
    } catch (...) {}
}

// ---------------------------------------------------------------------------
// Blocks and the crosshair
// ---------------------------------------------------------------------------
std::string blockName(BlockSource& region, BlockPos const& p) {
    try {
        return region.getBlock(p).getTypeName();
    } catch (...) {
        return {};
    }
}

// A block that reacts to a right click (BlockTypeEquals.isSneakingInteractionCancel).
bool interactable(std::string const& name) {
    static char const* const parts[] = {"chest", "barrel", "shulker", "door", "gate", "button", "lever", "crafting_table", "furnace",
                                        "smoker", "anvil", "table", "bed", "hopper", "dispenser", "dropper", "beacon", "brewing",
                                        "cauldron", "noteblock", "jukebox", "loom", "grindstone", "stonecutter", "lectern", "bell",
                                        "repeater", "comparator", "daylight", "cake", "composter", "respawn_anchor", "sign",
                                        "crafter", "campfire", "decorated_pot", "bookshelf", "flower_pot", "frame", "beehive",
                                        "bee_nest", "vault", "trial_spawner", "command_block", "structure_block", "jigsaw"};
    for (auto const* p : parts) {
        if (name.find(p) != std::string::npos) return true;
    }
    return false;
}

// Java returns early when the crosshair is on an entity or an interactable block.
bool crosshairFree(ClientInstance& client, LocalPlayer& player) {
    try {
        auto& hit = player.getLevel().getHitResult();
        if (hit.mType == HitResultType::Entity) return false;
        if (hit.mType == HitResultType::Tile) {
            auto* region = client.getRegion();
            if (region && interactable(blockName(*region, hit.mBlock))) return false;
        }
    } catch (...) {}
    return true;
}

// ---------------------------------------------------------------------------
// tweakAutoEat (AutoEat.java), hotbar foods
// ---------------------------------------------------------------------------
bool gEating    = false;
int  gEatBefore = -1;
bool gWarnedInv = false;

float hunger(Player& player) {
    try {
        auto ref = player.getAttribute(Player::HUNGER());
        if (auto const* inst = ref.mPtr) return inst->mCurrentValue;
    } catch (...) {}
    return 20.0f;
}

PlayerInventory* supplies(LocalPlayer& player) {
    PlayerInventory* s = player.mInventory.get();
    return s && s->mSelectedContainerId == ContainerID::Inventory ? s : nullptr;
}

bool isFood(ItemStack const& s) { return !s.isNull() && s.mItem && s.mItem->isFood(); }

// AutoEat.tryToSwap / AutoFireworkGlide: an item outside the hotbar is swapped
// into the configured hotbar slot first (without a screen, SilentRestock.cpp).
enum class Want { None, Eat, Rocket };
struct Pending {
    Want want = Want::None;
    int  slot = -1; // hotbar slot to select once the swap is done
    int  from = -1; // where the item came from (put back)
} gPending;

int gFoodTakenSlot = -1;

void selectSlot(LocalPlayer& player, int slot) {
    if (auto* inv = supplies(player); inv && inv->mSelected != slot) inv->selectSlot(slot, ContainerID::Inventory);
}

// Take `slot`'s item into the hand: hotbar slots are selected, others are
// swapped into `switchable` first. True when the item is in hand now.
bool takeToHand(LocalPlayer& player, int slot, int switchable, Want want) {
    auto* inv = supplies(player);
    if (!inv) return false;
    if (slot < 9) {
        selectSlot(player, slot);
        return true;
    }
    if (!silent::requestSwap(slot, switchable)) return false;
    gPending = {want, switchable, slot};
    return false; // continues when the swap is answered
}

void stopEating(LocalPlayer* player) {
    if (!gEating) return;
    gEating   = false;
    gWantHold = false;
    if (player && gEatBefore >= 0) selectSlot(*player, gEatBefore);
    gEatBefore = -1;
    // autoEatPutBackFood: the food goes back where it was
    if (player && on(opt::autoEatPutBackFood) && gFoodTakenSlot >= 9) silent::requestSwap(gFoodTakenSlot, num(opt::foodSwitchableSlot));
    gFoodTakenSlot = -1;
}

void startEating(LocalPlayer& player, int slot) {
    eatState("eating from slot " + std::to_string(slot));
    gEating   = true;
    gWantHold = true;
    (void)player;
}

void autoEat(ClientInstance& client, LocalPlayer& player) {
    if (!on(opt::tweakAutoEat) || !on(opt::modMainToggle) || !gameplay(client) || player.isCreative() || player.isSpectator()) {
        stopEating(&player);
        return;
    }
    float food = hunger(player);
    bool  need = food <= static_cast<float>(num(opt::autoEatThreshold)) && food < 20.0f;
    if (need && on(opt::glidingAutoEatDisabled) && player.isGliding()) need = false;
    if (need && on(opt::cancelAutoEatWhileDoingAction) && !gEating && (held(VK_LBUTTON) || held(VK_RBUTTON))) need = false;
    if (!need) {
        eatState("idle (food " + std::to_string(static_cast<int>(food)) + ")");
        stopEating(&player);
        return;
    }
    auto* inv = supplies(player);
    if (!inv) return;
    auto& items = player.getInventory();
    if (gEating) {
        if (!isFood(items.getItem(inv->mSelected))) stopEating(&player); // ate the last one
        return;
    }
    if (gPending.want != Want::None) return; // a swap is under way
    if (!crosshairFree(client, player)) {
        eatState("waiting: looking at an entity or an interactable block");
        return;
    }
    // the first food in the inventory, in slot order (hotbar first), as Java does
    int slot = -1;
    for (int i = 0; i < 36 && i < items.getContainerSize() && slot < 0; ++i) {
        if (isFood(items.getItem(i))) slot = i;
    }
    if (slot < 0) {
        eatState("hungry but no food");
        return;
    }
    gEatBefore     = inv->mSelected;
    gFoodTakenSlot = slot;
    if (takeToHand(player, slot, num(opt::foodSwitchableSlot), Want::Eat)) startEating(player, inv->mSelected);
    else eatState("taking food from slot " + std::to_string(slot));
}

int gGlideTicks = 0;

bool isRocket(ItemStack const& s) {
    try {
        return !s.isNull() && s.getTypeName() == "minecraft:firework_rocket";
    } catch (...) {
        return false;
    }
}

// The rocket's flight duration (Fireworks.Flight in its NBT), 0 without one.
int flightOf(ItemStack const& s) {
    try {
        inv::RegistryScope registry; // item NBT needs the item registry
        auto snbt = inv::toSnbt(s);
        auto at   = snbt.find("Flight:");
        if (at == std::string::npos) return 0;
        return std::atoi(snbt.c_str() + at + 7);
    } catch (...) {
        return 0;
    }
}

void useRocket() { gPressOnce = 1; }

void autoGlide(ClientInstance& client, LocalPlayer& player) {
    if (!on(opt::tweakAutoFireworkGlide) || !on(opt::modMainToggle) || !gameplay(client) || !player.isGliding()) {
        gGlideTicks = 0;
        return;
    }
    if (++gGlideTicks % std::max(1, num(opt::autoFireworkUseInterval)) != 0) return;
    auto const& d     = player.getPosDelta();
    float       speed = std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z) * 20.0f; // blocks per second
    if (speed > static_cast<float>(num(opt::autoGlideSpeedThreshold))) return;
    if (gPressOnce || gEating || gPending.want != Want::None) return;
    if (!crosshairFree(client, player)) return;
    auto* inv = supplies(player);
    if (!inv) return;
    auto& items = player.getInventory();
    if (isRocket(items.getItem(inv->mSelected))) { // already in hand
        logger().info("tweakAutoFireworkGlide: {:.1f} b/s, using the rocket in hand", speed);
        useRocket();
        return;
    }
    // the rocket with the longest flight in the main inventory (AutoFireworkGlide)
    int best = 0, target = -1;
    for (int i = 0; i < 36 && i < items.getContainerSize(); ++i) {
        auto const& st = items.getItem(i);
        if (!isRocket(st)) continue;
        int flight = flightOf(st);
        if (flight > best) {
            best   = flight;
            target = i;
        }
    }
    if (target < 0) {
        logger().info("tweakAutoFireworkGlide: slow ({:.1f} b/s) but no rocket with a flight duration", speed);
        return;
    }
    int switchable = num(opt::fireworkSwitchableSlot);
    logger().info("tweakAutoFireworkGlide: {:.1f} b/s, rocket (flight {}) from slot {}", speed, best, target);
    if (target == switchable) {
        selectSlot(player, switchable);
        useRocket();
        return;
    }
    if (silent::requestSwap(target, switchable)) gPending = {Want::Rocket, switchable, target};
}

// A swap for AutoEat / AutoFireworkGlide was answered: carry on.
void pendingTick(LocalPlayer& player) {
    if (gPending.want == Want::None) return;
    int st = silent::swapState();
    if (st == 1) return; // waiting
    auto want = gPending.want;
    int  slot = gPending.slot;
    gPending  = {};
    if (st == -1) {
        logger().info("AmaTweaks: the slot swap was refused");
        if (want == Want::Eat) stopEating(&player);
        return;
    }
    selectSlot(player, slot);
    if (want == Want::Eat) startEating(player, slot);
    else useRocket();
}

void onClientTick(ll::event::ClientLevelTickEvent&) {
    try {
        auto client = ll::service::getClientInstance();
        if (!client) return;
        auto* player = client->getLocalPlayer();
        if (!player) {
            gEating = gWantHold = false;
            return;
        }
        pendingTick(*player);
        autoEat(*client, *player);
        autoGlide(*client, *player);
    } catch (...) {}
}

// ---------------------------------------------------------------------------
// Breaking / placement protections
// ---------------------------------------------------------------------------
BlockPos offset(BlockPos p, int dx, int dy, int dz) { return BlockPos{p.x + dx, p.y + dy, p.z + dz}; }

bool isPortal(BlockSource& r, BlockPos const& p) { return blockName(r, p) == "minecraft:portal"; }

// Bedrock keeps the axis in a block state; it is read from the shape of the
// portal instead: portal neighbours (or the obsidian frame) along X mean an X portal.
bool portalAlongX(BlockSource& r, BlockPos const& p) {
    if (isPortal(r, offset(p, 1, 0, 0)) || isPortal(r, offset(p, -1, 0, 0))) return true;
    if (isPortal(r, offset(p, 0, 0, 1)) || isPortal(r, offset(p, 0, 0, -1))) return false;
    return blockName(r, offset(p, 1, 0, 0)) == "minecraft:obsidian" || blockName(r, offset(p, -1, 0, 0)) == "minecraft:obsidian";
}

// PreventBreakingAdjacentPortal.isThereAdjacentPortal
bool adjacentPortal(BlockSource& r, BlockPos const& p) {
    auto w = offset(p, -1, 0, 0), e = offset(p, 1, 0, 0), n = offset(p, 0, 0, -1), s = offset(p, 0, 0, 1);
    return (isPortal(r, w) && portalAlongX(r, w)) || (isPortal(r, e) && portalAlongX(r, e)) || (isPortal(r, n) && !portalAlongX(r, n))
        || (isPortal(r, s) && !portalAlongX(r, s)) || isPortal(r, offset(p, 0, -1, 0)) || isPortal(r, offset(p, 0, 1, 0));
}

// SafeStepProtection: moving forward or sideways, nothing below the feet breaks.
bool safeStepRefuses(Player& player, BlockPos const& pos) {
    if (!on(opt::tweakSafeStepProtection)) return false;
    bool moving = held('W') || held('A') || held('D') || on(opt::tweakHoldForward) || on(opt::tweakHoldLeft) || on(opt::tweakHoldRight);
    return moving && pos.y < player.getFeetBlockPos().y;
}

std::vector<std::string> idList(opt::Id id) {
    std::vector<std::string> list;
    std::string              part;
    for (char c : option(id).keys + ",") {
        if (c == ',') {
            auto b = part.find_first_not_of(' '), e = part.find_last_not_of(' ');
            if (b != std::string::npos) {
                auto v = part.substr(b, e - b + 1);
                if (v.find(':') == std::string::npos) v = "minecraft:" + v;
                list.push_back(v);
            }
            part.clear();
        } else part += c;
    }
    return list;
}

// UsageRestriction.isAllowed with portalBreakingRestrictionListType (0 none, 1 black, 2 white)
bool portalBreakAllowed(std::string const& block) {
    switch (num(opt::portalBreakingRestrictionListType)) {
    case 1: {
        auto l = idList(opt::portalBreakingRestrictionBlackList);
        return std::find(l.begin(), l.end(), block) == l.end();
    }
    case 2: {
        auto l = idList(opt::portalBreakingRestrictionWhiteList);
        return std::find(l.begin(), l.end(), block) != l.end();
    }
    default:
        return true;
    }
}

long long gLastBreakMessage = 0;
void breakMessage(opt::Id by) {
    auto now = GetTickCount64();
    if (now - gLastBreakMessage < 500) return; // the break is retried every tick
    gLastBreakMessage = now;
    tweaks::actionbar("\xC2\xA7" "c" + lang::tr("itemscroller.message.break_restricted", {tweaks::prettyName(by)}) + "\xC2\xA7" "r");
}

bool breakRefused(Player& player, BlockPos const& pos) {
    try {
        if (!on(opt::modMainToggle) || !isLocal(player)) return false;
        if (safeStepRefuses(player, pos)) {
            breakMessage(opt::tweakSafeStepProtection);
            return true;
        }
        if (on(opt::tweakPreventBreakingAdjacentPortal)) {
            auto client = ll::service::getClientInstance();
            auto* region = client ? client->getRegion() : nullptr;
            if (region && !isPortal(*region, pos) && adjacentPortal(*region, pos) && !portalBreakAllowed(blockName(*region, pos))) {
                breakMessage(opt::tweakPreventBreakingAdjacentPortal);
                return true;
            }
        }
    } catch (...) {}
    return false;
}

BlockPos facePos(BlockPos const& p, uchar face) {
    switch (face) {
    case 0:
        return offset(p, 0, -1, 0);
    case 1:
        return offset(p, 0, 1, 0);
    case 2:
        return offset(p, 0, 0, -1);
    case 3:
        return offset(p, 0, 0, 1);
    case 4:
        return offset(p, -1, 0, 0);
    default:
        return offset(p, 1, 0, 0);
    }
}

// PreventPlacementOnPortalSides.checkNeighbors around the placed block
bool placeRefused(Player& player, ItemStack const& item, BlockPos const& pos, uchar face) {
    try {
        if (!on(opt::modMainToggle) || !on(opt::tweakPreventPlacementOnPortalSides) || !isLocal(player)) return false;
        if (item.isNull() || !item.mBlock) return false; // only block items place blocks
        auto client = ll::service::getClientInstance();
        auto* r     = client ? client->getRegion() : nullptr;
        if (!r) return false;
        if (interactable(blockName(*r, pos)) && !player.isSneaking()) return false; // opens / uses the block instead
        auto p = facePos(pos, face);
        bool hit = (isPortal(*r, offset(p, 0, 0, -1)) && !portalAlongX(*r, offset(p, 0, 0, -1)))
                || (isPortal(*r, offset(p, 0, 0, 1)) && !portalAlongX(*r, offset(p, 0, 0, 1)))
                || (isPortal(*r, offset(p, 1, 0, 0)) && portalAlongX(*r, offset(p, 1, 0, 0)))
                || (isPortal(*r, offset(p, -1, 0, 0)) && portalAlongX(*r, offset(p, -1, 0, 0)))
                || isPortal(*r, offset(p, 0, 1, 0)) || isPortal(*r, offset(p, 0, -1, 0));
        if (hit) tweaks::actionbar("\xC2\xA7" "c" + lang::tr("itemscroller.message.place_restricted", {tweaks::prettyName(opt::tweakPreventPlacementOnPortalSides)}) + "\xC2\xA7" "r");
        return hit;
    } catch (...) {
        return false;
    }
}

ItemStack const& heldIn(Player& p, HandSlot hand) { return hand == HandSlot::Offhand ? p.getOffhandSlot() : p.getSelectedItem(); }

// GameMode and SurvivalMode (its own overrides) both
LL_TYPE_INSTANCE_HOOK(GmStartBreak, ll::memory::HookPriority::Normal, GameMode, &GameMode::$startDestroyBlock, bool, BlockPos const& pos, uchar face, bool& destroyed) {
    if (breakRefused(mPlayer, pos)) {
        destroyed = false;
        return false;
    }
    return origin(pos, face, destroyed);
}
LL_TYPE_INSTANCE_HOOK(GmContinueBreak, ll::memory::HookPriority::Normal, GameMode, &GameMode::$continueDestroyBlock, bool, BlockPos const& pos, uchar face, Vec3 const& playerPos, bool& destroyed) {
    if (breakRefused(mPlayer, pos)) {
        destroyed = false;
        return false;
    }
    return origin(pos, face, playerPos, destroyed);
}
LL_TYPE_INSTANCE_HOOK(GmDestroy, ll::memory::HookPriority::Normal, GameMode, &GameMode::$destroyBlock, bool, BlockPos const& pos, uchar face) {
    if (breakRefused(mPlayer, pos)) return false;
    return origin(pos, face);
}
LL_TYPE_INSTANCE_HOOK(SmStartBreak, ll::memory::HookPriority::Normal, SurvivalMode, &SurvivalMode::$startDestroyBlock, bool, BlockPos const& pos, uchar face, bool& destroyed) {
    if (breakRefused(mPlayer, pos)) {
        destroyed = false;
        return false;
    }
    return origin(pos, face, destroyed);
}
LL_TYPE_INSTANCE_HOOK(SmDestroy, ll::memory::HookPriority::Normal, SurvivalMode, &SurvivalMode::$destroyBlock, bool, BlockPos const& pos, uchar face) {
    if (breakRefused(mPlayer, pos)) return false;
    return origin(pos, face);
}
LL_TYPE_INSTANCE_HOOK(GmUseOn, ll::memory::HookPriority::Normal, GameMode, &GameMode::$useItemOn, InteractionResult, ItemStack& item, BlockPos const& pos, uchar face, Vec3 const& hit, HandSlot hand, Block const* target, bool first) {
    if (placeRefused(mPlayer, item, pos, face)) return InteractionResult{false, false};
    return origin(item, pos, face, hit, hand, target, first);
}
LL_TYPE_INSTANCE_HOOK(SmUseOn, ll::memory::HookPriority::Normal, SurvivalMode, &SurvivalMode::$useItemOn, InteractionResult, ItemStack& item, BlockPos const& pos, uchar face, Vec3 const& hit, HandSlot hand, Block const* target, bool first) {
    if (placeRefused(mPlayer, item, pos, face)) return InteractionResult{false, false};
    return origin(item, pos, face, hit, hand, target, first);
}
LL_TYPE_INSTANCE_HOOK(GmBuild, ll::memory::HookPriority::Normal, GameMode, &GameMode::$buildBlock, bool, BlockPos const& pos, uchar face, HandSlot hand, bool simTick) {
    if (placeRefused(mPlayer, heldIn(mPlayer, hand), pos, face)) return false;
    return origin(pos, face, hand, simTick);
}
LL_TYPE_INSTANCE_HOOK(SmBuild, ll::memory::HookPriority::Normal, SurvivalMode, &SurvivalMode::$buildBlock, bool, BlockPos const& pos, uchar face, HandSlot hand, bool simTick) {
    if (placeRefused(mPlayer, heldIn(mPlayer, hand), pos, face)) return false;
    return origin(pos, face, hand, simTick);
}
LL_TYPE_INSTANCE_HOOK(GmStartBuild, ll::memory::HookPriority::Normal, GameMode, &GameMode::$startBuildBlock, void, BlockPos const& pos, uchar face, HandSlot hand) {
    if (!placeRefused(mPlayer, heldIn(mPlayer, hand), pos, face)) origin(pos, face, hand);
}
LL_TYPE_INSTANCE_HOOK(SmStartBuild, ll::memory::HookPriority::Normal, SurvivalMode, &SurvivalMode::$startBuildBlock, void, BlockPos const& pos, uchar face, HandSlot hand) {
    if (!placeRefused(mPlayer, heldIn(mPlayer, hand), pos, face)) origin(pos, face, hand);
}

// ---------------------------------------------------------------------------
// tweakCompactScoreboard: the sidebar's cached score texts are shortened
// ---------------------------------------------------------------------------
std::string compact(std::string const& s) {
    if (s.empty() || s.size() > 20) return s;
    size_t i = s[0] == '-' ? 1 : 0;
    if (i >= s.size()) return s;
    for (size_t k = i; k < s.size(); ++k) {
        if (s[k] < '0' || s[k] > '9') return s; // not a plain number (already compact, or text)
    }
    long long v = 0;
    try {
        v = std::stoll(s);
    } catch (...) {
        return s;
    }
    long long a = v < 0 ? -v : v;
    if (a < 1000) return s;
    static char const* const units[] = {"K", "M", "B", "T", "Q"};
    double d = static_cast<double>(a);
    int    u = -1;
    while (d >= 1000.0 && u < 4) {
        d /= 1000.0;
        ++u;
    }
    // NumberFormat.getCompactNumberInstance(ENGLISH, SHORT), at most 1 fraction digit
    double r = std::round(d * 10.0) / 10.0;
    if (r >= 1000.0 && u < 4) { // 999.96K -> 1M
        r = std::round(r / 1000.0 * 10.0) / 10.0;
        ++u;
    }
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%.1f", r);
    std::string num = buf;
    if (num.size() > 2 && num.ends_with(".0")) num.resize(num.size() - 2);
    return (v < 0 ? "-" : "") + num + units[u];
}

// Java (MixinInGameHud) rewrites the score text where the sidebar draws it.
// MinecraftUIRenderContext::drawText is not exported; its vtable slot is hooked
// instead, and a red, all-digits text (the sidebar's score column) is shortened.
using DrawStr  = void (*)(MinecraftUIRenderContext*, Font&, RectangleArea const&, std::string&&, mce::Color const&, float,
                         ui::TextAlignment, TextMeasureData const&, CaretMeasureData const&);
using DrawView = void (*)(MinecraftUIRenderContext*, Font&, RectangleArea const&, std::string_view, mce::Color const&, float,
                          ui::TextAlignment, TextMeasureData const&, CaretMeasureData const&);
DrawStr  gOrigStr  = nullptr;
DrawView gOrigView = nullptr;
void*    gStrTarget = nullptr;
void*    gViewTarget = nullptr;
bool     gDrawHooked = false, gDrawTried = false;

bool scoreColor(mce::Color const& c) { return c.r > 0.85f && c.g < 0.5f && c.b < 0.5f; } // the sidebar's red

// "§c12345" -> "§c12.3K"; anything that is not a plain number stays as it is
bool compactScore(std::string const& in, std::string& out) {
    std::string prefix, rest = in;
    if (rest.size() > 2 && static_cast<unsigned char>(rest[0]) == 0xC2 && static_cast<unsigned char>(rest[1]) == 0xA7) {
        prefix = rest.substr(0, 3);
        rest   = rest.substr(3);
    }
    auto c = compact(rest);
    if (c == rest) return false;
    out = prefix + c;
    return true;
}

void drawStrDetour(MinecraftUIRenderContext* self, Font& f, RectangleArea const& r, std::string&& text, mce::Color const& c,
                   float alpha, ui::TextAlignment al, TextMeasureData const& m, CaretMeasureData const& caret) {
    if (on(opt::tweakCompactScoreboard) && on(opt::modMainToggle) && scoreColor(c)) {
        std::string out;
        if (compactScore(text, out)) {
            RectangleArea moved = r;
            try {
                float dx = static_cast<float>(self->getLineLength(f, text, m.fontSize, false) - self->getLineLength(f, out, m.fontSize, false));
                if (dx > 0 && al == ui::TextAlignment::Left) {
                    moved._x0 += dx;
                    moved._x1 += dx;
                }
            } catch (...) {}
            gOrigStr(self, f, moved, std::move(out), c, alpha, al, m, caret);
            return;
        }
    }
    gOrigStr(self, f, r, std::move(text), c, alpha, al, m, caret);
}
void drawViewDetour(MinecraftUIRenderContext* self, Font& f, RectangleArea const& r, std::string_view text, mce::Color const& c,
                    float alpha, ui::TextAlignment al, TextMeasureData const& m, CaretMeasureData const& caret) {
    if (on(opt::tweakCompactScoreboard) && on(opt::modMainToggle) && scoreColor(c)) {
        // Text is batched and drawn later: the view must stay valid, so the
        // shortened strings live in a map (node addresses never move).
        static std::unordered_map<std::string, std::string> shortened, previous;
        std::string key(text);
        auto        it = shortened.find(key);
        if (it == shortened.end()) {
            std::string out;
            if (!compactScore(key, out)) out = key;
            if (shortened.size() > 2048) previous = std::exchange(shortened, {}); // the older generation stays alive
            it = shortened.emplace(std::move(key), std::move(out)).first;
        }
        if (it->second != it->first) {
            // The sidebar lays the score out left-aligned at the full number's
            // position; keep its right edge (Java sets x = right - width).
            RectangleArea moved = r;
            try {
                float dx = static_cast<float>(self->getLineLength(f, it->first, m.fontSize, false)
                                              - self->getLineLength(f, it->second, m.fontSize, false));
                if (dx > 0 && al == ui::TextAlignment::Left) {
                    moved._x0 += dx;
                    moved._x1 += dx;
                }
            } catch (...) {}
            gOrigView(self, f, moved, std::string_view(it->second), c, alpha, al, m, caret);
            return;
        }
    }
    gOrigView(self, f, r, text, c, alpha, al, m, caret);
}

// The vtable slot a clang-cl virtual-call thunk jumps through. LeviLamina's
// getVtableIndex reads only the disp32 form; small slots use disp8.
std::optional<uint> vslot(void* thunk) {
    auto const* code = static_cast<uint8_t const*>(thunk);
    for (int i = 0; i < 4 && code && code[0] == 0xE9; ++i) { // incremental-link jumps
        int32_t rel;
        std::memcpy(&rel, code + 1, 4);
        code += 5 + rel;
    }
    if (!code) return std::nullopt;
    for (int i = 0; i < 24; ++i) {
        if (code[i] != 0x48 || code[i + 1] != 0x8B || code[i + 2] != 0x01) continue; // mov rax,[rcx]
        auto const* n = code + i + 3;
        int32_t     off = -1;
        if (n[0] == 0x48 && n[1] == 0x8B && n[2] == 0x40) off = static_cast<int8_t>(n[3]);       // mov rax,[rax+d8]
        else if (n[0] == 0x48 && n[1] == 0x8B && n[2] == 0x80) std::memcpy(&off, n + 3, 4);    // mov rax,[rax+d32]
        else if (n[0] == 0xFF && n[1] == 0x60) off = static_cast<int8_t>(n[2]);                 // jmp [rax+d8]
        else if (n[0] == 0xFF && n[1] == 0xA0) std::memcpy(&off, n + 2, 4);                    // jmp [rax+d32]
        else if (n[0] == 0xFF && n[1] == 0x20) off = 0;                                          // jmp [rax]
        if (off >= 0 && off % 8 == 0) return static_cast<uint>(off / 8);
        return std::nullopt;
    }
    return std::nullopt;
}

template <class T>
std::optional<uint> vslotOf(T member) {
    void* p = nullptr;
    static_assert(sizeof(T) == sizeof(void*));
    std::memcpy(&p, &member, sizeof(p));
    return vslot(p);
}

void hookDrawText(MinecraftUIRenderContext& ui) {
    if (gDrawTried) return;
    gDrawTried = true;
    try {
        auto strIdx = vslotOf(static_cast<void (MinecraftUIRenderContext::*)(
            Font&, RectangleArea const&, std::string&&, mce::Color const&, float, ui::TextAlignment, TextMeasureData const&,
            CaretMeasureData const&)>(&MinecraftUIRenderContext::drawText));
        auto viewIdx = vslotOf(static_cast<void (MinecraftUIRenderContext::*)(
            Font&, RectangleArea const&, std::string_view, mce::Color const&, float, ui::TextAlignment, TextMeasureData const&,
            CaretMeasureData const&)>(&MinecraftUIRenderContext::drawText));
        auto** vtable = *reinterpret_cast<void***>(&ui);
        int    ok     = 0;
        if (strIdx) {
            gStrTarget = vtable[*strIdx];
            if (ll::memory::hook(gStrTarget, reinterpret_cast<void*>(&drawStrDetour), reinterpret_cast<void**>(&gOrigStr), ll::memory::HookPriority::Normal) == 0) ++ok;
        }
        if (viewIdx) {
            gViewTarget = vtable[*viewIdx];
            if (ll::memory::hook(gViewTarget, reinterpret_cast<void*>(&drawViewDetour), reinterpret_cast<void**>(&gOrigView), ll::memory::HookPriority::Normal) == 0) ++ok;
        }
        gDrawHooked = ok > 0;
        logger().info(
            "tweakCompactScoreboard: text drawing hooked ({} of 2, slots {} / {})",
            ok,
            strIdx ? static_cast<int>(*strIdx) : -1,
            viewIdx ? static_cast<int>(*viewIdx) : -1
        );
    } catch (...) {
        logger().warn("tweakCompactScoreboard: text drawing could not be hooked");
    }
}

void onBeforeRender(ll::event::BeforeUIRenderEvent& event) {
    if (!gDrawTried && on(opt::tweakCompactScoreboard)) hookDrawText(event.uiRenderContext());
    if (!on(opt::tweakCompactScoreboard) || !on(opt::modMainToggle)) return;
    try {
        auto& view = event.screenView();
        if (!view.getScreenName().starts_with("hud_screen")) return;
        auto* hud = static_cast<HudScreenController*>(view.mController.get());
        if (!hud) return;
        std::shared_ptr<ScoreboardScreenController> board = hud->mScoreboardScreenController;
        if (!board) return;
        for (auto& row : board->mSidebarCache.get()) {
            auto& score = row.mScore.get();
            auto  c     = compact(score);
            if (c != score) score = c;
        }
    } catch (...) {}
}

ll::event::ListenerPtr gTick, gRender;
bool                   gInstalled = false;

template <class H>
int hookOne(int& failed) {
    if (H::hook(true) != 0) ++failed;
    return 0;
}

} // namespace

bool install() {
    if (gInstalled) return true;
    int failed = 0;
    hookOne<UseDownHook>(failed);
    hookOne<UseUpHook>(failed);
    hookOne<InputDtorHook>(failed);
    hookOne<InputTickHook>(failed);
    hookOne<GmStartBreak>(failed);
    hookOne<GmContinueBreak>(failed);
    hookOne<GmDestroy>(failed);
    hookOne<SmStartBreak>(failed);
    hookOne<SmDestroy>(failed);
    hookOne<GmUseOn>(failed);
    hookOne<SmUseOn>(failed);
    hookOne<GmBuild>(failed);
    hookOne<SmBuild>(failed);
    hookOne<GmStartBuild>(failed);
    hookOne<SmStartBuild>(failed);
    auto& bus = ll::event::EventBus::getInstance();
    gTick     = bus.emplaceListener<ll::event::ClientLevelTickEvent>(onClientTick);
    gRender   = bus.emplaceListener<ll::event::BeforeUIRenderEvent>(onBeforeRender);
    if (failed) logger().warn("AmaTweaks: {} hooks failed", failed);
    gInstalled = true;
    return failed == 0;
}

void uninstall() {
    if (!gInstalled) return;
    auto& bus = ll::event::EventBus::getInstance();
    if (gTick) bus.removeListener(gTick);
    if (gRender) bus.removeListener(gRender);
    gTick.reset();
    gRender.reset();
    if (gStrTarget && gOrigStr) ll::memory::unhook(gStrTarget, reinterpret_cast<void*>(&drawStrDetour));
    if (gViewTarget && gOrigView) ll::memory::unhook(gViewTarget, reinterpret_cast<void*>(&drawViewDetour));
    gDrawTried = gDrawHooked = false;
    UseDownHook::unhook(true);
    UseUpHook::unhook(true);
    InputDtorHook::unhook(true);
    InputTickHook::unhook(true);
    GmStartBreak::unhook(true);
    GmContinueBreak::unhook(true);
    GmDestroy::unhook(true);
    SmStartBreak::unhook(true);
    SmDestroy::unhook(true);
    GmUseOn::unhook(true);
    SmUseOn::unhook(true);
    GmBuild::unhook(true);
    SmBuild::unhook(true);
    GmStartBuild::unhook(true);
    SmStartBuild::unhook(true);
    gInstalled = false;
}

} // namespace item_scroller::ama
