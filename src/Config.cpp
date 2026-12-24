#include "Config.h"

#include "mod/ItemScrollerMod.h"

#include <algorithm>
#include <fstream>
#include <mutex>
#include <system_error>

#include "nlohmann/json.hpp"

namespace item_scroller {

namespace {

Option B(char const* name, Tab tab, bool def, char const* comment) {
    Option o{name, tab, Kind::Bool, comment};
    o.defBool = def;
    return o;
}
Option I(char const* name, int def, int min, int max, char const* comment) {
    Option o{name, Tab::Generic, Kind::Int, comment};
    o.defInt = def;
    o.min    = min;
    o.max    = max;
    return o;
}
// settings: 'n' = GUI_NO_ORDER (no extra keys), 'r' = GUI_RELAXED (extra keys allowed),
// 'g' = GUI, 'd' = DEFAULT (in game)
Option H(char const* name, char const* keys, char settings, char const* comment) {
    Option o{name, Tab::Hotkeys, Kind::Hotkey, comment};
    o.defKeys    = keys;
    o.allowExtra = settings == 'r';
    o.inGame     = settings == 'd';
    return o;
}

Option IX(char const* name, int def, int min, int max, char const* comment) {
    Option o = I(name, def, min, max, comment);
    o.tab    = Tab::TweakerMore;
    return o;
}
Option IA(char const* name, int def, int min, int max, char const* comment) {
    Option o = I(name, def, min, max, comment);
    o.tab    = Tab::AmaTweaks;
    return o;
}
Option L(char const* name, char const* def, char const* comment) {
    Option o{name, Tab::AmaTweaks, Kind::List, comment};
    o.defKeys = def;
    return o;
}
Option LX(char const* name, char const* def, char const* comment) {
    Option o = L(name, def, comment);
    o.tab    = Tab::TweakerMore;
    return o;
}
// AmaTweaks FeatureToggle hotkeys (stored as "TweakHotkeys"-like section, same names)
Option HA(char const* name, char const* comment) {
    Option o{name, Tab::AmaHotkeys, Kind::Hotkey, comment};
    o.defKeys = "";
    return o;
}

// the language of the texts: "auto" or a code of lang::languages()
Option S(char const* name, char const* def, char const* comment) {
    Option o{name, Tab::Generic, Kind::Language, comment};
    o.defKeys = def;
    return o;
}

Option HX(char const* name, char const* keys, char const* comment) {
    Option o = H(name, keys, 'd', comment);
    o.tab    = Tab::TweakerMore;
    o.inGame = false;
    return o;
}

// the look of the config screen: "oreui" or "java"
Option V(char const* name, char const* comment) {
    Option o{name, Tab::Generic, Kind::Style, comment};
    o.defKeys = "oreui";
    return o;
}

std::vector<Option> build() {
    constexpr Tab G = Tab::Generic, T = Tab::Toggles, X = Tab::TweakerMore, A = Tab::AmaTweaks;
    std::vector<Option> v{
        B("carpetCtrlQCraftingEnabledOnServer", G, false,
          "Set to true if the server is running the Carpet mod,\nand has the ctrlQCrafting option enabled.\nThis just changes which method Item Scroller uses\nfor the Drop key + Shift + Right click crafting."),
        B("clientCraftingFixOn1.12", G, true,
          "Enable updating the crafting recipe output directly on the client side.\nThis fixes the quick/mass crafting and right-click-to-craft-a-stack\nfeatures othrwise being broken in 1.12."),
        B("craftingRenderRecipeItems", G, true,
          "If enabled, then the recipe items are also rendered\nin the crafting recipe view."),
        S("language", "auto",
          "The language of Item Scroller: English, Japanese, Chinese (simplified / traditional) or Korean.\nAuto follows the game language (English for the others)."),
        V("appearance", "The look of the config screen: OreUI (Bedrock) or Java."),
        B("massCraftInhibitMidUpdates", G, true,
          "Prevent recipe output slot updates in the middle of moving items\nto the crafting grid. This should reduce CPU usage\nbecause of not constantly querying the recipe after every grid change."),
        I("massCraftInterval", 1, 0, 60,
          "The interval in game ticks the massCraft operation is repeated at\n(Bedrock port: 0 = every frame, as fast as possible)"),
        I("massCraftIterations", 72, 1, 256,
          "How many massCraft iterations/attempts to do per execution.\nWith unstackable items or a full inventory and \"small recipe\"\nthis will need to be larger, as a shift + click craft to the inventory\nmight only craft 1 or 2 items per operation."),
        I("massCraftRequestBudget", 90, 4, 100,
          "Bedrock port: the most inventory requests massCraft puts into one packet.\nThe server disconnects a player whose packet carries too many,\nso each step crafts only as much as fits (measured while crafting).\nRaise it for speed, lower it if you get disconnected.\n(At most 100: 99 passed, 167 in one packet got disconnected on 1.26.60.)"),
        I("massCraftThrowLimit", 64, 1, 64,
          "Bedrock port: the most crafts massCraft throws out per packet\n(when the inventory is full). 9-12 pass, 25 got disconnected\nwith one throw per craft; crafts are now stacked before throwing."),
        B("massCraftUseRecipeBook", G, true,
          "Bedrock port: massCraft crafts the way the recipe book does:\nstraight from the inventory, without filling the grid.\nUses the grid when the server refuses it."),
        B("craftingAlternativeIngredients", G, true,
          "Bedrock port: when an ingredient of a stored recipe has run out,\nuse another one the recipe takes as well (other planks for a piston).\nThe stored item is always used first.\nOff: only the items the recipe was stored with, as in Java."),
        B("massCraftSwapsOnly", G, false,
          "Uses a newer method of filling the crafting grid,\nusing only swap slot packets.\n\nNote: Due to only using slot swap packets,\nno partial crafts are possible! And also no\nstack splitting will happen, at all."),
        B("modMainToggle", G, true, "Can disable all the functionality of the entire mod"),
        I("packetRateLimit", 4, 1, 1024,
          "The limit of sent emulated slot click packets per game tick,\nif 'rateLimitClickPackets' is enabled"),
        B("rateLimitClickPackets", G, false,
          "This is meant for compatibility with Spigot servers and similar,\nwhich apply rate limits to packets from the client.\nThis queues up the emulated slot click packets and sends\nthem rate limited over time. The limit per game tick can be set in 'packetRateLimit\xC2\xB4."),
        B("craftingRecipesSaveToFile", G, true,
          "If enabled, then the crafting features recipes are saved to a file\ninside minecraft/itemscroller/recipes_worldorservername.nbt.\nThis makes the recipes persistent across game restarts."),
        B("craftingRecipesSaveFileIsGlobal", G, false,
          "If true, then the recipe file is global, instead\n of being saved per-world or server"),
        B("reverseScrollDirectionSingle", G, false, "Reverse the scrolling direction for single item mode."),
        B("reverseScrollDirectionStacks", G, false, "Reverse the scrolling direction for full stacks mode."),
        B("useSlotPositionAwareScrollDirection", G, false,
          "When enabled, the item movement direction depends\non the slots' y-position on screen. Might be derpy with more\ncomplex inventories, use with caution!"),
        B("useRecipeCaching", G, true,
          "Enables caching the last used recipe in the crafting\nrecipe output item fetching code. This can help a lot\nwith lowering CPU usage when mass crafting stuff."),
        B("villagerTradeUseGlobalFavorites", G, true,
          "Whether or not global (per-item-type) villager trade\nfavorites should be used."),
        B("villagerTradeListRememberScrollPosition", G, true,
          "Remember and restore the last scroll position in the\ntrade list when re-opening the GUI"),

        B("enableCraftingFeatures", T, true,
          "Enables scrolling items to and from crafting grids,\nwith a built-in 18 recipe memory.\nHold down the Recipe key to see the stored recipes and\nto change the selection. While holding the Recipe key,\nyou can either scroll or press a number key to change the selection.\nA recipe is stored to the currently selected \"recipe slot\"\n by clicking pick block over a configured crafting output slot.\nThe supported crafting grids must be added to the scrollableCraftingGrids list."),
        B("enableDropkeyDropMatching", T, true,
          "Enables dropping all matching items from the same\ninventory with the hotkey"),
        B("enableRightClickCraftingOneStack", T, true,
          "Enables crafting up to one full stack when right clicking on\na slot that has been configured as a crafting output slot."),
        B("enableScrollingEverything", T, true,
          "Enables scroll moving all items at once while\nholding the modifierMoveEverything keybind"),
        B("enableScrollingMatchingStacks", T, true,
          "Enables scroll moving all matching stacks at once\nwhile holding the modifierMoveMatching keybind"),
        B("enableScrollingSingle", T, true, "Enables moving items one item at a time by scrolling over a stack"),
        B("enableScrollingStacks", T, true, "Enables moving entire stacks at a time by scrolling over a stack"),
        B("enableScrollingStacksFallback", T, true,
          "Enables a \"fallback\" mode for scrolling entire stacks\n(for example to a vanilla crafting table,\nwhere shift + click doesn't work)."),
        B("enableScrollingVillager", T, true,
          "Enables special handling for the Villager GUIs.\n(Normally you can't shift click items in them.)\nHold shift and scroll up/down over the trade output slot."),
        B("enableShiftDropItems", T, true,
          "Enables dropping all matching items at once by holding\nshift while clicking to drop a stack"),
        B("enableShiftPlaceItems", T, true,
          "Enables moving all matching stacks at once by holding\nshift while placing items to an empty slot"),
        B("enableVillagerTradeFeatures", T, true,
          "Enable trade favoriting and quick trade features for villagers.\nNote: The Shift + scrolling over the output slot is a separate feature\nand not affected by this option.\nThis option enables middle clicking to mark favorite trades,\nand right clicking on the trade list to fully trade that one trade."),

        H("openConfigGui", "I,C", 'd', "Open the in-game config GUI"),
        H("toggleModOnOff", "", 'g', "Toggle all mod functionality ON/OFF"),
        H("craftEverything", "LEFT_CONTROL,C", 'n', "Craft everything possible once with the currently selected recipe"),
        H("dropAllMatching", "LEFT_CONTROL,LEFT_SHIFT,Q", 'n', "Drop all stacks identical to the hovered stack"),
        H("massCraft", "LEFT_CONTROL,LEFT_ALT,C", 'n',
          "Mass craft and throw out the results with the\ncurrently selected recipe as long as this\nkeybind is held down"),
        H("moveCraftResults", "LEFT_CONTROL,M", 'n',
          "Move all of the currently selected recipe's\noutput items from the player inventory\nto the other inventory"),
        H("recipeView", "A", 'r', "Show the Item Scroller recipe GUI"),
        H("slotDebug", "LEFT_CONTROL,LEFT_ALT,LEFT_SHIFT,I", 'n', "Print debug info for the hovered slot or GUI"),
        H("storeRecipe", "BUTTON_3", 'r', "Store a recipe while hovering over a crafting output item"),
        H("throwCraftResults", "LEFT_CONTROL,T", 'n',
          "Throw all of the currently selected recipe's\noutput items to the ground from the player inventory"),
        H("villagerTradeFavorites", "", 'g',
          "Trade everything possible with all the favorited trades\nof the current villager"),
        H("modifierMoveEverything", "LEFT_ALT,LEFT_SHIFT", 'n',
          "Modifier key to move ALL items to the other\ninventory when scrolling over a stack"),
        H("modifierMoveMatching", "LEFT_ALT", 'n',
          "Modifier key to move all matching items to the other\ninventory when scrolling over a stack"),
        H("modifierMoveStack", "LEFT_SHIFT", 'n',
          "Modifier key to move the entire stack to the other\ninventory when scrolling over it"),
        H("modifierToggleVillagerGlobalFavorite", "LEFT_SHIFT", 'r',
          "Modifier key to hold while middle clicking a trade,\nto toggle the global favorite state for that trade.\nGlobal favorites are used for villagers that don't\nhave any \"local\"/villager-specific favorites set."),
        H("keyDragMoveStacks", "LEFT_SHIFT,BUTTON_1", 'n', "Key to move the entire stacks dragged over"),
        H("keyDragMoveLeaveOne", "LEFT_SHIFT,BUTTON_2", 'n',
          "Key to move all but the last item from\nall the stacks dragged over"),
        H("keyDragMoveMatching", "LEFT_ALT,BUTTON_1", 'n', "Key to move all matching items dragged over"),
        H("keyDragMoveOne", "LEFT_CONTROL,BUTTON_1", 'n', "Key to move one item from each stack dragged over"),
        H("keyDragDropLeaveOne", "LEFT_SHIFT,Q,BUTTON_2", 'n',
          "Key to drop all but the last item from each stack dragged over"),
        H("keyDragDropSingle", "Q,BUTTON_1", 'n', "Key to drop one item from each stack dragged over"),
        H("keyDragDropStacks", "LEFT_SHIFT,Q,BUTTON_1", 'n', "Key to drop the entire stacks dragged over"),
        H("keyMoveEverything", "LEFT_ALT,LEFT_SHIFT,BUTTON_1", 'n',
          "Key to move ALL items to the other\ninventory when clicking a stack"),
        H("wsMoveDownLeaveOne", "S,BUTTON_2", 'n',
          "The key to move all but the last item from each stack\n\"down\" in the inventory"),
        H("wsMoveDownMatching", "LEFT_ALT,S,BUTTON_1", 'n', "The key to move all matching items \"down\" in the inventory"),
        H("wsMoveDownSingle", "S,BUTTON_1", 'n', "The key to move single items \"down\" in the inventory"),
        H("wsMoveDownStacks", "LEFT_SHIFT,S,BUTTON_1", 'n', "The key to move stacks \"down\" in the inventory"),
        H("wsMoveUpLeaveOne", "W,BUTTON_2", 'n',
          "The key to move all but the last item from each stack\n\"up\" in the inventory"),
        H("wsMoveUpMatching", "LEFT_ALT,W,BUTTON_1", 'n', "The key to move all matching items \"up\" in the inventory"),
        H("wsMoveUpSingle", "W,BUTTON_1", 'n', "The key to move single items \"up\" in the inventory"),
        H("wsMoveUpStacks", "LEFT_SHIFT,W,BUTTON_1", 'n', "The key to move stacks \"up\" in the inventory"),

        // TweakerMore
        B("autoCleanContainer", X, false,
          "Automatically drops everything in the opened container\nand then close the container"),
        B("autoCleanContainerIgnoreEnderChest", X, false, "Ignore ender chest container for autoCleanContainer"),
        IX("autoCleanContainerListType", 0, 0, 2,
           "The type of the list used for autoCleanContainer: which items may be dropped.\n0 = none, 1 = blacklist, 2 = whitelist"),
        LX("autoCleanContainerBlackList", "minecraft:undyed_shulker_box", "The items that will never be dropped by autoCleanContainer (list type 1)."),
        LX("autoCleanContainerWhiteList", "minecraft:undyed_shulker_box", "The only items that will be dropped by autoCleanContainer (list type 2)."),
        B("autoFillContainer", X, false,
          "Automatically fill the opened container with the most numerous item stack in your inventory\niff the item stack is the only most numerous one\nand then close the container"),
        B("autoFillContainerIgnoreEnderChest", X, false, "Ignore ender chest container for autoFillContainer"),
        IX("autoFillContainerThreshold", 2, 1, 36,
           "The minimum occupied slot amount for the item to trigger autoFillContainer\ne.g. if you always have 2 slots of firework rocket you can set the value to 3,\nthen your rockets will never be used to fill the container"),
        B("autoPutBackExistedItem", X, false,
          "Automatically put back all items which also exist in the container from your inventory into the container\nand then close the container"),
        B("containerProcessorHint", X, true,
          "Shows which of autoCleanContainer, autoFillContainer and autoPutBackExistedItem\nare on, at the top right of the screen"),
        B("autoVillagerTradeFavorites", X, false,
          "Automatically trigger the villagerTradeFavorites feature when a merchant screen is opened\nand then close the merchant screen"),
        B("villagerOfferUsesDisplay", X, false,
          "Display villager offer use and limit amount on villager offer list\nHover on the arrow of the offer to see it"),
        B("shulkerBoxItemContentHint", X, false,
          "Show a hint of content of shulker box item at the lower-left corner of the shulker box\nIf the shulker box contains only 1 item type, then that item in the box will be shown\nIf the shulker box contains only 1 item type with different nbt, then \"*\" will be appended\nIf the shulker box contains multiple types of item, then \"...\" will be shown\nIf the shulker box is empty, no hint will be shown"),
        B("shulkerBoxItemContentHintCustomNamesOverrideItem", X, false,
          "This allows you to override the icon that is shown in the\nhint by renaming the box in an anvil with the ID of the item to be shown\nFor example, renaming a box \"minecraft:redstone_block\" will make it show a redstone block\nThe \"minecraft:\" prefix can be omitted for vanilla items, i.e. \"redstone_block\" also works"),
        IX("shulkerBoxItemContentHintScale", 50, 1, 75,
           "The scale of the hint stuffs in option shulkerBoxItemContentHint, in percent\n(Java: 0.01 - 0.75, default 0.5)"),
        B("shulkerBoxItemContentHintShowBarOnMixed", X, false,
          "Show the fill-level bar on mixed box as well, for shulkerBoxItemContentHint\nBy default, the fill-level bar will only show up for non-mixed boxes"),
        HX("autoCleanContainerToggle", "", "Toggle autoCleanContainer ON/OFF"),
        HX("autoFillContainerToggle", "", "Toggle autoFillContainer ON/OFF"),
        HX("autoPutBackExistedItemToggle", "", "Toggle autoPutBackExistedItem ON/OFF"),
        HX("autoVillagerTradeFavoritesToggle", "", "Toggle autoVillagerTradeFavorites ON/OFF"),

        // AmaTweaks
        B("tweakAutoEat", A, false, "Automatically eats food from your inventory when your food level is not full."),
        B("tweakAutoFireworkGlide", A, false, "Use fireworks rocket automatically while elytra gliding."),
        B("tweakAutoRestockInventory", A, false, "Restock a stack of items specified by inventoryRestockList when open a container.\n(formerly tweakAutoRestockHotbar)"),
        B("tweakCompactScoreboard", A, false, "Displays compact values in scoreboard like : 12345 -> 12.3K, 98765432 -> 98.8M."),
        B("tweakHoldBack", A, false, "Hold moving back."),
        B("tweakHoldForward", A, false, "Hold moving forward."),
        B("tweakHoldLeft", A, false, "Hold moving left."),
        B("tweakHoldRight", A, false, "Hold moving right."),
        B("tweakMonoTeamColor", A, false, "Render monochrome team color.\n(Bedrock: the color codes of player names are removed from name tags)"),
        B("tweakPreventBreakingAdjacentPortal", A, false, "Prevents breaking blocks adjacent to nether portal block."),
        B("tweakPreventPlacementOnPortalSides", A, false, "Disables placement on sliced nether portal sides."),
        B("tweakSafeStepProtection", A, false, "Restrict Breaking Blocks below you when you're moving forward."),
        B("tweakShowOwnNameTag", A, false, "Bedrock port extra: show your own name tag in third person view."),
        B("autoEatPutBackFood", A, false, "\"tweakAutoEat\" puts back the foods to the slot where food was."),
        IA("autoEatThreshold", 20, 0, 20,
           "The hunger level threshold for \"tweakAutoEat\" (food points, 20 = eat whenever not full).\nJava uses 0.0-1.0 (food level / 20)."),
        IA("autoFireworkUseInterval", 60, 1, 1000, "The interval game tick for automatically try to use firework rocket with \"tweakAutoFireworkGlide\"."),
        IA("autoGlideSpeedThreshold", 15, 0, 1000, "The speed threshold (blocks per second) for \"tweakAutoFireworkGlide\" to use firework rocket."),
        B("cancelAutoEatWhileDoingAction", A, false, "\"tweakAutoEat\" will not be triggered while using or attacking."),
        IA("fireworkSwitchableSlot", 0, 0, 8, "The slot to switch firework rocket by \"tweakAutoFireworkGlide\". starts from 0."),
        IA("foodSwitchableSlot", 0, 0, 8, "The slot to switch food by \"tweakAutoEat\". starts from 0."),
        B("glidingAutoEatDisabled", A, false, "Disables \"tweakAutoEat\" when you're gliding with elytra."),
        B("inventoryRestockOnlyAllowShulkerBox", A, false, "\"tweaksAutoRestockInventory\" will be only triggered when you open shulker boxes"),
        B("onAutoRestockCloseGui", A, true, "Closes container GUI screen on \"tweakAutoRestockInventory\" restocks."),
        L("inventoryRestockList", "minecraft:firework_rocket,minecraft:golden_carrot,minecraft:experience_bottle",
          "The items to restock with tweakAutoRestockInventory (comma separated item ids)."),
        IA("portalBreakingRestrictionListType", 2, 0, 2,
           "The type of the list used for \"tweakPreventBreakingAdjacentPortal\" restriction effects.\n0 = none, 1 = blacklist, 2 = whitelist"),
        L("portalBreakingRestrictionBlackList", "", "The items that will be restricted by \"tweakPreventBreakingAdjacentPortal\"."),
        L("portalBreakingRestrictionWhiteList", "minecraft:obsidian", "The items that will not be restricted by \"tweakPreventBreakingAdjacentPortal\"."),
        HA("tweakAutoEat", "Toggle tweakAutoEat ON/OFF"),
        HA("tweakAutoFireworkGlide", "Toggle tweakAutoFireworkGlide ON/OFF"),
        HA("tweakAutoRestockInventory", "Toggle tweakAutoRestockInventory ON/OFF"),
        HA("tweakCompactScoreboard", "Toggle tweakCompactScoreboard ON/OFF"),
        HA("tweakHoldBack", "Toggle tweakHoldBack ON/OFF"),
        HA("tweakHoldForward", "Toggle tweakHoldForward ON/OFF"),
        HA("tweakHoldLeft", "Toggle tweakHoldLeft ON/OFF"),
        HA("tweakHoldRight", "Toggle tweakHoldRight ON/OFF"),
        HA("tweakMonoTeamColor", "Toggle tweakMonoTeamColor ON/OFF"),
        HA("tweakPreventBreakingAdjacentPortal", "Toggle tweakPreventBreakingAdjacentPortal ON/OFF"),
        HA("tweakPreventPlacementOnPortalSides", "Toggle tweakPreventPlacementOnPortalSides ON/OFF"),
        HA("tweakSafeStepProtection", "Toggle tweakSafeStepProtection ON/OFF"),
        HA("tweakShowOwnNameTag", "Toggle tweakShowOwnNameTag ON/OFF"),
    };
    for (auto& o : v) o.reset();
    return v;
}

std::mutex                      gHotkeyMutex;
HotkeySet                       gHotkeys;
std::filesystem::file_time_type gLastWrite{};
int                             gPollCounter = 0;

std::filesystem::path configPath() { return configDir() / "itemscroller.json"; }

char const* tabName(Tab t) {
    switch (t) {
    case Tab::Generic:
        return "Generic";
    case Tab::Toggles:
        return "Toggles";
    case Tab::Hotkeys:
        return "Hotkeys";
    case Tab::AmaTweaks:
        return "AmaTweaks";
    case Tab::AmaHotkeys:
        return "AmaTweaksHotkeys";
    default:
        return "TweakerMore";
    }
}

void refreshHotkeys() {
    HotkeySet set;
    for (auto const& o : options()) {
        set.combos.push_back(o.kind == Kind::Hotkey ? hotkey::parse(o.keys) : hotkey::Combo{});
        set.allowExtra.push_back(o.allowExtra);
    }
    set.modOn = options()[opt::modMainToggle].b;
    std::lock_guard lock(gHotkeyMutex);
    gHotkeys = std::move(set);
}

void rememberWriteTime() {
    std::error_code ec;
    gLastWrite = std::filesystem::last_write_time(configPath(), ec);
}

} // namespace

bool Option::isModified() const {
    switch (kind) {
    case Kind::Bool:
        return b != defBool;
    case Kind::Int:
        return i != defInt;
    case Kind::Hotkey:
        return !(hotkey::parse(keys) == hotkey::parse(defKeys));
    case Kind::List:
    case Kind::Language:
    case Kind::Style:
        return keys != defKeys;
    }
    return false;
}

void Option::reset() {
    b    = defBool;
    i    = defInt;
    keys = defKeys;
}

std::vector<Option>& options() {
    static std::vector<Option> list = [] {
        auto v = build();
        // the option table must line up with opt::Id
        v.resize(static_cast<size_t>(opt::COUNT), Option{"?", Tab::Generic, Kind::Bool, ""});
        return v;
    }();
    return list;
}

Option& option(opt::Id id) { return options()[id]; }

bool noEffect(opt::Id id) {
    return id == opt::villagerTradeListRememberScrollPosition || id == opt::clientCraftingFixOn1_12 || id == opt::useRecipeCaching
        || id == opt::massCraftInhibitMidUpdates || id == opt::enableScrollingStacksFallback;
}

std::vector<std::string> idList(opt::Id id) {
    std::vector<std::string> list;
    std::string              part;
    for (char c : option(id).keys + ",") {
        if (c != ',') {
            part += c;
            continue;
        }
        auto b = part.find_first_not_of(' '), e = part.find_last_not_of(' ');
        if (b != std::string::npos) {
            auto v = part.substr(b, e - b + 1);
            list.push_back(v.find(':') == std::string::npos ? "minecraft:" + v : v);
        }
        part.clear();
    }
    return list;
}
bool    on(opt::Id id) { return options()[id].b; }
int     num(opt::Id id) { return options()[id].i; }

HotkeySet hotkeys() {
    std::lock_guard lock(gHotkeyMutex);
    return gHotkeys;
}

std::filesystem::path configDir() { return ItemScrollerMod::getInstance().getSelf().getConfigDir(); }

void loadConfig() {
    try {
        std::ifstream in(configPath());
        if (in) {
            auto j = nlohmann::json::parse(in, nullptr, false);
            if (!j.is_discarded()) {
                for (auto& o : options()) {
                    auto sec = j.find(tabName(o.tab));
                    if (sec == j.end() || !sec->is_object()) continue;
                    auto v = sec->find(o.name);
                    if (v == sec->end()) continue;
                    if (o.kind == Kind::Bool && v->is_boolean()) o.b = v->get<bool>();
                    else if (o.kind == Kind::Int && v->is_number_integer()) o.i = std::clamp(v->get<int>(), o.min, o.max);
                    else if (o.kind == Kind::Hotkey && v->is_object() && v->contains("keys") && (*v)["keys"].is_string())
                        o.keys = (*v)["keys"].get<std::string>();
                    else if ((o.kind == Kind::Language || o.kind == Kind::Style) && v->is_string()) o.keys = v->get<std::string>();
                    else if (o.kind == Kind::List && v->is_array()) {
                        std::string joined;
                        for (auto const& e : *v) {
                            if (!e.is_string()) continue;
                            if (!joined.empty()) joined += ",";
                            joined += e.get<std::string>();
                        }
                        o.keys = joined;
                    }
                }
            }
        }
    } catch (...) {
        ItemScrollerMod::getInstance().getSelf().getLogger().warn("itemscroller.json could not be read");
    }
    saveConfig(); // writes missing keys
}

void saveConfig() {
    try {
        nlohmann::ordered_json j;
        for (auto const* t : {"Generic", "Hotkeys", "Toggles", "TweakerMore", "AmaTweaks", "AmaTweaksHotkeys"}) j[t] = nlohmann::ordered_json::object();
        for (auto const& o : options()) {
            auto& sec = j[tabName(o.tab)];
            if (o.kind == Kind::Bool) sec[o.name] = o.b;
            else if (o.kind == Kind::Int) sec[o.name] = o.i;
            else if (o.kind == Kind::Language || o.kind == Kind::Style) sec[o.name] = o.keys;
            else if (o.kind == Kind::List) {
                auto arr = nlohmann::ordered_json::array();
                std::string part;
                for (char c : o.keys + ",") {
                    if (c == ',') {
                        auto b = part.find_first_not_of(' '), e = part.find_last_not_of(' ');
                        if (b != std::string::npos) arr.push_back(part.substr(b, e - b + 1));
                        part.clear();
                    } else part += c;
                }
                sec[o.name] = arr;
            } else sec[o.name] = {{"keys", hotkey::toStorage(hotkey::parse(o.keys))}};
        }
        std::filesystem::create_directories(configDir());
        std::ofstream out(configPath());
        out << j.dump(4);
    } catch (...) {}
    rememberWriteTime();
    refreshHotkeys();
}

void pollConfigFile() {
    if (++gPollCounter < 40) return;
    gPollCounter = 0;
    std::error_code ec;
    auto            t = std::filesystem::last_write_time(configPath(), ec);
    if (ec || t == gLastWrite) return;
    loadConfig();
    ItemScrollerMod::getInstance().getSelf().getLogger().info("itemscroller.json reloaded");
}

} // namespace item_scroller
