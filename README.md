# Item Scroller (LeviLamina クライアント mod)

masa さんの Java 版 **Item Scroller**(pre-rewrite 1.20.x 系)を、Bedrock の LeviLamina Client 向けに移植したものです。
設定項目の名前、初期値、説明文、キーの既定値、レシピ表示の配置計算、クラフトと取引の処理手順は、元のソースに合わせています。
対象は Minecraft Bedrock 1.26.60(Windows / GDK)と LeviLamina 26.60.8 です。

アイテムの移動には、ゲーム自身のクライアント予測の関数(`_handleAutoPlace`、`handlePlaceAmount`、
`_handleDropItem`、`_handleTakePlace`、取引画面の `button.trade_select`)を使います。
パケットは偽造せず、サーバー側でインベントリを管理するサーバーでも動きます。

## 操作(すべて設定画面の Hotkeys タブで変更できます)

### スクロール(スロットの上で、カーソルが空のとき)
| 修飾キー | ホイール上(反対側へ移す) | ホイール下(こちらへ引き込む) |
|---|---|---|
| なし | 1 個 | 同じアイテムを 1 個 |
| `modifierMoveStack`(LEFT_SHIFT) | スタックごと | スタックを満杯にする |
| `modifierMoveMatching`(LEFT_ALT) | 同じアイテムを全部 | 同じアイテムを全部 |
| `modifierMoveEverything`(LEFT_ALT + LEFT_SHIFT) | 全部 | 全部 |

### ドラッグ・クリック
`keyDragMoveStacks`(Shift + 左)、`keyDragMoveOne`(Ctrl + 左)、`keyDragMoveLeaveOne`(Shift + 右)、
`keyDragMoveMatching`(Alt + 左)、`keyMoveEverything`(Alt + Shift + 左)、
`keyDragDropSingle` / `keyDragDropStacks` / `keyDragDropLeaveOne`(Q + 左 / Shift + Q + 左 / Shift + Q + 右)、
`wsMoveUp*` / `wsMoveDown*`(W / S + クリック)、`dropAllMatching`(Ctrl + Shift + Q)。

### クラフト(作業台と、インベントリの 2x2)
- **A を押している間:** コンテナの左側にレシピ一覧を出します。
  - 1 ページ 18 件 × 8 ページで、計 144 件を覚えられます。
  - 選択中の枠は白い枠線で囲まれ、左には材料グリッドを表示します。
  - アイテムにマウスを乗せると名前のツールチップが出ます。
- **選択の切り替え(A を押したまま):**
  - ホイールで 1 つずつ前後します。
  - `1`〜`9` で 1〜9 番を選びます。
  - `↑` / `↓` で 1 つずつ、`←` / `→` で 9 つずつ(Shift で 18 つずつ)動きます。
- **一覧のクリック:**
  - 左クリック:選択します。もう一度クリックすると材料をグリッドに 1 個ずつ置き、Shift を押しながらだと満杯まで置きます。
  - 右クリック:左クリックの動作に加えてクラフトもします。Shift を押しながらだと全部、Q を押しながらだとクラフトした物を捨てます。
  - 中クリック:グリッドを空にします。
- **レシピの保存:** 一覧を出したまま出力欄を中クリックすると、選択中の枠に保存します。出力欄が空のときに中クリックすると、その枠を消します。
- **出力欄でのスクロール:**
  - ホイール上:1 回クラフトします。Shift で Shift クリック相当、Alt + Shift で材料を補充しながらできる限りクラフトします。出力欄が空のときはグリッドを空にします。
  - ホイール下:レシピの材料をグリッドに置きます。Shift だと満杯まで置きます。
- **出力欄の右クリック:** 1 スタックになるまでカーソルにクラフトします。
- **ホットキー:**
  - `craftEverything`(Ctrl + C):選択中のレシピで、できる限りクラフトします。
  - `massCraft`(Ctrl + Alt + C、押している間):大量にクラフトして、完成品を捨てます。
  - `moveCraftResults`(Ctrl + M):完成品を反対側のインベントリへ移します。
  - `throwCraftResults`(Ctrl + T):完成品を捨てます。

