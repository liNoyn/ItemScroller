#pragma once

#include "Hotkey.h"

#include <filesystem>
#include <string>
#include <vector>

namespace item_scroller {

// The option set of the Java Item Scroller (pre-rewrite 1.20.x), same names,
// defaults, ranges and comments, grouped in the same three GUI tabs.
enum class Tab { Generic, Toggles, Hotkeys, TweakerMore, AmaTweaks, AmaHotkeys };
enum class Kind { Bool, Int, Hotkey, List, Language, Style }; // Language: a code in Option::keys; List: comma separated strings in Option::keys

namespace opt {
enum Id : int {
    // Generic
    carpetCtrlQCraftingEnabledOnServer,
    clientCraftingFixOn1_12,
    craftingRenderRecipeItems,
    language,
    appearance,
    massCraftInhibitMidUpdates,
    massCraftInterval,
    massCraftIterations,
    massCraftRequestBudget,
    massCraftThrowLimit,
    massCraftUseRecipeBook,
    craftingAlternativeIngredients,
    massCraftSwapsOnly,
    modMainToggle,
    packetRateLimit,
    rateLimitClickPackets,
    craftingRecipesSaveToFile,
    craftingRecipesSaveFileIsGlobal,
    reverseScrollDirectionSingle,
    reverseScrollDirectionStacks,
    useSlotPositionAwareScrollDirection,
    useRecipeCaching,
    villagerTradeUseGlobalFavorites,
    villagerTradeListRememberScrollPosition,
    // Toggles
    enableCraftingFeatures,
    enableDropkeyDropMatching,
    enableRightClickCraftingOneStack,
    enableScrollingEverything,
    enableScrollingMatchingStacks,
    enableScrollingSingle,
    enableScrollingStacks,
    enableScrollingStacksFallback,
    enableScrollingVillager,
    enableShiftDropItems,
    enableShiftPlaceItems,
    enableVillagerTradeFeatures,
    // Hotkeys
    openConfigGui,
    toggleModOnOff,
    craftEverything,
    dropAllMatching,
    massCraft,
    moveCraftResults,
    recipeView,
    slotDebug,
    storeRecipe,
    throwCraftResults,
    villagerTradeFavorites,
    modifierMoveEverything,
    modifierMoveMatching,
    modifierMoveStack,
    modifierToggleVillagerGlobalFavorite,
    keyDragMoveStacks,
    keyDragMoveLeaveOne,
    keyDragMoveMatching,
    keyDragMoveOne,
    keyDragDropLeaveOne,
    keyDragDropSingle,
    keyDragDropStacks,
    keyMoveEverything,
    wsMoveDownLeaveOne,
    wsMoveDownMatching,
    wsMoveDownSingle,
    wsMoveDownStacks,
    wsMoveUpLeaveOne,
    wsMoveUpMatching,
    wsMoveUpSingle,
    wsMoveUpStacks,
    // TweakerMore (Fallen-Breath) container / merchant tweaks
    autoCleanContainer,
    autoCleanContainerIgnoreEnderChest,
    autoCleanContainerListType,
    autoCleanContainerBlackList,
    autoCleanContainerWhiteList,
    autoFillContainer,
    autoFillContainerIgnoreEnderChest,
    autoFillContainerThreshold,
    autoPutBackExistedItem,
    containerProcessorHint,
    autoVillagerTradeFavorites,
    villagerOfferUsesDisplay,
    shulkerBoxItemContentHint,
    shulkerBoxItemContentHintCustomNamesOverrideItem,
    shulkerBoxItemContentHintScale,
    shulkerBoxItemContentHintShowBarOnMixed,
    autoCleanContainerToggle,
    autoFillContainerToggle,
    autoPutBackExistedItemToggle,
    autoVillagerTradeFavoritesToggle,
    // AmaTweaks (pugur523/ama-tweaks)
    tweakAutoEat,
    tweakAutoFireworkGlide,
    tweakAutoRestockInventory,
    tweakCompactScoreboard,
    tweakHoldBack,
    tweakHoldForward,
    tweakHoldLeft,
    tweakHoldRight,
    tweakMonoTeamColor,
    tweakPreventBreakingAdjacentPortal,
    tweakPreventPlacementOnPortalSides,
    tweakSafeStepProtection,
    tweakShowOwnNameTag,
    autoEatPutBackFood,
    autoEatThreshold,
    autoFireworkUseInterval,
    autoGlideSpeedThreshold,
    cancelAutoEatWhileDoingAction,
    fireworkSwitchableSlot,
    foodSwitchableSlot,
    glidingAutoEatDisabled,
    inventoryRestockOnlyAllowShulkerBox,
    onAutoRestockCloseGui,
    inventoryRestockList,
    portalBreakingRestrictionListType,
    portalBreakingRestrictionBlackList,
    portalBreakingRestrictionWhiteList,
    tweakAutoEatKey,
    tweakAutoFireworkGlideKey,
    tweakAutoRestockInventoryKey,
    tweakCompactScoreboardKey,
    tweakHoldBackKey,
    tweakHoldForwardKey,
    tweakHoldLeftKey,
    tweakHoldRightKey,
    tweakMonoTeamColorKey,
    tweakPreventBreakingAdjacentPortalKey,
    tweakPreventPlacementOnPortalSidesKey,
    tweakSafeStepProtectionKey,
    tweakShowOwnNameTagKey,
    COUNT
};
}

struct Option {
    char const* name;
    Tab         tab;
    Kind        kind;
    char const* comment;
    bool        defBool    = false;
    int         defInt     = 0;
    int         min        = 0;
    int         max        = 0;
    char const* defKeys    = "";
    bool        allowExtra = false; // malilib "allow extra keys"
    bool        inGame     = false; // context INGAME (no screen open)

    // current value
    bool        b = false;
    int         i = 0;
    std::string keys; // storage form "LEFT_CONTROL,C"

    [[nodiscard]] bool isModified() const;
    void               reset();
};

std::vector<Option>& options();
Option&              option(opt::Id id);

// Kept for the config file's sake, without an effect on Bedrock: not shown.
bool noEffect(opt::Id id);
// "a, b" of a list option as item ids ("minecraft:" added where missing)
std::vector<std::string> idList(opt::Id id);

// UI-thread accessors
bool on(opt::Id id);
int  num(opt::Id id);

// Thread-safe snapshot of the parsed hotkeys (input thread).
struct HotkeySet {
    std::vector<hotkey::Combo> combos;
    std::vector<bool>          allowExtra;
    bool                       modOn = true;
    [[nodiscard]] hotkey::Combo const& combo(opt::Id id) const { return combos[id]; }
};
HotkeySet hotkeys();

void loadConfig();
void saveConfig();      // writes the file and refreshes the hotkey snapshot
void pollConfigFile();  // reload if modified externally (e.g. ModMenu)
std::filesystem::path configDir();

} // namespace item_scroller
