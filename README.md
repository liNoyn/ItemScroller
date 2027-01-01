<p align="left">
  <a href="README.ja.md">日本語</a> &nbsp;·&nbsp; <a href="README.zh-CN.md">简体中文</a>
</p>

# Item Scroller for LeviLamina

**Version 0.13.1** · **Author: Noyn** · **Windows x64** · **Minecraft 1.26.60**

<p align="center"><img src="assets/icon.png" width="160" alt="Item Scroller for LeviLamina"></p>

An unofficial port of masa's Java mod **Item Scroller** for the LeviLamina client on Minecraft **Bedrock Edition**.
It also adds features from **TweakerMore** (by Fallen-Breath) and **AmaTweaks** (by pugur523).

Move items quickly with the mouse wheel or by dragging, mass-craft with registered recipes, and automate trading with villagers and restocking from chests.

## Table of Contents

1. [Requirements](#requirements)
2. [Installation](#installation)
3. [Getting Started: Opening the Settings Screen](#getting-started-opening-the-settings-screen)
4. [Moving Items](#moving-items)
5. [Crafting](#crafting)
6. [Trading with Villagers](#trading-with-villagers)
7. [Automation (TweakerMore)](#automation-tweakermore)
8. [AmaTweaks Features](#amatweaks-features)
9. [Using the Settings Screen](#using-the-settings-screen)
10. [Saved Files](#saved-files)
11. [Differences from the Java Edition](#differences-from-the-java-edition)
12. [Troubleshooting](#troubleshooting)
13. [Building](#building)
14. [Acknowledgments](#acknowledgments)
15. [License](#license)

## Requirements

| Item | Supported Version |
|---|---|
| Minecraft | Bedrock Edition 1.26.60 (Windows) |
| LeviLamina | 26.60 (client version) |
| Play style | Works in both singleplayer and on servers |

> Moving items uses the game's own actions (the same operations as clicking and Shift+clicking). It also works on servers that manage inventories server-side.

## Installation

1. Download `ItemScroller-x.y.z.zip` from [Releases](../../releases).
2. Extract the zip to get the `ItemScroller` folder.
3. Put that folder into LeviLamina's `mods` folder as-is.

```
mods/
└─ ItemScroller/
   ├─ ItemScroller.dll
   ├─ manifest.json
   ├─ modmenu.json
   ├─ README.md
   ├─ lang/           ← The texts of the settings screen in each language
   └─ gui/            ← The icons of the settings screen (from malilib), with their credit
```

4. Launch the game and it will load. Settings are created in `mods/ItemScroller/config/` on the first launch.

> You cannot overwrite the DLL while the game is running. Close the game before replacing it when updating.

## Getting Started: Opening the Settings Screen

While playing (with no screen open), press **I + C** to open the settings screen. Press **Esc** to close it.

- Each feature's on/off switch, detailed settings, and keybinds can all be changed from this screen.
- Typing searches as you type (matches the name in the display language and the English option name).

See [Using the Settings Screen](#using-the-settings-screen) for details.

## Moving Items

Use these on inventory, chest, and other container screens. All keys can be changed under "Item Scroller" → "Hotkeys" in the settings screen.

### Wheel (over a slot, with nothing on the cursor)

| Key held | Scroll up: move to the other side | Scroll down: pull to this side |
|---|---|---|
| None | 1 item | 1 of the same item |
| **Shift** | A whole stack | Fill the stack |
| **Alt** | All of the same item | All of the same item |
| **Alt + Shift** | Everything | Everything |

### Drag and Click

| Action | Behaviour |
|---|---|
| **Shift + left-drag** | Move all the stacks you drag over together |
| **Ctrl + left-drag** | Move one item at a time from the stacks you drag over |
| **Shift + right-drag** | Move everything except one item |
| **Alt + left-drag** | Move all of the same item together |
| **Alt + Shift + left-click** | Move everything |
| **Q + left-drag** | Throw away one item at a time |
| **Shift + Q + left-drag** | Throw away whole stacks |
| **Shift + Q + right-drag** | Throw away everything except one item |
| **W / S + click** | Move to the upper / lower row of the inventory (Shift: a stack, Alt: the same item) |
| **Ctrl + Shift + Q** | Throw away all of the same item as the one under the cursor |

## Crafting

Works at a crafting table and in the 2×2 crafting grid in the inventory.

### Recipe List (while holding A)

The recipe list appears to the left of the container. You can remember up to **18 entries × 8 pages, 144 in total**.

| Action | Behaviour |
|---|---|
| Wheel | Move the selection one entry at a time |
| **1–9** | Select entry 1–9 |
| **↑ / ↓** | Move one entry at a time |
| **← / →** | Move 9 entries at a time (Shift: 18 at a time) |
| Left-click | Select. Click again to place the ingredients (Shift: fill to the maximum) |
| Right-click | Place the ingredients and craft as well (Shift: craft all, hold Q to throw the result away instead) |
| Middle-click | Clear the crafting grid |

### Registering a Recipe

1. Arrange the ingredients in the crafting grid so the result is showing.
2. **While holding A to show the recipe list, middle-click the result slot** to register it in the selected slot.
3. Middle-clicking the result slot while it is empty clears the recipe in that slot.

### Actions in the Result Slot

| Action | Behaviour |
|---|---|
| Scroll up | Craft once (Shift: same as Shift+click, Alt + Shift: craft as much as possible while restocking ingredients) |
| Scroll down | Place the recipe's ingredients in the grid (Shift: fill to the maximum) |
| Right-click | Craft onto the cursor until it holds one stack |

### Crafting Keys

| Key | Behaviour |
|---|---|
| **Ctrl + C** | Craft as much as possible with the selected recipe |
| **Ctrl + Alt + C (while held)** | **Mass craft**: keep crafting while restocking ingredients, and keep throwing the results away |
| **Ctrl + M** | Move the result to the other inventory |
| **Ctrl + T** | Throw the result away |

#### About Mass Crafting

- By default it crafts **the way the recipe book does** (`massCraftUseRecipeBook`): straight from the inventory, without filling the grid, which takes far fewer requests than filling the grid.
- It keeps going this way while you pick up ingredients (full stacks are used first, and what is refused is tried again).
- Recipes that are not in the recipe book, recipes that use buckets or honey bottles, and servers that refuse it use the grid instead, automatically.
- When a stored ingredient runs out, it changes to **another one the recipe takes as well** (other planks for a piston), also when filling the grid. Turn `craftingAlternativeIngredients` off to use only the stored items.
- Even if the inventory is full of ingredients, it keeps going while throwing the results away.
- To stay in sync with the server, it waits for the server's reply and crafts as much as possible in one round trip.
- The results do not go through the inventory: they are stacked onto the cursor and thrown away together. Only the grid way goes over the inventory while there is a lot left to craft, because that is faster then.
- The speed of crafting with the grid is set by these 3 settings (the recipe book way uses only the maximum operations). The defaults are fast enough while making disconnections unlikely.
  | Setting | Meaning | Default | Maximum |
  |---|---|---|---|
  | `massCraftIterations` (crafts per round) | Maximum number of crafts in one round trip | 72 | 256 |
  | `massCraftRequestBudget` (maximum operations per packet) | Number of operations put in one packet | 90 | 100 |
  | `massCraftThrowLimit` (maximum throws per packet) | Number of crafted items thrown away in one packet | 64 | 64 |
- The actual number of crafts per round trip is set by the maximum operations, and is about 70 at most even at 100. Raising the crafts per round above 72 therefore does not make it faster.
- Some recipes, such as emerald block → emerald, may disconnect at a maximum operations value of 100. If you disconnect, lower it to 90 or below.
- Packing too many operations into one packet disconnects you from the server, so the maximum values are set within the range that does not disconnect (verified on 1.26.60).
- If holding **C** in Ctrl+Alt+C **does nothing**, another program may be using that shortcut. Even then, once you start by pressing C, it keeps going **while Ctrl and Alt are held**. Change the key if it bothers you.

## Trading with Villagers

| Action | Behaviour |
|---|---|
| **Middle-click** a trade in the list | Add to / remove from that villager's favorites |
| **Shift + middle-click** | Add to / remove from the "global favorites" shared by all villagers |
| **Right-click** a trade in the list | Repeat the trade until the ingredients run out or the inventory is full |
| Scroll up on the result slot | Trade once |
| Scroll down on the result slot | Put the ingredients into the ingredient slots (Shift: fill to the maximum) |

- Favorite trades get a star (yellow for per-villager favorites, purple for global favorites).
- A trade added to favorites moves to the top of the list right away.
- Favorites are distinguished by item type, as well as data value and enchantments (a Mending book and an Efficiency book are different trades). Favorites registered before 0.8.0 were judged by type only, so remove and re-add any you want to distinguish.
- Pressing the `villagerTradeFavorites` key (unbound by default) performs all favorite trades at once.

## Automation (TweakerMore)

Found on the "TweakerMore" tab of the settings screen. **All of them are off by default.**

| Feature | Behaviour |
|---|---|
| **Auto Trade** (`autoVillagerTradeFavorites`) | When you open a villager, it performs your favorite trades as much as possible and closes right away. The trading screen is not shown. |
| **Auto Clean Container** (`autoCleanContainer`) | When you open a chest or similar container, it throws away everything inside and closes. |
| **Auto Fill Container** (`autoFillContainer`) | When you open a chest or similar container, it fills it with the item that takes up the most slots in your inventory, then closes. |
| **Put Back Existed Items** (`autoPutBackExistedItem`) | When you open a chest or similar container, it puts back into it every item from your hand that is already inside. The number of slots put back is shown in the action bar. |

- There is a setting to exclude ender chests (`…IgnoreEnderChest`).
- Each one can have its own on/off toggle key (switching it shows the state in the action bar).
- Chests, barrels, shulker boxes, ender chests and villagers are processed **without opening a screen**. Other containers such as hoppers, and servers that refuse this, are processed on a screen that is opened behind the scenes and not shown.
- You can choose what Auto Clean Container drops: with `autoCleanContainerListType` 1 everything but the blacklist, with 2 only the whitelist (0, the default, drops everything).
- Whichever of Auto Clean, Auto Fill and Put Back are on are shown at the top right of the screen (turn it off with `containerProcessorHint`).
- "The same item" means the same enchantments, name and durability as well.
- When several are on, they are tried in the order auto clean → auto fill → put back existed items, and only the first one that does something runs (same as the Java Edition).

### Display Features (TweakerMore)

| Feature | Behaviour |
|---|---|
| **Show Trade Uses** (`villagerOfferUsesDisplay`) | In the trading list, always shows "uses / limit" under each trade's arrow (red when the limit is reached). The Java Edition only shows this on hover; here it is always shown. |
| **Shulker Box Content Hint** (`shulkerBoxItemContentHint`) | Shows the contents as a small item at the bottom-left of a shulker box icon. It shows "*" when there is one item type with different NBT, and "..." when there are several types. A fill bar (red → green) is shown at the right edge. |

- The hint size can be changed with `shulkerBoxItemContentHintScale` (%, default 50).
- Turn on `shulkerBoxItemContentHintShowBarOnMixed` to show the bar on boxes with several item types too.
- Turn on `shulkerBoxItemContentHintCustomNamesOverrideItem` to show, as the hint, the item named by renaming the box on an anvil to an item ID (for example `redstone_block`).

## AmaTweaks Features

These port features from [pugur523/ama-tweaks](https://github.com/pugur523/ama-tweaks). They are on the "AmaTweaks" tab of the settings screen. **All of them are off by default**, and each one can have its own on/off toggle key.

### Auto Restock from Containers (`tweakAutoRestockInventory`, formerly `tweakAutoRestockHotbar`)

Right-clicking a chest, barrel, or shulker box restocks the listed items into your hand stacks to full **without opening the screen**.

- Only stacks that are **already in your hand and not full** are restocked.
- Firework rockets are only restocked when the **flight duration (level) also matches**.
- Default list: firework rockets, golden carrots, bottles of enchanting (editable in the settings screen).
- When there is nothing to restock, the container opens as usual.
- **Alt + right-click** opens it normally without restocking.
- Turn on "only restock from shulker boxes" to skip chests and barrels.
- Works on servers too.

### Name Tags

| Feature | Behaviour |
|---|---|
| **Remove Team Colors** (`tweakMonoTeamColor`) | Removes color codes from player name tags, showing them all in white. Bedrock has no team colors, so this removes colors a server put on names. |
| **Show Own Name Tag** (`tweakShowOwnNameTag`, Bedrock-only) | Shows your own name tag above your head in third-person view. |

- Your own name tag works by disabling, only while in third-person view, the game's "skip yourself" check when it chooses who gets a name tag. Returning to first person, or turning it off, restores the original behaviour.

### Other Features

| Feature | Behaviour |
|---|---|
| **Auto Eat** (`tweakAutoEat`) | When your hunger falls to the threshold or below, it automatically eats food from your inventory. If there is none in the hotbar, it swaps food into the specified slot first and then eats. |
| **Auto Firework Glide** (`tweakAutoFireworkGlide`) | While gliding with an elytra, when your speed drops, it automatically uses the firework rocket with the longest flight duration. |
| **Compact Scoreboard** (`tweakCompactScoreboard`) | Shows sidebar scores in short form, like `1617683 → 1.6M` and `44112 → 44.1K`. |
| **Hold Forward / Back / Left / Right** (`tweakHold…`) | Holds that key down (for AFK movement and similar). |
| **Protect Blocks Underfoot** (`tweakSafeStepProtection`) | While walking forward or sideways, prevents breaking blocks below your feet. |
| **Don't Break Portal Frames** (`tweakPreventBreakingAdjacentPortal`) | Prevents breaking blocks next to a Nether portal (obsidian can still be broken by default). |
| **Don't Place on Portal Sides** (`tweakPreventPlacementOnPortalSides`) | Prevents placing blocks on the sides of a Nether portal. |

## Using the Settings Screen

It is the Java Edition's settings screen, laid out as malilib does it: the whole window, `true` / `false` buttons, the letters of the game's own menus. Close it with Esc.

The buttons use the images of a Java Edition installed on this PC (read while the game runs, not shipped with the mod); without one, the mod draws similar buttons itself.

### Screen Layout

| Area | Contents |
|---|---|
| Upper tabs | One per mod: **Item Scroller** / **TweakerMore** / **AmaTweaks** |
| Lower tabs | The parts of that mod: **All** / **Generic** / **Toggles** / **Hotkeys** (TweakerMore and AmaTweaks have their keys in the row of each toggle). Tab / Shift+Tab also switches them. |
| Search box | Click the magnifier or just type to open it. `modified` shows only changed items. Esc closes it |
| Setting rows | The name on the left, the value in the middle, and **Reset** on the right. Hover over a name to see its description. |

### Language

Choose it under "Item Scroller" → "Generic" → **Language**. It applies right away, to the settings screen and to the messages shown while playing.

**Auto (game)** / **English** / **日本語** / **简体中文** / **繁體中文** / **한국어**

"Auto" follows the game's language (English when it is none of these).

### Controls

| Target | Control |
|---|---|
| `true` / `false` | Click to toggle |
| Number | Click the box to type a value (Enter applies it). The small button next to it switches to a slider and back |
| Text (lists) | Click to edit, Enter to apply, Esc to cancel, right-click to clear. Ctrl+A / C / X / V work |
| Keybind | Click → press the key you want → release all keys to confirm. Esc while waiting, or a right-click, clears it. A key used by another setting is shown in orange; hover over it to see which one |
| Reset | Only active for changed items; restores the default value |

## Saved Files

Everything is saved under `mods/ItemScroller/config/`.

| File | Contents |
|---|---|
| `itemscroller.json` | All settings (saved with the same grouping as the Java Edition) |
| `recipes_<world name>.json` | Registered recipes (becomes `recipes.json` when shared across all worlds) |
| `villager_data_<world name>.json` | Per-villager favorites and global favorites |

> With ModMenu or [ModMenuBE](https://github.com/AFAlimru/ModMenuBE) installed, their Config button opens this screen, on the title screen too.

> With [Harness](https://github.com/liNoyn/Harness) installed, other mods can see and change the hotkeys and options, and mods that show clashing keys include these. Item Scroller does not need Harness.

## Differences from the Java Edition

These points differ from the Java Edition, to fit how Bedrock works.

- **How favorites are saved**: the Java Edition remembers trades by their number, but the number changes when the list is reordered, so this mod remembers them by item type.
- **Where favorites go**: Bedrock's trading list is split by stage, so favorites move to the top of the first stage (trades in stages that are not unlocked yet stay in their original place).
- **Screens during automation**: the Java Edition closes the screen within the same tick; this port opens none for most containers and villagers. Where a screen is opened behind the scenes (hoppers and the like), your character may pause very briefly.
- **Speed check for auto firework use**: the Java Edition has a bug in how it handles the threshold, so this mod judges it as originally intended, with `autoGlideSpeedThreshold` (blocks/second).
- **Portal orientation**: on Bedrock, a portal's orientation is judged from the arrangement of the blocks around it.
- **Settings with no effect**: `villagerTradeListRememberScrollPosition`, `clientCraftingFixOn1.12`, `useRecipeCaching`, `massCraftInhibitMidUpdates`, and `enableScrollingStacksFallback` have no effect on Bedrock, so the settings screen does not show them (they stay in the settings file for compatibility).
- **Keybind details**: malilib's keybind detail settings (on press / allow other keys, and similar) are fixed to the Java Edition's defaults.

## Troubleshooting

| Symptom | What to check |
|---|---|
| The settings screen does not open | Press I + C with no screen open. Check "Item Scroller" → "Hotkeys" to see whether another setting uses the same key (shown in orange). |
| Mass crafting stops partway | Check whether the C key is taken by another program. Change the key, or keep holding Ctrl + Alt. |
| Items are not restocked | Check that you are holding the item you want to restock in a stack that is not full. Also check whether "only restock from shulker boxes" is on. |
| Something behaves oddly | `logs/latest.log` contains entries starting with `[ItemScroller]`. Attach them when reporting a bug. |

## Building

Requirements: [xmake](https://xmake.io/), LLVM (`clang-cl`), Visual Studio 2022 Build Tools (MSVC)

```powershell
xmake f -a x64 -m release -p windows --target_type=client -y
xmake -y
```

`ItemScroller.dll`, `manifest.json`, `modmenu.json`, `lang/`, and `gui/` are output to `bin/ItemScroller/`.

## Acknowledgments

- [LeviLamina](https://github.com/LiteLDev/LeviLamina) by LiteLDev: the mod loader and the game headers ItemScroller is built on.
- [Item Scroller](https://github.com/maruohon/itemscroller) by masa: the Java Edition mod this ports — item moving, crafting, villager trading, and the settings themselves.
- [TweakerMore](https://github.com/Fallen-Breath/tweakermore) by Fallen-Breath (LGPL-3.0): auto trade, auto clean/fill container, put back existed items, trade use display, and the shulker box content hint.
- [AmaTweaks](https://github.com/pugur523/ama-tweaks) by pugur523 (MIT): auto restock, auto eat, auto glide, removing team colors, and the other features in the AmaTweaks category.
- [Praxis](https://github.com/rometet/praxis) by rometet (GPL-3.0): the cursor handling while the settings screen is open (`src/Suppress.cpp`), which follows its StandaloneGuiHost.
- [LHolo](https://github.com/rometet/LHolo) by rometet (GPL-3.0): the client-only material grab behind auto restock without opening a container (`src/SilentRestock.cpp`, written anew here), and the render context that draws nothing while a screen is hidden (`src/Suppress.cpp`).
- [Lamium](https://github.com/amatouhake/lamium) by amatouhake: how the "Use" button input is reproduced, and loading textures at runtime — strings are rasterized with GDI and uploaded as runtime textures the way Lamium uploads its images (`src/Overlay.cpp`).
- [ModMenu](https://github.com/liNoyn/ModMenu) (LGPL-3.0): ships a `modmenu.json` so ModMenu can edit `itemscroller.json` in game.
- [Harness](https://github.com/liNoyn/Harness) (MIT): the headers in `third_party/harness`, for the optional connection to other mods.
- The texts in `lang/`: partly based on the translations of [Item Scroller](https://github.com/sakura-ryoko/itemscroller) (sakura-ryoko, LGPL-3.0) and TweakerMore (LGPL-3.0).
- The mod icon: the icon of masa's [Item Scroller](https://www.curseforge.com/minecraft/mc-mods/item-scroller) (CurseForge page).
- The icons in `gui/`: [malilib](https://github.com/maruohon/malilib) by masa (maruohon), LGPL-3.0. The Java look follows its settings screen.

## License

Source code is licensed under **LGPL-3.0-only** ([LICENSE](LICENSE), [COPYING](COPYING)).

## Contributors

- liNoyn — Bedrock port and maintenance