### 村人取引
- **取引一覧を中クリック:** その村人のお気に入りに追加・解除します。`modifierToggleVillagerGlobalFavorite`(Shift)を押しながらだと、どの村人にも共通の全体お気に入りになります。
- **取引一覧を右クリック:** 材料がなくなるか、インベントリがいっぱいになるまで取引を繰り返します。
- **お気に入りの印:** 行の右上に星を描きます。村人ごとのお気に入りは黄色、全体お気に入りは紫です。
- **お気に入りを一番上に:** 次に取引画面を開いたときから、お気に入りの取引が一覧の一番上(最初の段階)に並びます。まだ解放されていない段階の取引は元の位置のままです。
- **`villagerTradeFavorites`(既定は未設定):** お気に入りの取引をすべて、できる限り行います。
- **結果欄でのスクロール(`enableScrollingVillager`):**
  - ホイール上:1 回取引します。結果欄が空のときに Shift を押していると、材料欄を空にします。
  - ホイール下:材料を材料欄に入れます。Shift だと満杯まで入れます。

### 設定画面(Praxis の F10 画面と同じ作り)
- **開き方:** プレイ中(画面を何も開いていないとき)に **I + C**。Esc で閉じます。
- **作り:** [Praxis](https://github.com/rometet/praxis) の F10 画面(Dear ImGui)と同じ配色・寸法・フォント(ゲームの smooth フォント)で、タイトルバー付きのウィンドウを描きます。
- **サイドバー:** 「メイン」の **機能** と、「設定」の **キー割当 / 一般設定 / 情報**。機能ページではカテゴリ(クラフト / 移動 / 交易 / 自動化 / その他)と「お気に入りのみ」で絞り込めます。
- **機能(カード):** 各機能がカードで並びます。右下の **ON / OFF** で切り替え、歯車かカードのクリックで詳細、星でお気に入り(先頭に並びます)。
- **機能の詳細:** 大きな ON / OFF ボタン、お気に入り、切替キー、「機能設定」にその機能の設定(チェックボックス / スライダー / キー)が並びます。
  - スライダー: ドラッグ、ホイール(Shift で 10 ずつ)、右クリックか Ctrl+クリックで数値入力。
  - キー: クリックで割り当て(押したキーを全部離すと確定、Esc で取消)、右クリックで解除。
  - 「初期化」: 変えた項目を初期値に戻します。
- **キー割当:** すべてのホットキーを表で表示します(機能・使用場面 / 現在キー / 割当・解除・初期化)。重なったキーはオレンジ色で相手を表示します。
- **検索:** 文字を打つと検索欄に入ります。`modified` で変更した項目だけ(一般設定)。
- **ModMenu から:** `itemscroller.json` を編集できます。

### TweakerMore の機能(設定画面の TweakerMore タブ。どれも初期状態はオフ)
- **`autoVillagerTradeFavorites`:** 村人の取引画面を開くと、お気に入りの取引をできる限り行い、自動で画面を閉じます。
- **`autoCleanContainer`:** チェストなどを開くと、中身を全部捨てて閉じます。
- **`autoFillContainer`:** チェストなどを開くと、インベントリで一番多くのスロットを占めるアイテム(同数の別アイテムがないときだけ)を全部入れて閉じます。`autoFillContainerThreshold` より少ないスロット数のアイテムは使いません。
- **ender chest を除外:** `...IgnoreEnderChest` をオンにすると、エンダーチェストでは動きません。
- **切り替えキー:** `...Toggle` に割り当てたキーで、プレイ中でも各機能をオン / オフできます。チャットに状態が出ます。

### AmaTweaks の機能（設定画面の「機能」→ カテゴリ「AmaTweaks」。どれも初期状態はオフ）
[pugur523/ama-tweaks](https://github.com/pugur523/ama-tweaks)（MIT ライセンス）から移植しました。各機能に ON/OFF の切り替えキーを割り当てられます。
- **`tweakAutoRestockInventory`（旧 `tweakAutoRestockHotbar`）:** チェスト・樽・シュルカーボックスを右クリックすると、画面を開かずに（LHolo の「UIを開かない」取得と同じ仕組み）、`inventoryRestockList` のアイテムを手持ちの同じアイテム（ロケット花火は飛翔時間も同じもの）のスタックへ満タンまで補充します。初期リストはロケット花火・金のニンジン・経験値ボトル。補充するものがなければ普通に開きます。Alt を押しながら右クリックすると補充せずに開きます。サーバーでも動きます。
- **`tweakAutoEat`:** 満腹度が `autoEatThreshold` 以下になったら、ホットバーの食べ物を持って自動で食べ、終わったら元のスロットに戻します。
- **`tweakAutoFireworkGlide`:** エリトラで滑空中、`autoFireworkUseInterval` tick ごとに速度を調べ、`autoGlideSpeedThreshold`（ブロック/秒）以下ならホットバーのロケット花火を使います。
- **`tweakCompactScoreboard`:** サイドバーのスコアを 12345 → 12.3K のように短く表示します。
- **`tweakHoldForward` / `Back` / `Left` / `Right`:** その方向へ歩き続けます。
- **`tweakSafeStepProtection`:** 前や横に歩いている間、足元より下のブロックを壊せなくします。
- **`tweakPreventBreakingAdjacentPortal`:** ネザーポータルに隣接するブロックを壊せなくします。
- **`tweakPreventPlacementOnPortalSides`:** ネザーポータルの側面にブロックを置けなくします。

Java 版との違い：自動で食べる・ロケット花火は、ホットバーにあるものだけを使います（メインインベントリからの入れ替えはしません）。

## 保存されるファイル(`mods/ItemScroller/config/`)
- `itemscroller.json`:設定。Java 版と同じく Generic / Hotkeys / Toggles の 3 つに分けて保存します。
- `recipes_<ワールド名>.json`:レシピ。`craftingRecipesSaveFileIsGlobal` をオンにすると `recipes.json` に保存します。
- `villager_data_<ワールド名>.json`:村人ごとのお気に入りと全体お気に入り。

## Java 版との違い(Bedrock の制約によるもの)
- **お気に入りの並べ替え:** Java 版はお気に入りの登録直後に並べ替えますが、Bedrock では次に取引画面を開いたときに反映されます。Bedrock の一覧は段階ごとに分かれているので、お気に入りは最初の段階の先頭に移します。
- **お気に入りの保存:** Java 版は取引の番号で覚えますが、並べ替えると番号が変わるため、アイテムの種類で覚えます。
- **自動処理の画面:** TweakerMore の自動処理では、画面は描画されませんが、裏では一瞬開いてから閉じます。その間も押している移動キーで歩き続けるようにしています(v0.6.0)。
- **効果のない項目:** `villagerTradeListRememberScrollPosition`、`clientCraftingFixOn1.12`、`useRecipeCaching`、`massCraftInhibitMidUpdates`、`enableScrollingStacksFallback` は、設定画面には並べていますが、Bedrock では効果がありません。
- **キー設定の詳細画面:** malilib にあるキー設定の詳細画面(歯車の枠)は開けません。各ホットキーの設定(押したとき / 他のキーを許すか / 状況)は Java 版の既定値に固定しています。
- **クラフトの速さ:** Bedrock は出力欄の更新が 1 tick 遅れるので、1 回のクラフトに数 tick かかります。大量クラフトや全部クラフトも、Java 版より少しゆっくり進みます。

## ビルド
```powershell
xmake f -a x64 -m release -p windows --target_type=client -y
xmake -y
```
LLVM の `clang-cl` と xmake を PATH に通しておく必要があります。`bin/ItemScroller/` に `ItemScroller.dll`、`manifest.json`、`modmenu.json` が出力されます。
