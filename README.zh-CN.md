<p align="left">
  <a href="README.md">English</a> &nbsp;·&nbsp; <a href="README.ja.md">日本語</a>
</p>

# Item Scroller for LeviLamina

**Version 0.12.1** · **Author: Noyn** · **Windows x64** · **Minecraft 1.26.60**

<p align="center"><img src="assets/icon.png" width="160" alt="Item Scroller for LeviLamina"></p>

masa 的 Java 版模组 **Item Scroller** 的非官方移植，面向 Minecraft **基岩版**的 LeviLamina 客户端。
同时加入了 **TweakerMore**（作者 Fallen-Breath）与 **AmaTweaks**（作者 pugur523）的功能。

用鼠标滚轮或拖动快速移动物品，用登记好的配方大量合成，并自动与村民交易、从箱子补货。

## 目录

1. [系统要求](#系统要求)
2. [安装](#安装)
3. [入门：打开设置界面](#入门打开设置界面)
4. [移动物品](#移动物品)
5. [合成](#合成)
6. [与村民交易](#与村民交易)
7. [自动化（TweakerMore）](#自动化tweakermore)
8. [AmaTweaks 功能](#amatweaks-功能)
9. [使用设置界面](#使用设置界面)
10. [保存的文件](#保存的文件)
11. [与 Java 版的区别](#与-java-版的区别)
12. [故障排除](#故障排除)
13. [构建](#构建)
14. [致谢](#致谢)
15. [许可证](#许可证)

## 系统要求

| 项目 | 支持版本 |
|---|---|
| Minecraft | 基岩版 1.26.60（Windows） |
| LeviLamina | 26.60（客户端版） |
| 游玩方式 | 单人游戏与服务器均可 |

> 移动物品使用游戏本身的操作（与点击、Shift+点击相同）。在由服务器管理物品栏的服务器上也能使用。

## 安装

1. 从 [Releases](../../releases) 下载 `ItemScroller-x.y.z.zip`。
2. 解压 zip，得到 `ItemScroller` 文件夹。
3. 将该文件夹原样放入 LeviLamina 的 `mods` 文件夹。

```
mods/
└─ ItemScroller/
   ├─ ItemScroller.dll
   ├─ manifest.json
   ├─ modmenu.json
   ├─ README.md
   ├─ lang/           ← 设置界面等的各语言文本
   ├─ gui/            ← Java 外观使用的图标（来自 malilib）及其署名
   └─ fonts/          ← 设置界面的字体（Noto Sans JP），附带许可证文本
```

4. 启动游戏即可加载。首次启动时会在 `mods/ItemScroller/config/` 中创建设置。

> 游戏运行中无法覆盖 DLL。更新替换时请先关闭游戏。

## 入门：打开设置界面

游玩中（没有打开任何界面时）按 **I + C** 打开设置界面。按 **Esc** 关闭。

- 每个功能的开关、详细设置与按键绑定都可以在此界面更改。
- 输入即搜索（同时匹配当前显示语言的名称与英语选项名）。

详情见[使用设置界面](#使用设置界面)。

## 移动物品

在物品栏、箱子等容器界面中使用。所有按键都可以在设置界面的「Item Scroller」→「快捷键」更改。

### 滚轮（在格子上、光标上没有物品时）

| 按住的键 | 向上滚动：移到另一侧 | 向下滚动：拉到这一侧 |
|---|---|---|
| 无 | 1 个物品 | 同种物品 1 个 |
| **Shift** | 一整组 | 补满一组 |
| **Alt** | 同种物品全部 | 同种物品全部 |
| **Alt + Shift** | 全部 | 全部 |

### 拖动与点击

| 操作 | 行为 |
|---|---|
| **Shift + 左键拖动** | 将拖过的整组物品一起移动 |
| **Ctrl + 左键拖动** | 从拖过的组中逐个移动 |
| **Shift + 右键拖动** | 移动除 1 个以外的全部 |
| **Alt + 左键拖动** | 将同种物品一起移动 |
| **Alt + Shift + 左键点击** | 移动全部 |
| **Q + 左键拖动** | 逐个丢弃 |
| **Shift + Q + 左键拖动** | 整组丢弃 |
| **Shift + Q + 右键拖动** | 丢弃除 1 个以外的全部 |
| **W / S + 点击** | 移到物品栏的上排 / 下排（Shift：一组，Alt：同种物品） |
| **Ctrl + Shift + Q** | 丢弃与光标下物品同种的全部物品 |

## 合成

可在工作台与物品栏的 2×2 合成格中使用。

### 配方列表（按住 A 时）

配方列表显示在容器左侧。最多可记住 **18 条 × 8 页，共 144 条**。

| 操作 | 行为 |
|---|---|
| 滚轮 | 逐条移动选择 |
| **1–9** | 选择第 1–9 条 |
| **↑ / ↓** | 逐条移动 |
| **← / →** | 每次移动 9 条（Shift：每次 18 条） |
| 左键点击 | 选择。再次点击放入材料（Shift：填到最大） |
| 右键点击 | 放入材料并合成（Shift：全部合成，按住 Q 则改为丢弃产物） |
| 中键点击 | 清空合成格 |

### 登记配方

1. 在合成格中摆好材料，使产物显示出来。
2. **按住 A 显示配方列表时，中键点击产物格**，即可登记到所选位置。
3. 产物格为空时中键点击，会清除该位置的配方。

### 产物格上的操作

| 操作 | 行为 |
|---|---|
| 向上滚动 | 合成一次（Shift：与 Shift+点击相同，Alt + Shift：在补材料的同时尽可能多地合成） |
| 向下滚动 | 将配方的材料放入合成格（Shift：填到最大） |
| 右键点击 | 合成到光标上，直到光标上有一组 |

### 合成按键

| 按键 | 行为 |
|---|---|
| **Ctrl + C** | 用所选配方尽可能多地合成 |
| **Ctrl + Alt + C（按住时）** | **大量合成**：在补材料的同时持续合成，并持续丢弃产物 |
| **Ctrl + M** | 将产物移到另一个物品栏 |
| **Ctrl + T** | 丢弃产物 |

#### 关于大量合成

- 默认**按配方书的方式**合成（`massCraftUseRecipeBook`）：不摆放到合成格，直接用物品栏中的材料成批合成，所需的请求远少于摆放合成格。
- 配方书中没有的配方、使用桶或蜂蜜瓶的配方，以及服务器拒绝时，会自动改用合成格。
- 保存的材料用完后，会改用**同一配方可用的其他材料**（例如活塞可用其他木板），补充合成格时也一样。如只想使用保存的材料，请关闭 `craftingAlternativeIngredients`。
- 即使物品栏被材料填满，也会一边丢弃产物一边继续。
- 为与服务器保持同步，会等待服务器的回复，并在一轮往返中尽可能多地合成。
- 物品栏满时，会将产物叠到光标上再一起丢弃。
- 使用合成格时的速度由以下 3 项设置决定（配方书方式只使用最大操作数）。默认值足够快，同时不易断线。
  | 设置 | 含义 | 默认值 | 最大值 |
  |---|---|---|---|
  | `massCraftIterations`（每轮合成数） | 一轮往返中的最大合成次数 | 72 | 256 |
  | `massCraftRequestBudget`（每包最大操作数） | 一个数据包中放入的操作数 | 90 | 100 |
  | `massCraftThrowLimit`（每包最大丢弃数） | 一个数据包中丢弃的合成产物数 | 64 | 64 |
- 每轮往返的实际合成次数由最大操作数决定，即使设为 100 也最多约 70 次。因此将每轮合成数提高到 72 以上不会更快。
- 绿宝石块 → 绿宝石等部分配方，在最大操作数为 100 时可能断线。如果断线，请降到 90 或以下。
- 一个数据包中塞入过多操作会被服务器断开，因此最大值设定在不会断线的范围内（已在 1.26.60 上验证）。
- 如果按住 Ctrl+Alt+C 中的 **C** **没有反应**，可能是其他程序占用了该快捷键。即使如此，只要先按 C 开始，就会**在按住 Ctrl 与 Alt 期间**持续。在意的话请更改按键。

## 与村民交易

| 操作 | 行为 |
|---|---|
| **中键点击**列表中的交易 | 加入 / 移出该村民的收藏 |
| **Shift + 中键点击** | 加入 / 移出所有村民共享的「全局收藏」 |
| **右键点击**列表中的交易 | 重复交易，直到材料用完或物品栏满 |
| 在产物格向上滚动 | 交易一次 |
| 在产物格向下滚动 | 将材料放入材料格（Shift：填到最大） |

- 收藏的交易会带星标（单个村民的收藏为黄色，全局收藏为紫色）。
- 加入收藏的交易会立即移到列表顶部。
- 收藏按物品种类，以及数据值与附魔区分（修补的书与效率的书是不同的交易）。0.8.0 之前登记的收藏仅按种类判断，想区分的请移出后重新加入。
- 按下 `villagerTradeFavorites` 按键（默认未绑定）会一次执行所有收藏交易。

## 自动化（TweakerMore）

位于设置界面的「TweakerMore」标签页。**全部默认关闭。**

| 功能 | 行为 |
|---|---|
| **自动交易** (`autoVillagerTradeFavorites`) | 打开村民时，尽可能执行收藏交易并立即关闭。不显示交易界面。 |
| **自动清空容器** (`autoCleanContainer`) | 打开箱子等容器时，丢弃其中全部物品并关闭。 |
| **自动填充容器** (`autoFillContainer`) | 打开箱子等容器时，用物品栏中占用格数最多的物品将其填满，然后关闭。 |
| **放回已有物品** (`autoPutBackExistedItem`) | 打开箱子等容器时，将手上所有容器中已有的物品放回去。放回的格数会显示在动作栏。 |

- 有排除末影箱的设置（`…IgnoreEnderChest`）。
- 每个功能都可以设置自己的开关按键（切换时在动作栏显示状态）。
- 箱子、木桶、潜影盒、末影箱与村民**不打开界面**即可处理。漏斗等其他容器，以及服务器拒绝时，会在后台打开界面处理（不会显示）。
- 可以选择自动清空时丢弃的物品：`autoCleanContainerListType` 为 1 时丢弃黑名单以外的物品，为 2 时只丢弃白名单中的物品（默认 0 为全部丢弃）。
- 自动清空、自动填充、放回已有物品中已开启的功能会显示在屏幕右上角（可用 `containerProcessorHint` 关闭）。
- 「相同物品」要求附魔、名称与耐久也相同。
- 多个功能同时开启时，按自动清空 → 自动填充 → 放回已有物品的顺序尝试，只运行第一个实际执行的功能（与 Java 版相同）。

### 显示功能（TweakerMore）

| 功能 | 行为 |
|---|---|
| **显示交易次数** (`villagerOfferUsesDisplay`) | 在交易列表中，始终在每个交易的箭头下方显示「已用次数 / 上限」（达到上限时为红色）。Java 版仅在悬停时显示；这里始终显示。 |
| **潜影盒内容提示** (`shulkerBoxItemContentHint`) | 在潜影盒图标的左下角以小物品显示内容。一种物品但 NBT 不同时显示「*」，多种物品时显示「...」。右端显示填充条（红 → 绿）。 |

- 提示大小可用 `shulkerBoxItemContentHintScale` 更改（%，默认 50）。
- 开启 `shulkerBoxItemContentHintShowBarOnMixed` 后，多种物品的盒子也会显示填充条。
- 开启 `shulkerBoxItemContentHintCustomNamesOverrideItem` 后，可在铁砧上将盒子重命名为物品 ID（例如 `redstone_block`），以该物品作为提示显示。

## AmaTweaks 功能

移植自 [pugur523/ama-tweaks](https://github.com/pugur523/ama-tweaks) 的功能。位于设置界面的「AmaTweaks」标签页。**全部默认关闭**，每个功能都可以设置自己的开关按键。

### 从容器自动补货 (`tweakAutoRestockInventory`，原 `tweakAutoRestockHotbar`)

右键点击箱子、木桶或潜影盒，**不打开界面**即可将列表中的物品补满到手上的组。

- 只补**已经在手上且未满**的组。
- 烟花火箭仅在**飞行时长（等级）也相同**时补货。
- 默认列表：烟花火箭、金胡萝卜、附魔之瓶（可在设置界面编辑）。
- 没有可补的物品时，容器照常打开。
- **Alt + 右键点击**不补货，正常打开。
- 开启「仅从潜影盒补货」可跳过箱子与木桶。
- 在服务器上也能使用。

### 名称标签

| 功能 | 行为 |
|---|---|
| **去除队伍颜色** (`tweakMonoTeamColor`) | 去除玩家名称标签的颜色代码，全部以白色显示。基岩版没有队伍颜色，因此去除的是服务器加在名字上的颜色。 |
| **显示自己的名称标签** (`tweakShowOwnNameTag`，基岩版独有) | 在第三人称视角下，在自己头顶也显示名称标签。 |

- 自己的名称标签通过仅在第三人称视角下禁用游戏选择名称标签对象时的「跳过自己」检查来实现。回到第一人称或关闭该功能后，恢复原有行为。

### 其他功能

| 功能 | 行为 |
|---|---|
| **自动进食** (`tweakAutoEat`) | 饥饿值降到阈值或以下时，自动吃物品栏中的食物。快捷栏中没有食物时，先将食物换到指定槽位再吃。 |
| **自动烟花滑翔** (`tweakAutoFireworkGlide`) | 用鞘翅滑翔时速度下降，自动使用飞行时长最长的烟花火箭。 |
| **紧凑计分板** (`tweakCompactScoreboard`) | 以短形式显示侧边栏分数，如 `1617683 → 1.6M`、`44112 → 44.1K`。 |
| **按住前进 / 后退 / 左 / 右** (`tweakHold…`) | 按住该按键（用于挂机移动等）。 |
| **保护脚下方块** (`tweakSafeStepProtection`) | 向前或向侧面行走时，防止破坏脚下的方块。 |
| **不破坏传送门边框** (`tweakPreventBreakingAdjacentPortal`) | 防止破坏下界传送门旁边的方块（默认仍可破坏黑曜石）。 |
| **不在传送门侧面放置** (`tweakPreventPlacementOnPortalSides`) | 防止在下界传送门的侧面放置方块。 |

## 使用设置界面

界面有两种外观，在「Item Scroller」→「通用」→ **外观** 中切换：

- **OreUI**（默认）：与 [MiniHUD](https://github.com/liNoyn/MiniHUD) 的界面相同，采用 Java 版设置界面（malilib）的布局，以基岩版新 UI 的外观绘制。
- **Java**：按 malilib 的布局呈现的 Java 版界面：铺满全屏、`true` / `false` 按钮、游戏的像素字体，按 Esc 关闭。按钮图片在游戏运行时从本机安装的 Java 版中读取（模组本身不附带）；没有安装 Java 版时，由模组绘制相似的按钮。下表说明的是 OreUI 界面。

### 界面布局

| 区域 | 内容 |
|---|---|
| 上排标签页 | 每个模组一个：**Item Scroller** / **TweakerMore** / **AmaTweaks** |
| 下排标签页 | 该模组内的分组：**全部** / **通用** / **功能开关** / **快捷键**（TweakerMore 与 AmaTweaks 的按键位于各开关所在的行）。Tab / Shift+Tab 也可切换。 |
| 搜索框 | 输入进入搜索框。输入 `modified` 只显示已更改的项目 |
| 设置行 | 左侧为名称，中间为值，右侧为 **重置**。将光标悬停在名称上可查看说明。 |

### 语言

在「Item Scroller」→「通用」→ **语言** 中选择，立即应用到设置界面与游玩中的消息。

**自动（游戏）** / **English** / **日本語** / **简体中文** / **繁體中文** / **한국어**

「自动」跟随游戏语言（不属于以上语言时为英语）。

### 操作

| 对象 | 操作 |
|---|---|
| 开关（开 / 关） | 点击切换 |
| 数值 | 拖动滑杆，或使用滚轮（Shift：以 10 为步进）。点击数值框可输入数值（Enter 确认） |
| 文本（列表） | 点击编辑，Enter 确认，Esc 取消，右键点击清空。支持 Ctrl+A / C / X / V |
| 按键绑定 | 点击 → 按下想要的按键 → 松开所有按键确认。Esc 取消，右键点击清除。被其他设置使用的按键以红色显示，悬停可查看是哪个设置 |
| 重置 | 仅对已更改的项目有效；恢复默认值 |

## 保存的文件

全部保存在 `mods/ItemScroller/config/` 下。

| 文件 | 内容 |
|---|---|
| `itemscroller.json` | 全部设置（以与 Java 版相同的分组保存） |
| `recipes_<world name>.json` | 登记的配方（在所有世界共享时为 `recipes.json`） |
| `villager_data_<world name>.json` | 每个村民的收藏与全局收藏 |

> 如果安装了 ModMenu，也可以从那里编辑 `itemscroller.json`。

## 与 Java 版的区别

以下几点为适应基岩版的工作方式而与 Java 版不同。

- **收藏的保存方式**：Java 版按编号记住交易，但列表重排后编号会变，因此本模组按物品种类记住。
- **收藏的位置**：基岩版的交易列表按阶段划分，因此收藏移到第一阶段的顶部（尚未解锁阶段的交易保持原位）。
- **自动化期间的界面**：Java 版在同一 tick 内关闭界面；本模组对大多数容器与村民不打开界面。在后台打开界面时（漏斗等），角色可能会极短暂地停顿。
- **自动使用烟花的速度检查**：Java 版在阈值处理上有 bug，因此本模组按原意用 `autoGlideSpeedThreshold`（方块/秒）判断。
- **传送门方向**：基岩版根据周围方块的排列判断传送门的方向。
- **无效的设置**：`villagerTradeListRememberScrollPosition`、`clientCraftingFixOn1.12`、`useRecipeCaching`、`massCraftInhibitMidUpdates` 与 `enableScrollingStacksFallback` 在基岩版上无效，因此不在设置界面中显示（为兼容仍保留在设置文件中）。
- **按键绑定详情**：malilib 的按键绑定详情设置（按下时 / 允许其他按键等）固定为 Java 版的默认值。

## 故障排除

| 现象 | 检查事项 |
|---|---|
| 设置界面打不开 | 在没有打开任何界面时按 I + C。查看「Item Scroller」→「快捷键」，确认是否有其他设置使用同一按键（以红色显示）。 |
| 大量合成中途停止 | 检查 C 键是否被其他程序占用。更改按键，或继续按住 Ctrl + Alt。 |
| 物品没有补货 | 确认手上拿着想补货的物品，且该组未满。也要检查「仅从潜影盒补货」是否开启。 |
| 行为异常 | `logs/latest.log` 中有以 `[ItemScroller]` 开头的条目。报告 bug 时请附上。 |

## 构建

要求：[xmake](https://xmake.io/)、LLVM（`clang-cl`）、Visual Studio 2022 Build Tools（MSVC）

```powershell
xmake f -a x64 -m release -p windows --target_type=client -y
xmake -y
```

`ItemScroller.dll`、`manifest.json`、`modmenu.json`、`lang/` 与 `fonts/` 输出到 `bin/ItemScroller/`。

## 致谢

- [LeviLamina](https://github.com/LiteLDev/LeviLamina) by LiteLDev：ItemScroller 所基于的模组加载器与游戏头文件。
- [Item Scroller](https://github.com/maruohon/itemscroller) by masa：本模组移植的 Java 版模组——物品移动、合成、村民交易以及设置本身。
- [TweakerMore](https://github.com/Fallen-Breath/tweakermore) by Fallen-Breath (LGPL-3.0)：自动交易、自动清空/填充容器、放回已有物品、交易次数显示与潜影盒内容提示。
- [AmaTweaks](https://github.com/pugur523/ama-tweaks) by pugur523 (MIT)：自动补货、自动进食、自动滑翔、去除队伍颜色，以及 AmaTweaks 分类中的其他功能。
- [Praxis](https://github.com/rometet/praxis) by rometet (GPL-3.0)：设置界面打开期间的光标处理（`src/Suppress.cpp`），参照其 StandaloneGuiHost。
- [LHolo](https://github.com/rometet/LHolo) by rometet (GPL-3.0)：不打开容器的自动补货背后的仅客户端材质获取（`src/SilentRestock.cpp`，在此重新编写），以及界面隐藏时不绘制任何内容的渲染上下文（`src/Suppress.cpp`）。
- [Lamium](https://github.com/amatouhake/lamium) by amatouhake：「使用」按钮输入的再现方式，以及运行时加载纹理——字符串用 GDI 光栅化，并以 Lamium 上传图片的方式作为运行时纹理上传（`src/Overlay.cpp`）。
- [ModMenu](https://github.com/liNoyn/ModMenu) (LGPL-3.0)：附带 `modmenu.json`，使 ModMenu 能在游戏内编辑 `itemscroller.json`。
- `lang/` 中的文本：部分基于 [Item Scroller](https://github.com/sakura-ryoko/itemscroller)（sakura-ryoko，LGPL-3.0）与 TweakerMore（LGPL-3.0）的翻译。
- `fonts/` 中的附带字体：Noto Sans JP（Google），采用 **SIL Open Font License 1.1**（见 `assets/fonts/THIRD_PARTY_FONTS.md`）。
- 模组图标：来自 masa 的 [Item Scroller](https://www.curseforge.com/minecraft/mc-mods/item-scroller)（CurseForge 页面）。
- `gui/` 中的图标：masa (maruohon) 的 [malilib](https://github.com/maruohon/malilib)（LGPL-3.0）。Java 外观参照其设置界面。

## 许可证

源码采用 **LGPL-3.0-only** 许可证（[LICENSE](LICENSE)、[COPYING](COPYING)）。

## Contributors

- liNoyn — Bedrock port and maintenance
