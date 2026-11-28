// Overlays: the crafting recipe view (RenderEventHandler), villager favorite
// stars (MixinMerchantScreen) and the malilib-style config screen (GuiConfigs).

#include "Overlay.h"

#include "Config.h"
#include "Crafting.h"
#include "Hotkey.h"
#include "Inv.h"
#include "Suppress.h"
#include "Trading.h"
#include "mod/ItemScrollerMod.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <fstream>
#include <filesystem>
#include <mutex>
#include <optional>
#include <set>
#include <sstream>
#include <unordered_map>
#include <string>
#include <vector>

#include <Windows.h>

#include "ll/api/service/TargetedBedrock.h"

#include "mc/client/game/ClientInstance.h"
#include "mc/client/game/IMinecraftGame.h"
#include "mc/client/gui/CaretMeasureData.h"
#include "mc/client/gui/Font.h"
#include "mc/client/gui/FontHandle.h"
#include "mc/client/gui/FontRepository.h"
#include "mc/client/gui/TextAlignment.h"
#include "mc/client/gui/TextMeasureData.h"
#include "mc/client/gui/controls/UIControl.h"
#include "mc/client/gui/controls/VisualTree.h"
#include "mc/client/gui/screens/ScreenView.h"
#include "mc/client/gui/screens/controllers/ContainerScreenController.h"
#include "mc/client/gui/controls/UIMaterialType.h"
#include "mc/client/gui/controls/renderers/InventoryItemRenderer.h"
#include "mc/client/gui/screens/BatchClippingState.h"
#include "mc/client/gui/screens/BatchKey.h"
#include "mc/client/gui/screens/ComponentRenderBatch.h"
#include "mc/client/gui/screens/UIBatchType.h"
#include "mc/client/renderer/BaseActorRenderContext.h"
#include "mc/client/renderer/actor/ItemRenderChunkType.h"
#include "mc/client/renderer/actor/ItemRenderer.h"
#include "mc/deps/core/file/PathView.h"
#include "mc/deps/core/resource/ResourceLocation.h"
#include "mc/client/renderer/TextureGroup.h"
#include "mc/deps/core/container/Blob.h"
#include "mc/deps/core/image/Image.h"
#include "mc/deps/core/resource/ResourceFileSystem.h"
#include "mc/deps/core_graphics/ImageBuffer.h"
#include "mc/deps/minecraft_renderer/renderer/BedrockTextureData.h"
#include "mc/deps/minecraft_renderer/renderer/IsMissingTexture.h"
#include "mc/deps/minecraft_renderer/renderer/TexturePtr.h"
#include "mc/deps/minecraft_renderer/resources/ClientTexture.h"
#include "mc/world/item/Item.h"

#include <cstddef>
#include <cstring>
#include <memory>
#include <new>
#include "mc/client/renderer/screen/MinecraftUIRenderContext.h"
#include "mc/deps/core/math/Color.h"
#include "mc/deps/core/string/HashedString.h"
#include "mc/deps/input/RectangleArea.h"
#include "mc/world/containers/managers/controllers/ContainerManagerController.h"
#include "mc/world/item/ItemStack.h"

#define ITEM_SCROLLER_VERSION "0.8.1"

namespace item_scroller::overlay {

std::atomic<bool> gConfigOpen{false};
std::atomic<bool> gRecipeViewShown{false};
std::atomic<int>  gHoveredRecipe{-1};
std::atomic<bool> gTextFocus{false};
std::atomic<bool> gConfigRefocus{false};
std::atomic<bool> gConfigCloseRequest{false};

namespace {

// ===========================================================================
// Painter: everything in ScreenView units (the same space as the pointer).
// ===========================================================================

// UI depth layer for item icons. At 0 the near half of block cubes is clipped
// away; 17 is what the inventory renderers use (also Lamium / Praxis).
constexpr int kItemZ = 17;

mce::Color argb(unsigned c) {
    return mce::Color{((c >> 16) & 0xFF) / 255.0f, ((c >> 8) & 0xFF) / 255.0f, (c & 0xFF) / 255.0f, 1.0f};
}
float alphaOf(unsigned c) { return ((c >> 24) & 0xFF) / 255.0f; }

struct Painter {
    MinecraftUIRenderContext& ui;
    Font&                     font;

    void rect(float x, float y, float w, float h, unsigned c) {
        if (w <= 0 || h <= 0) return;
        ui.fillRectangle(RectangleArea{x, x + w, y, y + h}, argb(c), alphaOf(c));
    }
    void outline(float x, float y, float w, float h, unsigned c) {
        rect(x, y, w, 1, c);
        rect(x, y + h - 1, w, 1, c);
        rect(x, y + 1, 1, h - 2, c);
        rect(x + w - 1, y + 1, 1, h - 2, c);
    }
    void text(float x, float y, std::string s, unsigned c, bool shadow, float scale = 1.0f, float w = 1000.0f) {
        TextMeasureData const  measure{scale, 0.0f, shadow, false, false, ui::TextAlignment::Left};
        CaretMeasureData const caret{-1, false};
        ui.drawText(font, RectangleArea{x, x + w, y, y + 10 * scale}, std::move(s), argb(c), alphaOf(c), ui::TextAlignment::Left, measure, caret);
    }
    float width(std::string const& s, float scale = 1.0f) {
        int w = 0;
        try {
            w = ui.getLineLength(font, s, scale, false);
        } catch (...) {}
        if (w <= 0) w = static_cast<int>(s.size() * 6 * scale);
        return static_cast<float>(w);
    }
    void flushRects() {
        static HashedString const material{"ui_flush"};
        ui.flushImages(argb(0xFFFFFFFF), 1.0f, material);
    }
    void flushText() { ui.flushText(0.0f, std::nullopt); }

    void items(std::vector<std::tuple<ItemStack const*, float, float, float>> const& list) {
        if (list.empty()) return;
        auto* renderer = ui.mClient.getItemRenderer();
        if (!renderer) return;
        // flush a pending image batch before the item renderer emits meshes
        rect(-10000.f, -10000.f, 1.f, 1.f, 0xFFFFFFFF);
        flushRects();
        BaseActorRenderContext rc(ui.mScreenContext, ui.mClient, ui.mClient.getMinecraftGame_DEPRECATED());

        // Vanilla slots draw block models and flat item sprites inside a shared-mesh
        // batch bound to the terrain / item atlas; drawn directly, block cubes lose
        // faces. Everything else (glint, banners, heads ...) uses the direct path.
        constexpr int kBlock = 0, kFlat = 2;
        std::vector<int> chunks(list.size(), -1);
        for (size_t i = 0; i < list.size(); ++i) {
            auto const* stack = std::get<0>(list[i]);
            if (!stack || stack->isNull() || !stack->mItem) continue;
            try {
                bool glint = stack->mItem->isGlint(*stack);
                chunks[i]  = glint ? -2 : static_cast<int>(InventoryItemRenderer::getRenderTypeFromItem(*stack));
            } catch (...) {
                chunks[i] = -2;
            }
        }
        auto direct = [&](size_t i, bool foil) {
            auto const& [stack, x, y, scale] = list[i];
            try {
                renderer->renderGuiItemNew(rc, *stack, 0, x, y, foil, 1.0f, 1.0f, scale, kItemZ);
            } catch (...) {}
        };
        for (size_t i = 0; i < list.size(); ++i) {
            if (chunks[i] != -2) continue;
            direct(i, false);
            direct(i, true);
        }
        for (int chunk : {kBlock, kFlat}) {
            if (std::find(chunks.begin(), chunks.end(), chunk) == chunks.end()) continue;
            try {
                SharedMeshBatch batch(chunk == kBlock ? "atlas.terrain" : "atlas.items");
                ui.beginSharedMeshBatch(batch.get());
                for (size_t i = 0; i < list.size(); ++i) {
                    if (chunks[i] != chunk) continue;
                    auto const& [stack, x, y, scale] = list[i];
                    renderer->renderGuiItemInChunk(
                        rc,
                        static_cast<ItemRenderChunkType>(chunk),
                        *stack,
                        x,
                        y,
                        1.0f,
                        chunk == kBlock ? 0.0f : 1.0f, // the values vanilla slots pass per chunk type
                        scale,
                        0,
                        false,
                        kItemZ,
                        std::nullopt
                    );
                }
                ui.endSharedMeshBatch(batch.get());
            } catch (...) {}
        }
        for (size_t i = 0; i < list.size(); ++i) {
            if (chunks[i] >= 0 && chunks[i] != kBlock && chunks[i] != kFlat) direct(i, false);
        }
    }

    // A ComponentRenderBatch configured like the one a vanilla inventory slot uses.
    // The game exposes no usable constructor, so it is built in zeroed storage.
    class SharedMeshBatch {
    public:
        explicit SharedMeshBatch(char const* atlas) {
            std::memset(mStorage, 0, sizeof(mStorage));
            auto& batch = get();
            alignas(BatchClippingState) std::byte clip[sizeof(BatchClippingState)]{};
            auto* key = ::new (std::addressof(batch.mBatchKey.get()))
                BatchKey(kItemZ, 1.0f, *std::launder(reinterpret_cast<BatchClippingState*>(clip)));
            key->mBatchType      = UIBatchType::SharedMesh;
            key->mUIMaterialType = UIMaterialType::Item;
            auto& location       = key->mResourceLocations.get()[0];
            std::destroy_at(&location);
            ::new (&location) ResourceLocation(Core::PathView(atlas));
            batch.mIsDirty                = true;
            batch.mRequiresPreRenderSetup = false;
            batch.mRenderPass             = 0;
            ::new (std::addressof(batch.mCustomRenderInstances.get())) std::vector<CustomRenderComponent*>();
            ::new (std::addressof(batch.mSpriteInstances.get())) std::vector<SpriteComponent*>();
            ::new (std::addressof(batch.mTextInstances.get())) std::vector<TextComponent*>();
        }
        ~SharedMeshBatch() { std::destroy_at(&get()); }
        SharedMeshBatch(SharedMeshBatch const&)            = delete;
        SharedMeshBatch& operator=(SharedMeshBatch const&) = delete;
        ComponentRenderBatch& get() { return *std::launder(reinterpret_cast<ComponentRenderBatch*>(mStorage)); }

    private:
        alignas(ComponentRenderBatch) std::byte mStorage[sizeof(ComponentRenderBatch)];
    };
};

std::vector<std::string> splitLines(std::string const& s) {
    std::vector<std::string> out;
    std::stringstream        ss(s);
    std::string              line;
    while (std::getline(ss, line, '\n')) out.push_back(line);
    return out;
}

// malilib RenderUtils.drawHoverText / vanilla tooltip look
void tooltip(Painter& p, float px, float py, float sw, float sh, std::vector<std::string> const& lines) {
    if (lines.empty()) return;
    float w = 0;
    for (auto const& l : lines) w = std::max(w, p.width(l));
    float h = lines.size() * 10.0f - 2;
    float x = px + 12, y = std::max(8.0f, py - h - 6);
    if (x + w + 4 > sw) x = std::max(4.0f, px - 16 - w);
    if (y + h + 6 > sh) y = sh - h - 6;
    p.rect(x - 3, y - 4, w + 6, 1, 0xF0100010);
    p.rect(x - 3, y + h + 3, w + 6, 1, 0xF0100010);
    p.rect(x - 3, y - 3, w + 6, h + 6, 0xF0100010);
    p.rect(x - 4, y - 3, 1, h + 6, 0xF0100010);
    p.rect(x + w + 3, y - 3, 1, h + 6, 0xF0100010);
    p.outline(x - 3, y - 3, w + 6, h + 6, 0x505000FF);
    for (size_t i = 0; i < lines.size(); ++i) p.text(x, y + i * 10.0f, lines[i], 0xFFFFFFFF, false);
}

struct Rect {
    float x = 0, y = 0, w = 0, h = 0;
    [[nodiscard]] bool contains(float px, float py) const { return w > 0 && px >= x && px < x + w && py >= y && py < y + h; }
    [[nodiscard]] bool empty() const { return w <= 0 || h <= 0; }
};

Rect controlRect(UIControl& c) {
    if (c.mCachedPositionDirty) c._setCachedPosition();
    glm::vec2 pos = c.mCachedPosition, size = c.mSize;
    return {pos.x, pos.y, size.x, size.y};
}

bool shown(UIControl const& c) { return (static_cast<int>(c.mVisible) & 1) != 0; }

// ===========================================================================
// Recipe view (RenderEventHandler.renderRecipeView)
// ===========================================================================

float containerLeft(ScreenView& view, float sw) {
    if (auto* tree = view.mVisualTree.get()) {
        for (auto const* name : {"player_inventory", "root_panel", "inventory_panel_bottom_half_with_label", "common_panel"}) {
            auto c = tree->getControlByName(name, true);
            if (!c) continue;
            auto r = controlRect(*c);
            if (!r.empty() && r.x > 0) return r.x;
        }
    }
    return (sw - 176) / 2;
}

void drawRecipeView(Painter& p, ScreenView& view, float sw, float sh, float px, float py) {
    // calculateRecipePositions
    float guiLeft     = containerLeft(view, sw);
    int   columns     = 2;
    float gapScale    = 1.0f - 2.0f / 18.0f;
    int   maxStackV   = static_cast<int>((sh / (9 + 1.2f)) * gapScale);
    int   maxStackH   = static_cast<int>(((guiLeft - columns * (12 + 4)) / (columns + 3 + 0.8f)) * gapScale);
    int   stackDim    = std::max(1, std::min(maxStackV, maxStackH));
    float scale       = stackDim / 16.0f;
    float listX       = guiLeft - static_cast<int>((columns * (16 + 12 + 4) + 2) * scale);
    float listY       = static_cast<int>(18 * scale);
    int   first       = crafting::firstVisible();
    int   sel         = crafting::selected();
    auto  L           = [&](float v) { return v * scale; }; // local -> screen offset

    // hovered entry (getHoveredRecipeId)
    int hovered = -1;
    for (int i = 0; i < crafting::kPerPage && hovered < 0; ++i) {
        int   row = i % 9, col = i / 9;
        float sx  = listX + static_cast<int>((col * 32 + 4 + 12) * scale);
        float sy  = listY + static_cast<int>(row * 18 * scale);
        if (px >= sx && px <= sx + stackDim && py >= sy && py <= sy + stackDim) hovered = first + i;
    }
    gHoveredRecipe = hovered;

    std::vector<std::tuple<ItemStack const*, float, float, float>> icons;
    auto renderStackAt = [&](crafting::RecipeItem const& item, float lx, float ly, bool border) {
        float x = listX + L(lx), y = listY + L(ly);
        if (border) p.outline(x - L(1), y - L(1), L(18), L(18), 0xFFFFFFFF);
        p.rect(x, y, L(16), L(16), 0x20FFFFFF);
        if (auto const* s = crafting::displayStack(item)) icons.emplace_back(s, x, y, scale);
    };

    for (int i = 0; i < crafting::kPerPage; ++i) {
        int   id  = first + i;
        int   row = i % 9, col = i / 9;
        float x   = col * 32 + 4 + 12;
        renderStackAt(crafting::recipe(id).result, x, row * 18.0f, id == sel);
    }
    // ingredient grid of the hovered (or selected) recipe
    int  shownId = hovered >= 0 ? hovered : sel;
    auto const& shownRecipe = crafting::recipe(shownId);
    int  dim  = static_cast<int>(std::ceil(std::sqrt(static_cast<double>(shownRecipe.cells.size()))));
    bool grid = on(opt::craftingRenderRecipeItems) && shownRecipe.valid() && dim > 0;
    if (grid) {
        for (size_t i = 0; i < shownRecipe.cells.size(); ++i) {
            float x = -3 * 17 + 2 + static_cast<float>(i % dim) * 17, y = 3 * 18 + static_cast<float>(i / dim) * 17;
            renderStackAt(shownRecipe.cells[i], x, y, false);
        }
    }
    p.items(icons);

    // texts
    char page[64];
    std::snprintf(page, sizeof(page), "Page %d / %d", first / crafting::kPerPage + 1, crafting::kPages);
    p.text(listX + L(16), listY + L(-12), page, 0xC0C0C0C0, false, scale);
    for (int i = 0; i < crafting::kPerPage; ++i) {
        int   id = first + i, row = i % 9, col = i / 9;
        auto  s  = std::to_string(id + 1);
        float x  = col * 32 + 4 + 12;
        float tw = p.width(s, 0.75f) / scale;
        p.text(listX + L(x - tw - 2), listY + L(row * 18.0f + 5), s, 0xFFC0C0C0, false, 0.75f * scale);
    }

    // tooltips
    std::vector<std::string> tip;
    if (hovered >= 0) {
        if (auto const& r = crafting::recipe(hovered); r.valid()) tip.push_back(r.result.name);
    } else if (grid) {
        auto const& r  = crafting::recipe(sel);
        float       gx = listX - static_cast<int>(49 * scale), gy = listY + static_cast<int>(54 * scale);
        int         pitch = static_cast<int>(17 * scale), cell = static_cast<int>(16 * scale);
        for (size_t i = 0; i < r.cells.size(); ++i) {
            float cx = gx + (i % dim) * pitch, cy = gy + (i / dim) * pitch;
            if (px >= cx && px < cx + cell && py >= cy && py < cy + cell && !r.cells[i].empty()) tip.push_back(r.cells[i].name);
        }
    }
    if (!tip.empty()) tooltip(p, px, py, sw, sh, tip);
}

// ===========================================================================
// Villager favorite stars (MixinMerchantScreen.drawFavoriteMarkers)
// ===========================================================================

void star(Painter& p, float x, float y, float s, unsigned c) {
    static char const* rows[5] = {"..#..", ".###.", "#####", ".###.", "#...#"};
    for (int r = 0; r < 5; ++r) {
        for (int k = 0; k < 5; ++k) {
            if (rows[r][k] == '#') p.rect(x + k * s, y + r * s, s, s, c);
        }
    }
}

// The arrow between the costs and the result in a trade row (Java: x + 50 .. x + 65
// of the offer button); found by name, else the middle of the row.
Rect tradeArrowRect(UIControl& holder, Rect const& row) {
    std::vector<UIControl*> stack{&holder};
    while (!stack.empty()) {
        auto* c = stack.back();
        stack.pop_back();
        std::string name = c->mName.get();
        std::transform(name.begin(), name.end(), name.begin(), [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
        if (c != &holder && name.find("arrow") != std::string::npos && shown(*c)) {
            auto r = controlRect(*c);
            if (!r.empty()) return r;
        }
        for (auto const& child : c->mChildren.get()) {
            if (child) stack.push_back(child.get());
        }
    }
    static bool logged = false;
    if (!logged) {
        logged = true;
        std::string names;
        for (auto const& child : holder.mChildren.get()) {
            if (child) names += child->mName.get() + " ";
        }
        ItemScrollerMod::getInstance().getSelf().getLogger().info("villagerOfferUsesDisplay: no arrow control in the trade row ({})", names);
    }
    return Rect{row.x + row.w * 0.35f, row.y, row.w * 0.3f, row.h};
}

void drawTradeMarks(Painter& p, Ctx& ctx, ScreenView& view, float px, float py, bool draw) {
    auto* tree = view.mVisualTree.get();
    if (!tree) return;
    auto list = tree->getControlByName("trade_selector_stack_panel", true);
    if (!list) return;
    // the scrolling parent clips the list
    Rect clip{-1e6f, -1e6f, 2e6f, 2e6f};
    for (auto parent = list->mParent.lock(); parent; parent = parent->mParent.lock()) {
        if (parent->mClipsChildren) {
            clip = controlRect(*parent);
            break;
        }
    }
    int              hoverTier = -1, hoverRow = -1;
    int              tier      = -1;
    std::vector<int> rowsPerTier;
    bool features  = on(opt::enableVillagerTradeFeatures);
    for (auto const& panel : list->mChildren.get()) {
        if (!panel || panel->mName.get() != "tier_stack_panel") continue;
        ++tier;
        rowsPerTier.push_back(0);
        if (!shown(*panel)) continue;
        std::shared_ptr<UIControl> rows;
        for (auto const& c : panel->mChildren.get()) {
            if (c && shown(*c) && c->mName.get() == "trade_toggle_stack_panel") rows = c;
        }
        if (!rows) continue;
        int row = -1;
        for (auto const& holder : rows->mChildren.get()) {
            if (!holder) continue;
            ++row;
            rowsPerTier.back() = row + 1;
            if (!shown(*holder)) continue;
            auto r = controlRect(*holder);
            if (r.empty() || r.y < clip.y - 1 || r.y + r.h > clip.y + clip.h + 1) continue;
            if (r.contains(px, py) && clip.contains(px, py)) {
                hoverTier = tier;
                hoverRow  = row;
            }
            // villagerOfferUsesDisplay: Java shows "uses / max uses" while on the arrow;
            // here it is written under the arrow of every row
            if (draw && on(opt::villagerOfferUsesDisplay)) {
                int uses = 0, maxUses = 0;
                if (trading::offerUses(ctx, tier, row, uses, maxUses)) {
                    Rect        a     = tradeArrowRect(*holder, r);
                    float       scale = 0.5f * std::max(1.0f, r.h / 20.0f);
                    std::string s     = std::to_string(uses) + "/" + std::to_string(maxUses);
                    // measured at scale 1: the scaled width is not reliable from getLineLength
                    float tw = p.width(s, 1.0f) * scale;
                    float th = 10.0f * scale;
                    // under the arrow, but always inside the row
                    float tx = a.x + (a.w - tw) * 0.5f;
                    float ty = a.y + a.h;
                    tx       = std::clamp(tx, r.x + 2, std::max(r.x + 2, r.x + r.w - tw - 3));
                    ty       = std::clamp(ty, r.y + 1, std::max(r.y + 1, r.y + r.h - th - 2));
                    static int logged = 0;
                    if (logged < 2) {
                        ++logged;
                        ItemScrollerMod::getInstance().getSelf().getLogger().info(
                            "villagerOfferUsesDisplay: row {:.0f},{:.0f} {:.0f}x{:.0f}, arrow {:.0f},{:.0f} {:.0f}x{:.0f}, text {:.0f}x{:.0f} at {:.0f},{:.0f}",
                            r.x, r.y, r.w, r.h, a.x, a.y, a.w, a.h, tw, th, tx, ty
                        );
                    }
                    p.text(tx, ty, s, uses >= maxUses ? 0xFFFF5555 : 0xFFFFFFFF, true, scale);
                }
            }
            if (!features || !draw) continue;
            if (int mark = trading::favoriteMark(ctx, tier, row)) {
                float s = std::max(1.0f, r.h / 20.0f);
                star(p, r.x + r.w - 6 * s - 2, r.y + 2 * s, s, mark == 1 ? 0xFFFFDD33 : 0xFFC050F0);
            }
        }
    }
    trading::setRowLayout(std::move(rowsPerTier));
    if (hoverRow >= 0) {
        trading::gHoveredTier = hoverTier;
        trading::gHoveredRow  = hoverRow;
    } else {
        trading::gHoveredRow = -1;
    }
}

// ===========================================================================
// Config screen: the Praxis Client (rometet/praxis, companion GuiBridge.cpp)
// F10 window rebuilt with the game's UI renderer. Everything is laid out in
// screen pixels with Dear ImGui's metrics (StyleColorsDark + applyPraxisStyle,
// 18 px font) and converted to ScreenView units when drawn.
// ===========================================================================

struct InEvent {
    enum Type { Down, Up, Wheel, Key, KeyUp } type;
    int a = 0;
};

std::mutex           gInMutex;
std::vector<InEvent> gIn;
std::atomic<bool>    gPendingOpen{false};
bool                 gOpenedInGame = false;
float                gPx           = 0.5f; // one screen pixel in ScreenView units

void pushIn(InEvent e) {
    std::lock_guard lock(gInMutex);
    if (gIn.size() < 512) gIn.push_back(e);
}

// ---- palette (ARGB). ImGui ABGR from RuntimePolicy.h / StyleColorsDark ----
namespace col {
constexpr unsigned windowBg   = 0xEB0E0F16; // background, opacity 0.94
constexpr unsigned childBg    = 0xAD0E0F16; // x 0.74
constexpr unsigned cardHov    = 0xAD191A2A; // ChildBg + (.045,.045,.08)
constexpr unsigned border     = 0x7D3D337A; // accentOutline x 0.52
constexpr unsigned button     = 0x663D337A;
constexpr unsigned buttonHov  = 0xCC3D337A;
constexpr unsigned buttonAct  = 0xD96E5CED;
constexpr unsigned headerAct  = 0xCC6E5CED;
constexpr unsigned separator  = 0x7A3D337A;
constexpr unsigned frame      = 0xC40E0F16;
constexpr unsigned frameHov   = 0x8C3D337A;
constexpr unsigned frameAct   = 0xAB4296FA; // StyleColorsDark FrameBgActive
constexpr unsigned accent     = 0xFF6E5CED; // CheckMark / SliderGrab
constexpr unsigned grabAct    = 0xD96E5CED;
constexpr unsigned titleBg    = 0xFF294A7A; // TitleBgActive
constexpr unsigned text       = 0xFFFFFFFF;
constexpr unsigned disabled   = 0xFF808080;
constexpr unsigned warn       = 0xFFFFB847; // (1, .72, .28)
constexpr unsigned popup      = 0xF0141414;
constexpr unsigned modalDim   = 0x59CCCCCC;
constexpr unsigned scrollBg   = 0x87050505;
constexpr unsigned scrollGrab = 0xFF4F4F4F;
constexpr unsigned scrollHov  = 0xFF696969;
constexpr unsigned scrollAct  = 0xFF828282;
constexpr unsigned resizeGrip = 0x334296FA;
constexpr unsigned tableHead  = 0xFF303033;
constexpr unsigned tableLine  = 0xFF3B3B40;
} // namespace col

// ---- metrics (pixels) ----
namespace m {
constexpr float font = 18, frameH = 24, padX = 4, padY = 3, spX = 8, spY = 4, winPad = 8, inner = 4;
constexpr float rounding = 10, childRounding = 8, frameRounding = 5, scrollbar = 14, grabMin = 12;
} // namespace m

// ---- UTF-8 helpers ----
size_t cpLen(unsigned char c) { return c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : (c >> 3) == 30 ? 4 : 1; }

// ---- Praxis font: Corporate Logo ver3 Bold (SIL OFL 1.1), 18 px like Praxis's
// ImGui font. Strings are rasterized with GDI and uploaded as runtime textures
// (the way Lamium uploads its images), then drawn 1:1 in screen pixels.
namespace ttf {
// One glyph atlas texture: every glyph is drawn from the same texture, so a
// whole layer of text goes to the renderer in one batch per color (the UI
// renderer binds one texture per flushImages call).
constexpr int kAtlas = 1024;

struct Glyph {
    int   u = 0, v = 0, w = 0, h = 0; // cell in the atlas
    float adv = 0;                    // advance in pixels
};

bool                                gTried = false, gOk = false;
HDC                                 gDc    = nullptr;
HFONT                               gFont  = nullptr;
int                                 gCellH = 18;
std::unordered_map<uint32_t, Glyph> gGlyphs;
std::vector<uint32_t>               gPixels;          // atlas, RGBA8
int                                 gPenX = 1, gPenY = 1;
bool                                gDirty    = false; // glyphs added since the last upload
bool                                gFull     = false;
ResourceLocation*                   gLoc      = nullptr; // current atlas texture
int                                 gVersion  = 0;
int                                 gMisses   = 0;
bool                                gAnyDrawn = false;
int                                 gUploads  = 0;

void disable(char const* why) {
    if (!gOk) return;
    gOk = false;
    ItemScrollerMod::getInstance().getSelf().getLogger().warn("font: switched to the game font ({})", why);
}

std::wstring wide(std::string const& s) {
    int          n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(static_cast<size_t>(std::max(0, n)), L'\0');
    if (n > 0) MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

// UTF-16 -> code points
std::vector<uint32_t> codepoints(std::string const& s) {
    auto                  w = wide(s);
    std::vector<uint32_t> out;
    for (size_t i = 0; i < w.size(); ++i) {
        uint32_t c = w[i];
        if (c >= 0xD800 && c <= 0xDBFF && i + 1 < w.size()) {
            c = 0x10000 + ((c - 0xD800) << 10) + (w[i + 1] - 0xDC00);
            ++i;
        }
        out.push_back(c);
    }
    return out;
}
std::wstring toWide(uint32_t c) {
    if (c < 0x10000) return std::wstring(1, static_cast<wchar_t>(c));
    c -= 0x10000;
    return {static_cast<wchar_t>(0xD800 + (c >> 10)), static_cast<wchar_t>(0xDC00 + (c & 0x3FF))};
}

// Praxis "UIフォント": 0 Noto Sans JP + Inter, 1 IBM Plex Sans (+ Noto Sans JP), 2 Corporate Logo
int   gFontMode   = 0;
int   gFontGen    = 0; // bumped when the font changes (width caches)
HFONT gPrimary    = nullptr;
HFONT gFallback   = nullptr; // Japanese for the Latin fonts
int   gAscPrimary = 0, gAscFallback = 0, gAscent = 0;

HFONT makeFont(wchar_t const* face) {
    LOGFONTW lf{};
    lf.lfHeight  = 18; // cell height, as ImGui's 18 px font size
    lf.lfWeight  = FW_NORMAL;
    lf.lfCharSet = DEFAULT_CHARSET;
    lf.lfQuality = ANTIALIASED_QUALITY;
    wcsncpy_s(lf.lfFaceName, face, LF_FACESIZE - 1);
    HFONT f = CreateFontIndirectW(&lf);
    if (!f) return nullptr;
    HGDIOBJ old = SelectObject(gDc, f);
    wchar_t got[LF_FACESIZE]{};
    GetTextFaceW(gDc, LF_FACESIZE, got);
    SelectObject(gDc, old);
    if (wcscmp(got, face) != 0) {
        DeleteObject(f);
        return nullptr;
    }
    return f;
}
HFONT makeFont(std::initializer_list<wchar_t const*> faces) {
    for (auto const* f : faces) {
        if (HFONT h = makeFont(f)) return h;
    }
    return nullptr;
}
int ascentOf(HFONT f) {
    if (!f) return 0;
    HGDIOBJ     old = SelectObject(gDc, f);
    TEXTMETRICW tm{};
    GetTextMetricsW(gDc, &tm);
    SelectObject(gDc, old);
    return tm.tmAscent;
}

void resetAtlas() {
    gGlyphs.clear();
    gPixels.assign(static_cast<size_t>(kAtlas) * kAtlas, 0x00FFFFFF);
    gPenX  = 1;
    gPenY  = 1;
    gFull  = false;
    gDirty = true;
    ++gFontGen;
}

bool selectFonts(int mode) {
    if (gPrimary) DeleteObject(gPrimary);
    if (gFallback) DeleteObject(gFallback);
    gPrimary = gFallback = nullptr;
    auto noto            = [] { return makeFont({L"Noto Sans JP Regular", L"Noto Sans JP"}); };
    switch (mode) {
    case 1:
        gPrimary  = makeFont({L"IBM Plex Sans"});
        gFallback = noto();
        break;
    case 2:
        gPrimary = makeFont({L"\u30b3\u30fc\u30dd\u30ec\u30fc\u30c8\u30fb\u30ed\u30b4 ver3 Bold", L"Corporate Logo Bold ver3", L"Corporate Logo ver3"});
        break;
    default:
        gPrimary  = makeFont({L"Inter", L"Inter Regular"});
        gFallback = noto();
        break;
    }
    if (!gPrimary) std::swap(gPrimary, gFallback);
    if (!gPrimary) return false;
    gAscPrimary  = ascentOf(gPrimary);
    gAscFallback = ascentOf(gFallback);
    gAscent      = std::max(gAscPrimary, gAscFallback);
    gCellH       = 18 + 4;
    gFontMode    = mode;
    resetAtlas();
    return true;
}

bool init() {
    if (gTried) return gOk;
    gTried = true;
    auto& logger = ItemScrollerMod::getInstance().getSelf().getLogger();
    try {
        auto dir    = ItemScrollerMod::getInstance().getSelf().getModDir() / "fonts";
        int  loaded = 0;
        for (auto const* file : {"NotoSansJP-wght.ttf", "Inter-opsz-wght.ttf", "IBMPlexSans-Regular.ttf", "Corporate-Logo-Bold-ver3.otf"}) {
            std::ifstream     in(dir / file, std::ios::binary);
            std::vector<char> data((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            DWORD             count = 0;
            if (!data.empty() && AddFontMemResourceEx(data.data(), static_cast<DWORD>(data.size()), nullptr, &count)) ++loaded;
        }
        if (!loaded) {
            logger.warn("font: no font in {}, using the game font", dir.string());
            return false;
        }
        gDc = CreateCompatibleDC(nullptr);
        if (!selectFonts(gFontMode) && !selectFonts(0) && !selectFonts(2)) {
            logger.warn("font: the Praxis fonts could not be selected, using the game font");
            return false;
        }
        gOk = true;
        logger.info("font: {} Praxis fonts loaded (UI font {})", loaded, gFontMode);
    } catch (...) {}
    return gOk;
}

void setMode(int mode) {
    gFontMode = mode;
    if (!gOk && gDc) { // switched off earlier: try again with the chosen font
        gOk       = selectFonts(mode);
        gAnyDrawn = false;
        gUploads  = 0;
        gMisses   = 0;
        return;
    }
    if (gOk) selectFonts(mode);
}

// Rasterize a glyph into the atlas (once).
Glyph const* glyph(uint32_t cp) {
    if (auto it = gGlyphs.find(cp); it != gGlyphs.end()) return &it->second;
    if (gFull) return nullptr;
    auto ws = toWide(cp);
    // the Latin font first; what it lacks comes from Noto Sans JP
    HFONT font = gPrimary;
    if (gFallback) {
        HGDIOBJ old = SelectObject(gDc, gPrimary);
        WORD    idx[2]{};
        GetGlyphIndicesW(gDc, ws.c_str(), static_cast<int>(ws.size()), idx, GGI_MARK_NONEXISTING_GLYPHS);
        SelectObject(gDc, old);
        if (idx[0] == 0xFFFF) font = gFallback;
    }
    int     yOff    = gAscent - (font == gPrimary ? gAscPrimary : gAscFallback) + 1;
    HGDIOBJ oldFont = SelectObject(gDc, font);
    SIZE    sz{};
    GetTextExtentPoint32W(gDc, ws.c_str(), static_cast<int>(ws.size()), &sz);
    Glyph g;
    g.adv = static_cast<float>(sz.cx);
    g.w   = sz.cx + 4; // room for overhangs
    g.h   = gCellH;
    if (cp == ' ' || sz.cx <= 0) {
        g.w = 0;
        SelectObject(gDc, oldFont);
        return &(gGlyphs[cp] = g);
    }
    if (gPenX + g.w + 1 > kAtlas) {
        gPenX = 1;
        gPenY += gCellH + 1;
    }
    if (gPenY + g.h + 1 > kAtlas) {
        gFull = true;
        SelectObject(gDc, oldFont);
        return nullptr;
    }
    g.u = gPenX;
    g.v = gPenY;
    gPenX += g.w + 1;

    BITMAPINFO bi{};
    bi.bmiHeader.biSize        = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth       = g.w;
    bi.bmiHeader.biHeight      = -g.h;
    bi.bmiHeader.biPlanes      = 1;
    bi.bmiHeader.biBitCount    = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    void*   bits = nullptr;
    HBITMAP bmp  = CreateDIBSection(gDc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!bmp || !bits) {
        SelectObject(gDc, oldFont);
        return nullptr;
    }
    HGDIOBJ old = SelectObject(gDc, bmp);
    std::memset(bits, 0, static_cast<size_t>(g.w) * g.h * 4);
    SetBkMode(gDc, TRANSPARENT);
    SetTextColor(gDc, RGB(255, 255, 255));
    TextOutW(gDc, 2, yOff, ws.c_str(), static_cast<int>(ws.size()));
    GdiFlush();
    auto const* src = static_cast<uint32_t const*>(bits);
    for (int y = 0; y < g.h; ++y) {
        for (int x = 0; x < g.w; ++x) {
            uint32_t p = src[static_cast<size_t>(y) * g.w + x];
            uint32_t a = std::max({p & 0xFF, (p >> 8) & 0xFF, (p >> 16) & 0xFF});
            gPixels[static_cast<size_t>(g.v + y) * kAtlas + g.u + x] = (a << 24) | 0x00FFFFFF;
        }
    }
    SelectObject(gDc, old);
    SelectObject(gDc, oldFont);
    DeleteObject(bmp);
    gDirty = true;
    return &(gGlyphs[cp] = g);
}

float width(std::string const& s) {
    float w = 0;
    for (auto cp : codepoints(s)) {
        if (auto const* g = glyph(cp)) w += g->adv;
    }
    return w;
}

// Upload the atlas when glyphs were added (a new texture name each time).
void upload(MinecraftUIRenderContext& ui) {
    if (!gDirty && gLoc) return;
    auto group = ui.mClient.getTextureGroup();
    if (!group) return;
    if (gUploads > 64 && !gAnyDrawn) { // never once drawable: give up on the font
        disable("the glyph atlas never became drawable");
        return;
    }
    auto* loc = new ResourceLocation(Core::PathView("itemscroller/font_atlas_" + std::to_string(gVersion++)), ResourceFileSystem::Raw);
    mce::Image img(kAtlas, kAtlas, mce::ImageFormat::RGBA8Unorm, mce::ImageUsage::SRGB);
    img.mAlphaUsage = mce::AlphaUsage::Transparent;
    img.setRawImage(mce::Blob(reinterpret_cast<uint8_t const*>(gPixels.data()), gPixels.size() * sizeof(uint32_t)));
    group->uploadTexture(*loc, cg::ImageBuffer(std::move(img)));
    if (gLoc) {
        try {
            group->unloadTexture(*gLoc, false);
        } catch (...) {}
    }
    gLoc    = loc; // old locations are leaked on purpose (game destructors at exit)
    gDirty  = false;
    gMisses = 0;
    ++gUploads;
}
} // namespace ttf

struct G {
    Painter& p;
    float    k;  // units per pixel
    float    ts; // text scale

    struct TextCmd {
        std::string s;
        float       x, y;
        unsigned    c;
    };
    std::vector<TextCmd> queue; // Praxis-font text, drawn when the layer is flushed

    // rectangles first, then this layer's text (the renderer batches text last)
    void flushLayer() {
        p.flushRects();
        static HashedString const material{"ui_textured_and_glcolor"};
        std::shared_ptr<BedrockTextureData const> data;
        if (!queue.empty() && ttf::gOk) {
            for (auto const& t : queue) { // every glyph in the atlas, then one upload
                for (auto cp : ttf::codepoints(t.s)) ttf::glyph(cp);
            }
            ttf::upload(p.ui);
            if (ttf::gOk && ttf::gLoc) {
                auto                                             tex = p.ui.getTexture(*ttf::gLoc, false);
                std::shared_ptr<BedrockTextureData const> const& ref = tex.mClientTexture;
                data                                                 = ref;
                if (!data || data->mIsMissingTexture == IsMissingTexture::Yes) {
                    data.reset();
                    // The game drops runtime textures when it leaves a world or reloads
                    // resources: upload the atlas again (it was drawable before).
                    if (++ttf::gMisses > 30) {
                        if (ttf::gAnyDrawn) {
                            ttf::gDirty   = true;
                            ttf::gMisses  = 0;
                            ttf::gUploads = 0;
                        } else if (ttf::gMisses > 120) {
                            ttf::disable("the glyph atlas is missing");
                        }
                    }
                } else if (!ttf::gAnyDrawn) {
                    ttf::gAnyDrawn = true;
                    ItemScrollerMod::getInstance().getSelf().getLogger().info("font: glyph atlas drawn");
                }
            }
        }
        if (!ttf::gOk) { // game font
            for (auto const& t : queue) p.text(t.x * k, t.y * k + (m::font * k - 9.0f * ts) / 2, t.s, t.c, false, ts, 4000.0f);
        } else if (data) {
            std::stable_sort(queue.begin(), queue.end(), [](TextCmd const& a, TextCmd const& b) { return a.c < b.c; });
            float const A       = static_cast<float>(ttf::kAtlas);
            unsigned    pending = 0;
            bool        any     = false;
            for (auto const& t : queue) {
                if (any && t.c != pending) {
                    p.ui.flushImages(argb(pending), alphaOf(pending), material);
                    any = false;
                }
                float x = std::round(t.x), y = std::round(t.y);
                for (auto cp : ttf::codepoints(t.s)) {
                    auto const* gl = ttf::glyph(cp);
                    if (!gl) continue;
                    if (gl->w > 0) {
                        p.ui.drawImage(
                            *data->mClientTexture,
                            glm::vec2{(std::round(x) - 2) * k, (y - 2) * k},
                            glm::vec2{gl->w * k, gl->h * k},
                            glm::vec2{gl->u / A, gl->v / A},
                            glm::vec2{gl->w / A, gl->h / A},
                            false
                        );
                        any = true;
                    }
                    x += gl->adv;
                }
                pending = t.c;
            }
            if (any) p.ui.flushImages(argb(pending), alphaOf(pending), material);
        }
        queue.clear();
        p.flushText();
    }

    void fill(Rect r, unsigned c) {
        if (r.w <= 0 || r.h <= 0) return;
        p.rect(r.x * k, r.y * k, r.w * k, r.h * k, c);
    }
    void round(Rect r, float rad, unsigned c, bool top = true, bool bottom = true) {
        if (r.empty()) return;
        rad = std::min(rad, std::min(r.w, r.h) / 2);
        if (rad < 1) {
            fill(r, c);
            return;
        }
        float t = top ? rad : 0, b = bottom ? rad : 0;
        fill({r.x, r.y + t, r.w, r.h - t - b}, c);
        // rows with the same (pixel-snapped) inset are drawn as one rectangle
        float runStart = 0, runIn = -1;
        auto  flush    = [&](float y0, float y1) {
            if (runIn < 0 || y1 <= y0) return;
            if (top) fill({r.x + runIn, r.y + y0, r.w - 2 * runIn, y1 - y0}, c);
            if (bottom) fill({r.x + runIn, r.y + r.h - y1, r.w - 2 * runIn, y1 - y0}, c);
        };
        for (float y0 = 0; y0 < rad; y0 += 1) {
            float h  = std::min(1.0f, rad - y0);
            float dy = rad - (y0 + h / 2);
            float in = std::round(rad - std::sqrt(std::max(0.0f, rad * rad - dy * dy)));
            if (in != runIn) {
                flush(runStart, y0);
                runStart = y0;
                runIn    = in;
            }
        }
        flush(runStart, rad);
    }
    // 1 px rounded outline (ImGui AddRect)
    void ring(Rect r, float rad, unsigned c) {
        if (r.empty()) return;
        rad = std::min(rad, std::min(r.w, r.h) / 2);
        fill({r.x + rad, r.y, r.w - 2 * rad, 1}, c);
        fill({r.x + rad, r.y + r.h - 1, r.w - 2 * rad, 1}, c);
        fill({r.x, r.y + rad, 1, r.h - 2 * rad}, c);
        fill({r.x + r.w - 1, r.y + rad, 1, r.h - 2 * rad}, c);
        float ri = rad - 1;
        for (float y0 = 0; y0 < rad; y0 += 1) {
            float h   = std::min(1.0f, rad - y0);
            float dy  = rad - (y0 + h / 2);
            float out = rad - std::sqrt(std::max(0.0f, rad * rad - dy * dy));
            float in  = dy < ri ? rad - std::sqrt(std::max(0.0f, ri * ri - dy * dy)) : rad;
            float w   = std::max(1.0f, in - out);
            fill({r.x + out, r.y + y0, w, h}, c);
            fill({r.x + r.w - out - w, r.y + y0, w, h}, c);
            fill({r.x + out, r.y + r.h - y0 - h, w, h}, c);
            fill({r.x + r.w - out - w, r.y + r.h - y0 - h, w, h}, c);
        }
    }
    void line(float x0, float y0, float x1, float y1, float t, unsigned c) {
        float len = std::hypot(x1 - x0, y1 - y0);
        int   n   = std::max(1, static_cast<int>(std::ceil(len / std::max(0.75f, t * 0.6f))));
        for (int i = 0; i <= n; ++i) {
            float f = static_cast<float>(i) / n;
            fill({x0 + (x1 - x0) * f - t / 2, y0 + (y1 - y0) * f - t / 2, t, t}, c);
        }
    }
    void circle(float cx, float cy, float r, float t, unsigned c) {
        int n = std::max(12, static_cast<int>(r * 3));
        for (int i = 0; i < n; ++i) {
            float a = 6.2831853f * i / n;
            fill({cx + std::cos(a) * r - t / 2, cy + std::sin(a) * r - t / 2, t, t}, c);
        }
    }
    void disc(float cx, float cy, float r, unsigned c) {
        for (float y = -r; y < r; y += 0.5f) {
            float w = std::sqrt(std::max(0.0f, r * r - (y + 0.25f) * (y + 0.25f)));
            fill({cx - w, cy + y, 2 * w, 0.5f}, c);
        }
    }
    // even-odd scanline fill
    void poly(std::vector<std::pair<float, float>> const& pts, unsigned c) {
        float y0 = 1e9f, y1 = -1e9f;
        for (auto [x, y] : pts) y0 = std::min(y0, y), y1 = std::max(y1, y);
        for (float y = y0; y < y1; y += 1.0f) {
            float              sy = y + 0.5f;
            std::vector<float> xs;
            for (size_t i = 0; i < pts.size(); ++i) {
                auto [ax, ay] = pts[i];
                auto [bx, by] = pts[(i + 1) % pts.size()];
                if ((ay <= sy && by > sy) || (by <= sy && ay > sy)) xs.push_back(ax + (sy - ay) / (by - ay) * (bx - ax));
            }
            std::sort(xs.begin(), xs.end());
            for (size_t i = 0; i + 1 < xs.size(); i += 2) fill({xs[i], y, xs[i + 1] - xs[i], 1.0f}, c);
        }
    }

    void text(float x, float y, std::string const& s, unsigned c) {
        if (s.empty()) return;
        if (ttf::init()) {
            queue.push_back({s, x, y, c});
            return;
        }
        p.text(x * k, y * k + (m::font * k - 9.0f * ts) / 2, s, c, false, ts, 4000.0f);
    }
    // text widths are cached: measuring is the expensive part of a frame
    float tw(std::string const& s) {
        if (s.empty()) return 0.0f;
        static std::unordered_map<std::string, float> cache;
        static float                                  cachedTs = 0, cachedK = 0;
        static int                                    cachedGen = -1;
        if (cachedTs != ts || cachedK != k || cachedGen != ttf::gFontGen || cache.size() > 4096) {
            cache.clear();
            cachedTs  = ts;
            cachedK   = k;
            cachedGen = ttf::gFontGen;
        }
        auto it = cache.find(s);
        if (it != cache.end()) return it->second;
        float w = ttf::init() ? ttf::width(s) : p.width(s, ts) / k;
        cache.emplace(s, w);
        return w;
    }

    std::vector<std::string> wrap(std::string const& s, float width) {
        static std::unordered_map<std::string, std::vector<std::string>> cache;
        static float                                                     cachedTs = 0;
        static int                                                       cachedGen = -1;
        if (cachedTs != ts || cachedGen != ttf::gFontGen || cache.size() > 1024) {
            cache.clear();
            cachedTs  = ts;
            cachedGen = ttf::gFontGen;
        }
        auto key = s + "#" + std::to_string(static_cast<int>(width));
        if (auto it = cache.find(key); it != cache.end()) return it->second;
        auto lines = wrapUncached(s, width);
        cache.emplace(key, lines);
        return lines;
    }
    std::vector<std::string> wrapUncached(std::string const& s, float width) {
        std::vector<std::string> lines;
        std::string              cur;
        size_t                   i = 0;
        while (i < s.size()) {
            if (s[i] == '\n') {
                lines.push_back(cur);
                cur.clear();
                ++i;
                continue;
            }
            size_t      n  = cpLen(static_cast<unsigned char>(s[i]));
            std::string ch = s.substr(i, n);
            if (!cur.empty() && tw(cur + ch) > width) {
                // break at the last space of an ASCII run when there is one
                auto sp = cur.find_last_of(' ');
                if (n == 1 && ch != " " && sp != std::string::npos && sp > 0) {
                    lines.push_back(cur.substr(0, sp));
                    cur = cur.substr(sp + 1);
                } else {
                    lines.push_back(cur);
                    cur.clear();
                }
                if (ch == " ") {
                    i += n;
                    continue;
                }
            }
            cur += ch;
            i += n;
        }
        if (!cur.empty()) lines.push_back(cur);
        return lines;
    }
};

// ---- widgets (ImGui look) ----
struct Hit {
    Rect                     r;
    std::function<void(int)> click; // button 1 / 2 / 3
    std::function<void(int)> wheel; // +1 / -1
    std::vector<std::string> tip;
};
std::vector<Hit> gHits;

struct ScrollArea {
    Rect  r;
    int*  scroll;
    int   max;
    Rect  track;
    float thumb;
};
std::vector<ScrollArea> gScrollAreas;

float gMx = -1, gMy = -1; // mouse in pixels
int*  gDragScrollPtr = nullptr; // scroll position being dragged by its scrollbar

bool hovered(Rect r) { return r.contains(gMx, gMy); }

Hit& addHit(Rect r, std::function<void(int)> click = {}, std::vector<std::string> tip = {}) {
    gHits.push_back({r, std::move(click), {}, std::move(tip)});
    return gHits.back();
}

void button(G& g, Rect r, std::string const& label, unsigned base = col::button, unsigned fg = col::text) {
    g.round(r, m::frameRounding, hovered(r) ? col::buttonHov : base);
    g.ring(r, m::frameRounding, col::border);
    g.text(r.x + (r.w - g.tw(label)) / 2, r.y + (r.h - m::font) / 2, label, fg);
}
float buttonW(G& g, std::string const& label) { return g.tw(label) + 2 * m::padX; }

void checkMark(G& g, Rect box) {
    float pad = std::max(1.0f, std::floor(box.w / 6));
    float sz  = box.w - 2 * pad;
    float t   = std::max(sz / 5, 1.0f);
    sz -= t * 0.5f;
    float x = box.x + pad + t * 0.25f, y = box.y + pad + t * 0.25f;
    float third = sz / 3, bx = x + third, by = y + sz - third * 0.5f;
    g.line(bx - third, by - third, bx, by, t, col::accent);
    g.line(bx, by, bx + third * 2, by - third * 2, t, col::accent);
}

void separatorText(G& g, float x, float y, float w, std::string const& label) {
    float ty = y + m::padY;
    float tx = x + 20;
    float cy = y + m::frameH / 2 - 1.5f;
    g.fill({x, cy, 20 - m::spX, 3}, col::separator);
    g.text(tx, ty, label, col::text);
    float rx = tx + g.tw(label) + m::spX;
    g.fill({rx, cy, x + w - rx, 3}, col::separator);
}

// The game hides the OS cursor while it draws; the window draws its own arrow.
void drawCursor(G& g) {
    if (gMx < 0) return;
    std::vector<std::pair<float, float>> arrow{{0, 0}, {0, 17}, {4, 13}, {7, 20}, {10, 19}, {7, 12}, {12, 12}};
    std::vector<std::pair<float, float>> outer, inner;
    for (auto [x, y] : arrow) outer.emplace_back(gMx + x * 1.1f - 1, gMy + y * 1.1f - 1.5f);
    for (auto [x, y] : arrow) inner.emplace_back(gMx + x * 0.85f + 0.6f, gMy + y * 0.85f + 1.2f);
    g.poly(outer, 0xFF000000);
    g.poly(inner, 0xFFFFFFFF);
}

void tooltip(G& g, float W, float H, std::vector<std::string> const& lines) {
    if (lines.empty()) return;
    std::vector<std::string> out;
    for (auto const& l : lines) {
        auto w = g.wrap(l, 460);
        out.insert(out.end(), w.begin(), w.end());
    }
    float w = 0;
    for (auto const& l : out) w = std::max(w, g.tw(l));
    float h = out.size() * m::font + 2 * m::winPad;
    w += 2 * m::winPad;
    float x = gMx + 16, y = gMy + 8;
    if (x + w > W) x = std::max(0.0f, gMx - w - 4);
    if (y + h > H) y = std::max(0.0f, H - h);
    g.round({x, y, w, h}, m::rounding, col::popup);
    g.ring({x, y, w, h}, m::rounding, col::border);
    for (size_t i = 0; i < out.size(); ++i) g.text(x + m::winPad, y + m::winPad + i * m::font, out[i], col::text);
}

// Scrollable column of rows of known height; scrolled by whole rows.
// Returns the y of each visible row (-1 for hidden ones).
std::vector<float> listRows(G& g, Rect area, std::vector<float> const& heights, int& scroll) {
    float total = 0;
    for (float h : heights) total += h;
    bool  bar   = total > area.h + 0.5f;
    int   fit   = 0;
    float acc   = 0;
    for (int i = static_cast<int>(heights.size()) - 1; i >= 0; --i) {
        acc += heights[static_cast<size_t>(i)];
        if (acc > area.h) break;
        ++fit;
    }
    int maxScroll = std::max(0, static_cast<int>(heights.size()) - fit);
    scroll        = std::clamp(scroll, 0, maxScroll);
    std::vector<float> ys(heights.size(), -1.0f);
    float              y = area.y;
    for (int i = scroll; i < static_cast<int>(heights.size()); ++i) {
        if (y + heights[static_cast<size_t>(i)] > area.y + area.h + 0.5f) break;
        ys[static_cast<size_t>(i)] = y;
        y += heights[static_cast<size_t>(i)];
    }
    ScrollArea sa{area, &scroll, maxScroll, {}, 0};
    if (bar) {
        Rect track{area.x + area.w - m::scrollbar, area.y, m::scrollbar, area.h};
        g.fill(track, col::scrollBg);
        float frac  = std::clamp(area.h / total, 0.05f, 1.0f);
        float th    = std::max(m::grabMin, (track.h - 4) * frac);
        float ty    = track.y + 2 + (track.h - 4 - th) * (maxScroll ? static_cast<float>(scroll) / maxScroll : 0);
        Rect  thumb{track.x + 2, ty, track.w - 4, th};
        g.round(thumb, m::frameRounding, gDragScrollPtr == &scroll ? col::scrollAct : hovered(track) ? col::scrollHov : col::scrollGrab);
        sa.track = track;
        sa.thumb = th;
    }
    gScrollAreas.push_back(sa);
    return ys;
}

// ---- Item Scroller as Praxis "modules" ----
enum Cat { Craft, Move, Trade, Auto, Misc, Ama, CatCount };
char const* catName(int c) {
    static char const* n[] = {"クラフト", "移動", "交易", "自動化", "その他", "AmaTweaks"};
    return c >= 0 && c < CatCount ? n[c] : "その他";
}

struct Module {
    char const*          name;
    char const*          desc;
    int                  cat;
    opt::Id              toggle;
    int                  toggleKey; // hotkey that switches it, or -1
    std::vector<opt::Id> settings;
};

std::vector<Module> const& modules() {
    using namespace opt;
    static std::vector<Module> const v{
        {"クラフト補助", "レシピの登録・一覧表示と、まとめてクラフトする操作を使えるようにします。", Craft, enableCraftingFeatures, -1,
         {craftingRenderRecipeItems, craftingRecipesSaveToFile, craftingRecipesSaveFileIsGlobal, carpetCtrlQCraftingEnabledOnServer,
          recipeView, storeRecipe, craftEverything, moveCraftResults, throwCraftResults}},
        {"大量クラフト", "キーを押している間、選んだレシピを材料が尽きるまで繰り返しクラフトします。", Craft, enableCraftingFeatures, -1,
         {massCraftInterval, massCraftIterations, massCraftRequestBudget, massCraftThrowLimit, massCraftSwapsOnly, massCraft}},
        {"右クリックで1スタック分クラフト", "完成品を右クリックすると、1スタック分まとめてクラフトします。", Craft, enableRightClickCraftingOneStack, -1, {}},
        {"ホイールで1個ずつ移動", "スタックの上でホイールを回すと、アイテムを1個ずつ反対側へ移します。", Move, enableScrollingSingle, -1,
         {reverseScrollDirectionSingle, useSlotPositionAwareScrollDirection}},
        {"ホイールでスタック移動", "修飾キーを押しながらホイールを回すと、スタックごと移します。", Move, enableScrollingStacks, -1,
         {reverseScrollDirectionStacks, modifierMoveStack}},
        {"ホイールで同じアイテムを移動", "修飾キーを押しながらホイールを回すと、同じ種類をまとめて移します。", Move, enableScrollingMatchingStacks, -1,
         {modifierMoveMatching}},
        {"ホイールで全部移動", "修飾キーを押しながらホイールを回すと、すべてのアイテムを移します。", Move, enableScrollingEverything, -1,
         {modifierMoveEverything}},
        {"ドラッグ・W/S 移動", "キーを押しながらスロットをなぞって、まとめて移動・ドロップします。", Move, modMainToggle, -1,
         {keyDragMoveStacks, keyDragMoveLeaveOne, keyDragMoveMatching, keyDragMoveOne, keyDragDropLeaveOne, keyDragDropSingle,
          keyDragDropStacks, keyMoveEverything, wsMoveUpSingle, wsMoveUpStacks, wsMoveUpMatching, wsMoveUpLeaveOne, wsMoveDownSingle,
          wsMoveDownStacks, wsMoveDownMatching, wsMoveDownLeaveOne}},
        {"Shift+配置で同種を移動", "Shift を押しながらアイテムを置くと、同じ種類をまとめて移します。", Move, enableShiftPlaceItems, -1, {}},
        {"Shift+ドロップで同種を捨てる", "Shift を押しながら画面の外へ落とすと、同じ種類をまとめて捨てます。", Move, enableShiftDropItems, -1, {}},
        {"ドロップキーで同種を捨てる", "ドロップキーで、カーソル下と同じアイテムをすべて捨てます。", Move, enableDropkeyDropMatching, -1,
         {dropAllMatching}},
        {"村人交易", "交易のお気に入り(星)と、お気に入りをまとめて取引する操作を使えるようにします。", Trade, enableVillagerTradeFeatures, -1,
         {villagerTradeUseGlobalFavorites, villagerTradeListRememberScrollPosition, villagerTradeFavorites,
          modifierToggleVillagerGlobalFavorite}},
        {"交易画面のホイール", "交易画面の完成品の上でホイールを回すと、取引や材料の出し入れをします。", Trade, enableScrollingVillager, -1, {}},
        {"取引の使用回数を表示", "交易の一覧で、各取引の矢印の下に「使った回数/上限」を表示します (上限に達すると赤)。", Trade,
         villagerOfferUsesDisplay, -1, {}},
        {"シュルカーボックスの中身ヒント", "シュルカーボックスのアイコンの左下に中身を小さく表示し、右端に埋まり具合のバーを出します。", Misc,
         shulkerBoxItemContentHint, -1,
         {shulkerBoxItemContentHintScale, shulkerBoxItemContentHintShowBarOnMixed, shulkerBoxItemContentHintCustomNamesOverrideItem}},
        {"自動取引", "村人を開くと、お気に入りの取引をできるだけ行って、すぐに閉じます。", Auto, autoVillagerTradeFavorites,
         autoVillagerTradeFavoritesToggle, {autoVillagerTradeFavoritesToggle}},
        {"コンテナ自動整理", "チェストなどを開くと、中身をすべて捨てて閉じます。", Auto, autoCleanContainer, autoCleanContainerToggle,
         {autoCleanContainerIgnoreEnderChest, autoCleanContainerToggle}},
        {"コンテナ自動補充", "チェストなどを開くと、インベントリで一番多いアイテムを詰めて閉じます。", Auto, autoFillContainer,
         autoFillContainerToggle, {autoFillContainerIgnoreEnderChest, autoFillContainerThreshold, autoFillContainerToggle}},
        {"コンテナに同じアイテムを戻す", "チェストなどを開くと、中にすでにある種類のアイテムを手持ちから戻して閉じます。", Auto,
         autoPutBackExistedItem, autoPutBackExistedItemToggle, {autoPutBackExistedItemToggle}},
        {"Item Scroller 全体", "この Mod のすべての機能をまとめてオン・オフします。", Misc, modMainToggle, toggleModOnOff,
         {toggleModOnOff, openConfigGui, rateLimitClickPackets, packetRateLimit, slotDebug, useRecipeCaching, clientCraftingFixOn1_12,
          massCraftInhibitMidUpdates, enableScrollingStacksFallback}},
        // AmaTweaks (pugur523/ama-tweaks)
        {"コンテナから自動補充", "チェストやシュルカーボックスを開くと、リストのアイテムを手持ちのスタックへ満タンまで補充します。", Ama,
         tweakAutoRestockInventory, tweakAutoRestockInventoryKey,
         {inventoryRestockList, inventoryRestockOnlyAllowShulkerBox, onAutoRestockCloseGui, tweakAutoRestockInventoryKey}},
        {"自動で食べる", "満腹度がしきい値以下になったら、インベントリの食べ物を自動で食べます。", Ama, tweakAutoEat, tweakAutoEatKey,
         {autoEatThreshold, cancelAutoEatWhileDoingAction, glidingAutoEatDisabled, autoEatPutBackFood, foodSwitchableSlot, tweakAutoEatKey}},
        {"ロケット花火で自動滑空", "エリトラで滑空中に速度が落ちたら、飛翔時間が一番長いロケット花火を自動で使います。", Ama, tweakAutoFireworkGlide,
         tweakAutoFireworkGlideKey, {autoGlideSpeedThreshold, autoFireworkUseInterval, fireworkSwitchableSlot, tweakAutoFireworkGlideKey}},
        {"スコアボードを短く表示", "サイドバーのスコアを 12345 → 12.3K のように短く表示します。", Ama, tweakCompactScoreboard,
         tweakCompactScoreboardKey, {tweakCompactScoreboardKey}},
        {"前進し続ける", "前進キーを押し続けます。", Ama, tweakHoldForward, tweakHoldForwardKey, {tweakHoldForwardKey}},
        {"後退し続ける", "後退キーを押し続けます。", Ama, tweakHoldBack, tweakHoldBackKey, {tweakHoldBackKey}},
        {"左に進み続ける", "左に進むキーを押し続けます。", Ama, tweakHoldLeft, tweakHoldLeftKey, {tweakHoldLeftKey}},
        {"右に進み続ける", "右に進むキーを押し続けます。", Ama, tweakHoldRight, tweakHoldRightKey, {tweakHoldRightKey}},
        {"足元のブロックを守る", "前や横に歩いている間、足元より下のブロックを壊せなくします (露天掘り向け)。", Ama, tweakSafeStepProtection,
         tweakSafeStepProtectionKey, {tweakSafeStepProtectionKey}},
        {"チームの色をなくす", "プレイヤーの名前タグから色を消して、白一色で表示します。", Ama, tweakMonoTeamColor,
         tweakMonoTeamColorKey, {tweakMonoTeamColorKey}},
        {"自分の名前タグを表示", "三人称視点のとき、自分の頭の上にも名前タグを表示します (統合版独自)。", Ama, tweakShowOwnNameTag,
         tweakShowOwnNameTagKey, {tweakShowOwnNameTagKey}},
        {"ポータルの枠を壊さない", "ネザーポータルに隣接するブロックを壊せなくします (初期設定では黒曜石は壊せます)。", Ama, tweakPreventBreakingAdjacentPortal,
         tweakPreventBreakingAdjacentPortalKey,
         {portalBreakingRestrictionListType, portalBreakingRestrictionWhiteList, portalBreakingRestrictionBlackList,
          tweakPreventBreakingAdjacentPortalKey}},
        {"ポータルの側面に置かない", "ネザーポータルの側面にブロックを置けなくします。", Ama, tweakPreventPlacementOnPortalSides,
         tweakPreventPlacementOnPortalSidesKey, {tweakPreventPlacementOnPortalSidesKey}},
    };
    return v;
}

// Japanese labels (the Java option name stays searchable and is in the tooltip)
std::string const& jpLabel(Option const& o) {
    static std::unordered_map<std::string, std::string> const m{
        {"carpetCtrlQCraftingEnabledOnServer", "サーバーで Carpet の Ctrl+Q クラフトが有効"},
        {"clientCraftingFixOn1.12", "1.12 のクラフト修正"},
        {"craftingRenderRecipeItems", "レシピ一覧にアイテムを描画"},
        {"massCraftInhibitMidUpdates", "大量クラフト中の更新を抑制"},
        {"massCraftInterval", "クラフトの間隔 (tick, 0 = 毎フレーム)"},
        {"massCraftIterations", "1回あたりのクラフト数"},
        {"massCraftRequestBudget", "1パケットあたりの最大操作数"},
        {"massCraftThrowLimit", "1パケットあたりの最大投げ捨て数"},
        {"massCraftSwapsOnly", "入れ替えだけで大量クラフト"},
        {"modMainToggle", "Mod 全体を有効化"},
        {"packetRateLimit", "パケット送信数の上限"},
        {"rateLimitClickPackets", "クリックパケットを制限"},
        {"craftingRecipesSaveToFile", "レシピをファイルに保存"},
        {"craftingRecipesSaveFileIsGlobal", "レシピを全ワールド共通で保存"},
        {"reverseScrollDirectionSingle", "スクロール方向を反転"},
        {"reverseScrollDirectionStacks", "スクロール方向を反転"},
        {"useSlotPositionAwareScrollDirection", "スロットの位置でスクロール方向を決める"},
        {"useRecipeCaching", "レシピのキャッシュを使う"},
        {"villagerTradeUseGlobalFavorites", "お気に入りを全村人で共通にする"},
        {"villagerTradeListRememberScrollPosition", "交易リストのスクロール位置を記憶"},
        {"enableCraftingFeatures", "クラフト機能"},
        {"enableDropkeyDropMatching", "ドロップキーで同じアイテムを全て捨てる"},
        {"enableRightClickCraftingOneStack", "右クリックで1スタック分クラフト"},
        {"enableScrollingEverything", "ホイールで全アイテムを移動"},
        {"enableScrollingMatchingStacks", "ホイールで同じスタックを移動"},
        {"enableScrollingSingle", "ホイールで1個ずつ移動"},
        {"enableScrollingStacks", "ホイールでスタックを移動"},
        {"enableScrollingStacksFallback", "スタック移動のフォールバック"},
        {"enableScrollingVillager", "交易画面でのホイール操作"},
        {"enableShiftDropItems", "Shift+ドロップで同じアイテムを捨てる"},
        {"enableShiftPlaceItems", "Shift+配置で同じアイテムを移動"},
        {"enableVillagerTradeFeatures", "村人交易機能"},
        {"openConfigGui", "設定画面を開く"},
        {"toggleModOnOff", "Mod のオン / オフ"},
        {"craftEverything", "全てクラフト"},
        {"dropAllMatching", "同じアイテムを全て捨てる"},
        {"massCraft", "大量クラフト"},
        {"moveCraftResults", "クラフト結果を移動"},
        {"recipeView", "レシピ一覧を表示"},
        {"slotDebug", "スロットのデバッグ情報"},
        {"storeRecipe", "レシピを登録"},
        {"throwCraftResults", "クラフト結果を捨てる"},
        {"villagerTradeFavorites", "お気に入り交易を実行"},
        {"modifierMoveEverything", "修飾キー: 全て移動"},
        {"modifierMoveMatching", "修飾キー: 同じアイテムを移動"},
        {"modifierMoveStack", "修飾キー: スタック移動"},
        {"modifierToggleVillagerGlobalFavorite", "修飾キー: 共通お気に入りに切替"},
        {"keyDragMoveStacks", "ドラッグ: スタックを移動"},
        {"keyDragMoveLeaveOne", "ドラッグ: 1個残して移動"},
        {"keyDragMoveMatching", "ドラッグ: 同じアイテムを移動"},
        {"keyDragMoveOne", "ドラッグ: 1個ずつ移動"},
        {"keyDragDropLeaveOne", "ドラッグ: 1個残して捨てる"},
        {"keyDragDropSingle", "ドラッグ: 1個ずつ捨てる"},
        {"keyDragDropStacks", "ドラッグ: スタックを捨てる"},
        {"keyMoveEverything", "全てのアイテムを移動"},
        {"wsMoveDownLeaveOne", "下へ移動 (1個残す)"},
        {"wsMoveDownMatching", "下へ移動 (同じアイテム)"},
        {"wsMoveDownSingle", "下へ移動 (1個)"},
        {"wsMoveDownStacks", "下へ移動 (スタック)"},
        {"wsMoveUpLeaveOne", "上へ移動 (1個残す)"},
        {"wsMoveUpMatching", "上へ移動 (同じアイテム)"},
        {"wsMoveUpSingle", "上へ移動 (1個)"},
        {"wsMoveUpStacks", "上へ移動 (スタック)"},
        {"autoCleanContainer", "開いたコンテナを自動で空にする"},
        {"autoCleanContainerIgnoreEnderChest", "エンダーチェストを除外"},
        {"autoFillContainer", "開いたコンテナに自動で詰める"},
        {"autoFillContainerIgnoreEnderChest", "エンダーチェストを除外"},
        {"autoFillContainerThreshold", "使うアイテムの最小スロット数"},
        {"autoPutBackExistedItem", "同じアイテムをコンテナに戻す"},
        {"autoVillagerTradeFavorites", "村人を開いたらお気に入りを自動取引"},
        {"villagerOfferUsesDisplay", "取引の使用回数 / 上限を表示"},
        {"shulkerBoxItemContentHint", "シュルカーボックスの中身ヒント"},
        {"shulkerBoxItemContentHintCustomNamesOverrideItem", "名前に書いたアイテムをヒントにする"},
        {"shulkerBoxItemContentHintScale", "ヒントの大きさ (%)"},
        {"shulkerBoxItemContentHintShowBarOnMixed", "混ざった箱にもバーを表示"},
        {"autoCleanContainerToggle", "自動整理のオン / オフ"},
        {"autoFillContainerToggle", "自動補充のオン / オフ"},
        {"autoPutBackExistedItemToggle", "同じアイテムを戻すのオン / オフ"},
        {"autoVillagerTradeFavoritesToggle", "自動取引のオン / オフ"},
        {"tweakAutoEat", "自動で食べる"},
        {"tweakAutoFireworkGlide", "ロケット花火で自動滑空"},
        {"tweakAutoRestockInventory", "コンテナから自動補充"},
        {"tweakCompactScoreboard", "スコアボードを短く表示"},
        {"tweakHoldBack", "後退し続ける"},
        {"tweakHoldForward", "前進し続ける"},
        {"tweakHoldLeft", "左に進み続ける"},
        {"tweakHoldRight", "右に進み続ける"},
        {"tweakMonoTeamColor", "チームの色をなくす"},
        {"tweakPreventBreakingAdjacentPortal", "ポータルの枠を壊さない"},
        {"tweakPreventPlacementOnPortalSides", "ポータルの側面に置かない"},
        {"tweakSafeStepProtection", "足元のブロックを守る"},
        {"tweakShowOwnNameTag", "自分の名前タグを表示"},
        {"autoEatPutBackFood", "食べ物を元のスロットに戻す"},
        {"autoEatThreshold", "食べ始める満腹度 (20 = 満腹でなければ)"},
        {"autoFireworkUseInterval", "ロケット花火を試す間隔 (tick)"},
        {"autoGlideSpeedThreshold", "この速度 (ブロック/秒) 以下で使う"},
        {"cancelAutoEatWhileDoingAction", "使用・攻撃中は食べない"},
        {"fireworkSwitchableSlot", "ロケット花火を入れるホットバー (0-8)"},
        {"foodSwitchableSlot", "食べ物を入れるホットバー (0-8)"},
        {"glidingAutoEatDisabled", "エリトラで滑空中は食べない"},
        {"inventoryRestockOnlyAllowShulkerBox", "シュルカーボックスのときだけ補充"},
        {"onAutoRestockCloseGui", "補充したら画面を閉じる"},
        {"inventoryRestockList", "補充するアイテム (カンマ区切り)"},
        {"portalBreakingRestrictionListType", "リストの種類 (0 なし / 1 禁止リスト / 2 許可リスト)"},
        {"portalBreakingRestrictionWhiteList", "壊してよいブロック (許可リスト)"},
        {"portalBreakingRestrictionBlackList", "壊させないブロック (禁止リスト)"},
    };
    static std::string fallback;
    auto               it = m.find(o.name);
    if (it != m.end()) return it->second;
    fallback = o.name;
    return fallback;
}

// "LEFT_CONTROL,C" -> "Ctrl+C"
std::string prettyKeys(std::string const& storage) {
    auto combo = hotkey::parse(storage);
    if (combo.empty()) return "未設定";
    static std::unordered_map<std::string, std::string> const names{
        {"LEFT_CONTROL", "Ctrl"}, {"RIGHT_CONTROL", "右Ctrl"}, {"LEFT_SHIFT", "Shift"}, {"RIGHT_SHIFT", "右Shift"},
        {"LEFT_ALT", "Alt"}, {"RIGHT_ALT", "右Alt"}, {"BUTTON_1", "左クリック"}, {"BUTTON_2", "右クリック"},
        {"BUTTON_3", "中クリック"}, {"BUTTON_4", "マウス4"}, {"BUTTON_5", "マウス5"}, {"SPACE", "Space"},
        {"ESCAPE", "Esc"}, {"RETURN", "Enter"}, {"ENTER", "Enter"}, {"TAB", "Tab"}, {"BACK", "Backspace"},
    };
    std::string out;
    for (int vk : combo.keys) {
        if (!out.empty()) out += "+";
        auto n  = hotkey::keyName(vk);
        auto it = names.find(n);
        out += it != names.end() ? it->second : n;
    }
    return out;
}

// ---- state ----
enum Page { Modules, Keys, General, Info };
Page                  gPage     = Modules;
int                   gDetail   = -1; // module shown in detail
int                   gCategory = -1;
bool                  gFavOnly  = false;
std::string           gSearch;
bool                  gSearchFocus = false;
int                   gScroll      = 0;
int                   gCapture     = -1; // option waiting for keys
std::vector<int>      gCaptureKeys;
std::set<int>         gCaptureHeld;
Rect                  gCaptureCancel;
int                   gEdit = -1; // option whose value is typed
std::string           gEditText;
int                   gDragSlider = -1;
Rect                  gDragRect;
int                   gDragScrollMax = 0;
Rect                  gDragTrack;
float                 gDragThumb = 0;
std::set<std::string> gFavorites;
bool                  gFavLoaded = false;

std::filesystem::path favoritesPath() { return configDir() / "ui_favorites.txt"; }
void loadFavorites() {
    if (gFavLoaded) return;
    gFavLoaded = true;
    std::ifstream in(favoritesPath());
    for (std::string line; std::getline(in, line);) {
        if (!line.empty()) gFavorites.insert(line);
    }
}
void saveFavorites() {
    std::ofstream out(favoritesPath(), std::ios::trunc);
    for (auto const& f : gFavorites) out << f << "\n";
}
bool isFavorite(Module const& md) { return gFavorites.count(md.name) != 0; }
void toggleFavorite(Module const& md) {
    if (!gFavorites.erase(md.name)) gFavorites.insert(md.name);
    saveFavorites();
}

std::string lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}
std::string squash(std::string s) { // lower case, no spaces: "Auto Clean" == "autoclean"
    s = lower(s);
    s.erase(std::remove(s.begin(), s.end(), ' '), s.end());
    return s;
}
bool containsText(std::string const& hay, std::string const& needle) {
    if (needle.empty()) return true;
    std::stringstream ss(needle);
    std::string       part;
    auto              h = squash(hay);
    while (std::getline(ss, part, '|')) {
        auto n = squash(part);
        if (!n.empty() && h.find(n) != std::string::npos) return true;
    }
    return false;
}

// "autoCleanContainerIgnoreEnderChest" -> "Auto Clean Container Ignore Ender Chest"
std::string prettyOption(std::string const& name) {
    std::string out;
    for (size_t i = 0; i < name.size(); ++i) {
        char c = name[i];
        if (i == 0) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        else if (std::isupper(static_cast<unsigned char>(c)) && !std::isupper(static_cast<unsigned char>(name[i - 1]))) out += ' ';
        out += c;
    }
    return out;
}

// How names are shown: 0 Japanese, 1 Japanese (English), 2 English
int  gNameMode    = 1;
bool gPrefsLoaded = false;
std::filesystem::path prefsPath() { return configDir() / "ui_settings.txt"; }
void loadPrefs() {
    if (gPrefsLoaded) return;
    gPrefsLoaded = true;
    std::ifstream in(prefsPath());
    for (std::string line; std::getline(in, line);) {
        if (line.rfind("nameMode=", 0) == 0) gNameMode = std::clamp(std::atoi(line.c_str() + 9), 0, 2);
        if (line.rfind("font=", 0) == 0) ttf::gFontMode = std::clamp(std::atoi(line.c_str() + 5), 0, 2);
    }
}
void savePrefs() {
    std::ofstream out(prefsPath(), std::ios::trunc);
    out << "nameMode=" << gNameMode << "\n";
    out << "font=" << ttf::gFontMode << "\n";
}
std::string shownName(std::string const& jp, std::string const& en) {
    switch (gNameMode) {
    case 0:
        return jp;
    case 2:
        return en;
    default:
        return jp == en ? jp : jp + " (" + en + ")";
    }
}
bool optionMatches(Option const& o) {
    if (gSearch.empty()) return true;
    if (lower(gSearch) == "modified") return o.isModified();
    return containsText(o.name, gSearch) || containsText(jpLabel(o), gSearch) || containsText(prettyOption(o.name), gSearch);
}

char toChar(int vk) {
    BYTE state[256]{};
    if (hotkey::keyHeld(VK_SHIFT)) state[VK_SHIFT] = 0x80;
    wchar_t buf[4]{};
    int     n = ToUnicode(static_cast<UINT>(vk), MapVirtualKeyW(static_cast<UINT>(vk), MAPVK_VK_TO_VSC), state, buf, 4, 0);
    if (n == 1 && buf[0] >= 0x20 && buf[0] < 0x7F) return static_cast<char>(buf[0]);
    return 0;
}

void applyEdit() {
    if (gEdit < 0) return;
    auto& o = options()[static_cast<size_t>(gEdit)];
    try {
        if (o.kind == Kind::List) o.keys = gEditText;
        else if (!gEditText.empty() && gEditText != "-") o.i = std::clamp(std::stoi(gEditText), o.min, o.max);
    } catch (...) {}
    gEdit = -1;
    saveConfig();
}

std::string optLabel(Option const& o) { return shownName(jpLabel(o), prettyOption(o.name)); }

// hotkeys parsed once per frame
std::vector<hotkey::Combo> gCombos;
void refreshCombos() {
    auto const& all = options();
    gCombos.resize(all.size());
    for (size_t i = 0; i < all.size(); ++i) gCombos[i] = all[i].kind == Kind::Hotkey ? hotkey::parse(all[i].keys) : hotkey::Combo{};
}
int conflictCount(int id) {
    auto const& all = options();
    if (gCombos.size() != all.size()) refreshCombos();
    auto const& combo = gCombos[static_cast<size_t>(id)];
    if (combo.empty()) return 0;
    int n = 0;
    for (int i = 0; i < static_cast<int>(all.size()); ++i) {
        if (i != id && all[i].kind == Kind::Hotkey && gCombos[static_cast<size_t>(i)] == combo) ++n;
    }
    return n;
}
std::string conflictWith(int id) {
    auto const& all   = options();
    auto        combo = hotkey::parse(all[static_cast<size_t>(id)].keys);
    std::string with;
    if (combo.empty()) return with;
    for (int i = 0; i < static_cast<int>(all.size()); ++i) {
        if (i != id && all[i].kind == Kind::Hotkey && hotkey::parse(all[i].keys) == combo) {
            if (!with.empty()) with += " / ";
            with += optLabel(all[i]);
        }
    }
    return with;
}

void beginCapture(int id) {
    applyEdit();
    gCapture = id;
    gCaptureKeys.clear();
    gCaptureHeld.clear();
}
void endCapture(bool commit) {
    if (gCapture >= 0 && commit && !gCaptureKeys.empty()) {
        hotkey::Combo combo;
        combo.keys = gCaptureKeys;
        options()[static_cast<size_t>(gCapture)].keys = hotkey::toStorage(combo);
        saveConfig();
    }
    gCapture = -1;
    gCaptureKeys.clear();
    gCaptureHeld.clear();
}
void captureDown(int vk) {
    int key = hotkey::normalizeKey(vk);
    gCaptureHeld.insert(key);
    if (std::find(gCaptureKeys.begin(), gCaptureKeys.end(), key) == gCaptureKeys.end()) gCaptureKeys.push_back(key);
}
void captureUp(int vk) {
    int key = hotkey::normalizeKey(vk);
    if (!gCaptureHeld.erase(key)) return;
    if (gCaptureHeld.empty()) endCapture(true); // all released: done
}

void setPage(Page p, int detail = -1) {
    applyEdit();
    gPage        = p;
    gDetail      = detail;
    gScroll      = 0;
    gSearch.clear();
    gSearchFocus = false;
}

void closeScreen() {
    applyEdit();
    endCapture(false);
    saveConfig();
    gConfigOpen = false;
    if (gOpenedInGame) suppress::configVisibility(false); // gives the mouse back to the game
    gOpenedInGame = false;
}

// ---- option rows (detail / general pages) ----
constexpr float kRowH = m::frameH + m::spY;

float optionRowHeight(Option const& o) {
    (void)o;
    return kRowH;
}

void optionRow(G& g, float x, float y, float w, int id) {
    auto&       o     = options()[static_cast<size_t>(id)];
    auto const  label = optLabel(o);
    std::vector<std::string> tip{label + "  (" + o.name + ")"};
    for (auto const& l : splitLines(o.comment)) tip.push_back(l);

    float resetW = buttonW(g, "初期化");
    float right  = x + w;
    if (o.isModified()) {
        Rect r{right - resetW, y, resetW, m::frameH};
        button(g, r, "初期化");
        addHit(r, [id](int b) {
            if (b != 1) return;
            options()[static_cast<size_t>(id)].reset();
            if (gEdit == id) gEdit = -1;
            saveConfig();
        }, {"初期値に戻す"});
        right -= resetW + m::spX;
    }

    switch (o.kind) {
    case Kind::Bool: {
        Rect box{x, y, m::frameH, m::frameH};
        Rect all{x, y, m::frameH + m::inner + g.tw(label), m::frameH};
        g.round(box, m::frameRounding, hovered(all) ? col::frameHov : col::frame);
        g.ring(box, m::frameRounding, col::border);
        if (o.b) checkMark(g, box);
        g.text(box.x + box.w + m::inner, y + m::padY, label, col::text);
        addHit(all, [id](int b) {
            if (b != 1) return;
            applyEdit();
            auto& op = options()[static_cast<size_t>(id)];
            op.b     = !op.b;
            saveConfig();
        }, tip);
        break;
    }
    case Kind::Int: {
        float fw = std::min(320.0f, std::max(120.0f, (right - x) * 0.5f));
        Rect  f{x, y, fw, m::frameH};
        bool  editing = gEdit == id;
        if (editing) {
            g.round(f, m::frameRounding, col::frameAct);
            g.ring(f, m::frameRounding, col::border);
            g.text(f.x + m::padX, f.y + m::padY, gEditText + "_", col::text);
        } else {
            g.round(f, m::frameRounding, gDragSlider == id ? col::frameAct : hovered(f) ? col::frameHov : col::frame);
            g.ring(f, m::frameRounding, col::border);
            float sliderW = f.w - 4;
            int   range   = std::max(1, o.max - o.min);
            float grab    = std::clamp(sliderW / (range + 1), m::grabMin, sliderW);
            float t       = static_cast<float>(o.i - o.min) / range;
            Rect  gr{f.x + 2 + t * (sliderW - grab), f.y + 2, grab, f.h - 4};
            g.round(gr, m::frameRounding, gDragSlider == id ? col::grabAct : col::accent);
            auto v = std::to_string(o.i);
            g.text(f.x + (f.w - g.tw(v)) / 2, f.y + m::padY, v, col::text);
        }
        g.text(f.x + f.w + m::inner, y + m::padY, label, col::text);
        auto& h = addHit(f, [id, f](int b) {
            auto& op = options()[static_cast<size_t>(id)];
            if (b == 2 || (b == 1 && hotkey::keyHeld(VK_CONTROL))) { // ImGui Ctrl+click: type a value
                if (gEdit != id) applyEdit();
                gEdit     = id;
                gEditText = b == 2 ? std::string() : std::to_string(op.i);
            } else if (b == 1) {
                applyEdit();
                gDragSlider = id;
                gDragRect   = f;
            }
        }, {"ドラッグ / ホイールで変更 (Shift で 10 ずつ)", "右クリック / Ctrl+クリックで数値を入力"});
        h.wheel = [id](int dir) {
            auto& op   = options()[static_cast<size_t>(id)];
            int   step = hotkey::keyHeld(VK_SHIFT) ? 10 : 1;
            int   v    = std::clamp(op.i + dir * step, op.min, op.max);
            if (v != op.i) {
                op.i = v;
                saveConfig();
            }
        };
        addHit({f.x + f.w, y, g.tw(label) + m::inner, m::frameH}, {}, tip);
        break;
    }
    case Kind::List: {
        Rect f{x, y, std::max(160.0f, right - x - g.tw(label) - m::inner - 8), m::frameH};
        bool editing = gEdit == id;
        g.round(f, m::frameRounding, editing ? col::frameAct : hovered(f) ? col::frameHov : col::frame);
        g.ring(f, m::frameRounding, col::border);
        std::string shown = editing ? gEditText + "_" : o.keys;
        while (shown.size() > 4 && g.tw(shown) > f.w - 2 * m::padX) shown = editing ? shown.substr(1) : shown.substr(0, shown.size() - 4) + "..";
        g.text(f.x + m::padX, f.y + m::padY, shown, col::text);
        g.text(f.x + f.w + m::inner, y + m::padY, label, col::text);
        addHit(f, [id](int b) {
            if (b != 1 && b != 2) return;
            if (gEdit != id) applyEdit();
            gEdit     = id;
            gEditText = b == 2 ? std::string() : options()[static_cast<size_t>(id)].keys;
        }, {"クリックで編集 (Enter で確定)", "アイテム ID をカンマで区切って入力 (例: minecraft:firework_rocket)"});
        addHit({f.x + f.w, y, g.tw(label) + m::inner, m::frameH}, {}, tip);
        break;
    }
    case Kind::Hotkey: {
        float bw   = std::min(220.0f, std::max(120.0f, (right - x) * 0.4f));
        Rect  b{x, y, bw, m::frameH};
        int   conf = conflictCount(id);
        auto  keys = prettyKeys(o.keys);
        while (keys.size() > 4 && g.tw(keys) > bw - 2 * m::padX) keys = keys.substr(0, keys.size() - 4) + "..";
        button(g, b, keys, col::button, conf ? col::warn : hotkey::parse(o.keys).empty() ? col::disabled : col::text);
        g.text(b.x + b.w + m::inner, y + m::padY, label, col::text);
        std::vector<std::string> btip{"クリックで割り当て / 右クリックで解除"};
        if (conf) btip.insert(btip.begin(), "重複相手: " + conflictWith(id));
        addHit(b, [id](int btn) {
            if (btn == 1) beginCapture(id);
            else if (btn == 2) {
                options()[static_cast<size_t>(id)].keys.clear();
                saveConfig();
            }
        }, btip);
        addHit({b.x + b.w, y, g.tw(label) + m::inner, m::frameH}, {}, tip);
        break;
    }
    }
}

// ---- pages ----
void searchBox(G& g, Rect r, char const* hint) {
    g.round(r, m::frameRounding, gSearchFocus ? col::frameAct : hovered(r) ? col::frameHov : col::frame);
    g.ring(r, m::frameRounding, col::border);
    if (gSearch.empty() && !gSearchFocus) g.text(r.x + m::padX, r.y + m::padY, hint, col::disabled);
    else g.text(r.x + m::padX, r.y + m::padY, gSearch + (gSearchFocus ? "|" : ""), col::text);
    addHit(r, [](int b) {
        applyEdit();
        gSearchFocus = true;
        if (b == 2) {
            gSearch.clear();
            gScroll = 0;
        }
    });
}

void gearIcon(G& g, float cx, float cy, unsigned c) {
    g.circle(cx, cy, 5.0f, 1.8f, c);
    g.disc(cx, cy, 1.8f, c);
    for (int s = 0; s < 8; ++s) {
        float a = s * 3.14159265f / 4;
        g.line(cx + std::cos(a) * 6, cy + std::sin(a) * 6, cx + std::cos(a) * 8, cy + std::sin(a) * 8, 1.8f, c);
    }
}
void starIcon(G& g, float cx, float cy, bool filled, unsigned c) {
    std::vector<std::pair<float, float>> pts;
    for (int i = 0; i < 10; ++i) {
        float r = i % 2 == 0 ? 8.0f : 3.6f;
        float a = -3.14159265f * 0.5f + i * 3.14159265f / 5;
        pts.emplace_back(cx + std::cos(a) * r, cy + std::sin(a) * r);
    }
    if (filled) {
        g.poly(pts, c);
    } else {
        for (size_t i = 0; i < pts.size(); ++i) {
            auto [ax, ay] = pts[i];
            auto [bx, by] = pts[(i + 1) % pts.size()];
            g.line(ax, ay, bx, by, 1.7f, c);
        }
    }
}
void cardIcon(G& g, Rect r, bool favorite, bool active) {
    g.round(r, 5, hovered(r) ? col::buttonHov : active ? col::buttonAct : col::button);
    float cx = r.x + r.w / 2, cy = r.y + r.h / 2;
    if (favorite) starIcon(g, cx, cy, active, col::text);
    else gearIcon(g, cx, cy, col::text);
}

std::string moduleEn(Module const& md) {
    static std::unordered_map<std::string, std::string> const m{
        {"クラフト補助", "Crafting Features"},
        {"大量クラフト", "Mass Craft"},
        {"右クリックで1スタック分クラフト", "Right Click Crafting One Stack"},
        {"ホイールで1個ずつ移動", "Scrolling Single"},
        {"ホイールでスタック移動", "Scrolling Stacks"},
        {"ホイールで同じアイテムを移動", "Scrolling Matching Stacks"},
        {"ホイールで全部移動", "Scrolling Everything"},
        {"ドラッグ・W/S 移動", "Drag & W/S Move"},
        {"Shift+配置で同種を移動", "Shift Place Items"},
        {"Shift+ドロップで同種を捨てる", "Shift Drop Items"},
        {"ドロップキーで同種を捨てる", "Drop Key Drop Matching"},
        {"村人交易", "Villager Trade Features"},
        {"交易画面のホイール", "Scrolling Villager"},
        {"自動取引", "Auto Villager Trade Favorites"},
        {"コンテナ自動整理", "Auto Clean Container"},
        {"コンテナ自動補充", "Auto Fill Container"},
        {"Item Scroller 全体", "Mod Main Toggle"},
        {"コンテナから自動補充", "Auto Restock Inventory"},
        {"自動で食べる", "Auto Eat"},
        {"ロケット花火で自動滑空", "Auto Firework Glide"},
        {"スコアボードを短く表示", "Compact Scoreboard"},
        {"前進し続ける", "Hold Forward"},
        {"後退し続ける", "Hold Back"},
        {"左に進み続ける", "Hold Left"},
        {"右に進み続ける", "Hold Right"},
        {"足元のブロックを守る", "Safe Step Protection"},
        {"ポータルの枠を壊さない", "Prevent Breaking Adjacent Portal"},
        {"ポータルの側面に置かない", "Prevent Placement On Portal Sides"},
    };
    auto it = m.find(md.name);
    return it != m.end() ? it->second : std::string(md.name);
}
std::string moduleName(Module const& md) { return shownName(md.name, moduleEn(md)); }

bool moduleOn(Module const& md) { return option(md.toggle).b; }
void toggleModule(Module const& md) {
    auto& o = option(md.toggle);
    o.b     = !o.b;
    saveConfig();
}

void drawModules(G& g, Rect c) {
    auto const& mods = modules();
    int         on   = 0;
    for (auto const& md : mods) on += moduleOn(md) ? 1 : 0;
    float y = c.y;
    g.text(c.x, y, "機能", col::text);
    g.text(c.x + g.tw("機能") + m::spX, y, std::to_string(on) + " / " + std::to_string(mods.size()) + " ON", col::disabled);
    y += m::font + m::spY;
    searchBox(g, {c.x, y, c.w, m::frameH}, "機能名・説明を検索");
    y += m::frameH + m::spY + m::spY;

    std::vector<size_t> list;
    for (size_t i = 0; i < mods.size(); ++i) {
        auto const& md = mods[i];
        if (gCategory >= 0 && md.cat != gCategory) continue;
        if (gFavOnly && !isFavorite(md)) continue;
        if (!containsText(std::string(md.name) + " " + moduleEn(md) + " " + md.desc, gSearch)) {
            bool any = false;
            for (auto id : md.settings) any = any || optionMatches(option(id));
            if (!any || gSearch.empty()) continue;
        }
        list.push_back(i);
    }
    std::stable_sort(list.begin(), list.end(), [&](size_t a, size_t b) { return isFavorite(mods[a]) > isFavorite(mods[b]); });
    if (list.empty()) {
        g.text(c.x, y, "条件に一致する機能はありません。", col::disabled);
        return;
    }

    Rect  area{c.x, y, c.w, c.y + c.h - y};
    float cardH = 176;
    // the list needs a scrollbar when the rows do not fit
    auto  columnsFor = [&](float avail) {
        return std::min(3, std::max(1, static_cast<int>((avail + m::spX) / (260 + m::spX))));
    };
    int   cols = columnsFor(area.w);
    int   rows = static_cast<int>((list.size() + cols - 1) / cols);
    if (rows * (cardH + m::spY) - m::spY > area.h) {
        cols = columnsFor(area.w - m::scrollbar - m::spX);
        rows = static_cast<int>((list.size() + cols - 1) / cols);
    }
    std::vector<float> heights(static_cast<size_t>(rows), cardH + m::spY);
    auto               ys    = listRows(g, area, heights, gScroll);
    bool               bar   = gScrollAreas.back().track.w > 0;
    float              avail = area.w - (bar ? m::scrollbar + m::spX : 0);
    float              cw    = (avail - m::spX * (cols - 1)) / cols;

    for (size_t vi = 0; vi < list.size(); ++vi) {
        int   row = static_cast<int>(vi) / cols, column = static_cast<int>(vi) % cols;
        float cy  = ys[static_cast<size_t>(row)];
        if (cy < 0) continue;
        size_t      mi = list[vi];
        auto const& md = mods[mi];
        Rect        card{area.x + column * (cw + m::spX), cy, cw, cardH};
        g.round(card, m::childRounding, hovered(card) ? col::cardHov : col::childBg);
        g.ring(card, m::childRounding, col::border);
        float x = card.x + m::winPad, w = card.w - 2 * m::winPad, yy = card.y + m::winPad;
        auto  title = g.wrap(moduleName(md), w);
        for (size_t l = 0; l < title.size() && l < 2; ++l) g.text(x, yy + l * m::font, title[l], col::text);
        yy += (m::font + m::spY) * 2 + 2 + m::spY;
        g.text(x, yy, catName(md.cat), col::disabled);
        yy += m::font + m::spY;
        auto desc = g.wrap(md.desc, w);
        for (size_t l = 0; l < desc.size() && l < 2; ++l) g.text(x, yy + l * m::font, desc[l], col::text);
        yy += 41 + m::spY;
        g.fill({card.x, yy, card.w, 1}, col::separator);
        yy += 1 + m::spY;

        // card body opens the details (added first: the controls on top win)
        addHit(card, [mi](int b) {
            if (b == 1) setPage(Modules, static_cast<int>(mi));
        }, {md.desc});
        Rect gear{x, yy, 30, 27};
        cardIcon(g, gear, false, false);
        addHit(gear, [mi](int b) {
            if (b == 1) setPage(Modules, static_cast<int>(mi));
        }, {"設定を開く"});
        Rect star{x + 30 + m::spX, yy, 30, 27};
        bool fav = isFavorite(md);
        cardIcon(g, star, true, fav);
        addHit(star, [mi](int b) {
            if (b == 1) toggleFavorite(modules()[mi]);
        }, {fav ? "お気に入りから外す" : "お気に入りに追加"});
        bool on2 = moduleOn(md);
        Rect onoff{card.x + card.w - m::winPad - 52 - 5, yy, 52, 27};
        button(g, onoff, on2 ? "ON" : "OFF", on2 ? col::buttonAct : col::button);
        addHit(onoff, [mi](int b) {
            if (b == 1) toggleModule(modules()[mi]);
        });
    }
}

void drawDetail(G& g, Rect c) {
    auto const& md = modules()[static_cast<size_t>(gDetail)];
    float       y  = c.y;
    std::string back = "< 機能一覧へ戻る";
    Rect        bb{c.x, y, buttonW(g, back), m::frameH};
    button(g, bb, back);
    addHit(bb, [](int b) {
        if (b == 1) setPage(Modules);
    });
    g.text(bb.x + bb.w + m::spX, y + m::padY, catName(md.cat), col::disabled);
    y += m::frameH + m::spY;
    g.fill({c.x, y, c.w, 1}, col::separator);
    y += 1 + m::spY;
    g.text(c.x, y, moduleName(md), col::accent);
    y += m::font + m::spY;
    for (auto const& l : g.wrap(md.desc, c.w)) {
        g.text(c.x, y, l, col::disabled);
        y += m::font;
    }
    y += m::spY + m::spY;

    bool        on      = moduleOn(md);
    std::string onLabel = on ? "ON (クリックでOFF)" : "OFF (クリックでON)";
    Rect        ob{c.x, y, 190, 34};
    button(g, ob, onLabel, on ? col::buttonAct : col::button);
    size_t mi = static_cast<size_t>(gDetail);
    addHit(ob, [mi](int b) {
        if (b == 1) toggleModule(modules()[mi]);
    });
    bool fav = isFavorite(md);
    Rect fb{c.x, y + 34 + m::spY, 150, 34};
    if (c.w >= 190 + m::spX + 150) fb = {c.x + 190 + m::spX, y, 150, 34};
    button(g, fb, fav ? "お気に入り済み" : "お気に入りに追加");
    addHit(fb, [mi](int b) {
        if (b == 1) toggleFavorite(modules()[mi]);
    });
    y = fb.y + 34 + m::spY;
    std::string bind = md.toggleKey >= 0 ? prettyKeys(options()[static_cast<size_t>(md.toggleKey)].keys) : "なし";
    g.text(c.x, y, "キー割り当て: " + bind, col::text);
    y += m::font + m::spY;
    separatorText(g, c.x, y, c.w, "機能設定");
    y += m::frameH + m::spY;

    if (md.settings.empty()) {
        g.text(c.x, y, "この機能に追加の設定はありません。", col::disabled);
        return;
    }
    Rect               area{c.x, y, c.w, c.y + c.h - y};
    std::vector<float> heights;
    for (auto id : md.settings) heights.push_back(optionRowHeight(option(id)));
    auto  ys = listRows(g, area, heights, gScroll);
    bool  bar = gScrollAreas.back().track.w > 0;
    float w   = area.w - (bar ? m::scrollbar + m::spX : 0);
    for (size_t i = 0; i < md.settings.size(); ++i) {
        if (ys[i] >= 0) optionRow(g, area.x, ys[i], w, md.settings[i]);
    }
}

int hotkeySection(int id) {
    using namespace opt;
    if (id >= tweakAutoEatKey) return 4;
    switch (id) {
    case openConfigGui:
    case toggleModOnOff:
    case autoCleanContainerToggle:
    case autoFillContainerToggle:
    case autoPutBackExistedItemToggle:
    case autoVillagerTradeFavoritesToggle:
        return 0;
    case recipeView:
    case storeRecipe:
    case craftEverything:
    case massCraft:
    case moveCraftResults:
    case throwCraftResults:
    case dropAllMatching:
    case villagerTradeFavorites:
    case slotDebug:
        return 1;
    case modifierMoveEverything:
    case modifierMoveMatching:
    case modifierMoveStack:
    case modifierToggleVillagerGlobalFavorite:
        return 2;
    default:
        return 3;
    }
}
char const* sectionName(int s) {
    static char const* n[] = {"Item Scroller：機能ON/OFF・画面", "Item Scroller：画面内の操作", "修飾キー", "ドラッグ・W/S 移動", "AmaTweaks：機能ON/OFF"};
    return n[s];
}

void drawKeys(G& g, Rect c) {
    auto& all = options();
    int   conflicts = 0;
    for (int i = 0; i < static_cast<int>(all.size()); ++i) {
        auto const& ci = gCombos[static_cast<size_t>(i)];
        if (all[i].kind != Kind::Hotkey || ci.empty()) continue;
        for (int j = i + 1; j < static_cast<int>(all.size()); ++j) {
            if (all[j].kind == Kind::Hotkey && ci == gCombos[static_cast<size_t>(j)]) ++conflicts;
        }
    }
    float y = c.y;
    g.text(c.x, y, "キー割当", col::text);
    g.text(c.x + g.tw("キー割当") + m::spX, y, "重複: " + std::to_string(conflicts), conflicts ? col::warn : col::text);
    y += m::font + m::spY;
    searchBox(g, {c.x, y, c.w, m::frameH}, "機能名・キーを検索");
    y += m::frameH + m::spY;

    float footer = m::frameH + m::spY;
    Rect  box{c.x, y, c.w, c.y + c.h - footer - y};
    g.round(box, m::childRounding, col::childBg);
    g.ring(box, m::childRounding, col::border);
    Rect inner{box.x + m::winPad, box.y + m::winPad, box.w - 2 * m::winPad, box.h - 2 * m::winPad};

    // rows: section heading, table header, bindings
    struct Row {
        int kind; // 0 heading, 1 header, 2 binding
        int value;
    };
    std::vector<Row>   rows;
    std::vector<float> heights;
    for (int s = 0; s < 5; ++s) {
        std::vector<int> ids;
        for (int i = 0; i < static_cast<int>(all.size()); ++i) {
            if (all[i].kind != Kind::Hotkey || hotkeySection(i) != s) continue;
            if (!gSearch.empty() && !optionMatches(all[i]) && !containsText(prettyKeys(all[i].keys), gSearch)) continue;
            ids.push_back(i);
        }
        if (ids.empty()) continue;
        rows.push_back({0, s});
        heights.push_back(m::frameH + m::spY);
        rows.push_back({1, s});
        heights.push_back(m::frameH);
        for (int id : ids) {
            rows.push_back({2, id});
            heights.push_back(m::font * 2 + 8 + (conflictCount(id) ? m::font : 0));
        }
    }
    if (rows.empty()) {
        g.text(inner.x, inner.y, "条件に一致する割当はありません。", col::disabled);
    } else {
        auto  ys  = listRows(g, inner, heights, gScroll);
        bool  bar = gScrollAreas.back().track.w > 0;
        float w   = inner.w - (bar ? m::scrollbar + m::spX : 0);
        float ctl = buttonW(g, "割当") + buttonW(g, "解除") + buttonW(g, "初期化") + m::spX * 2;
        float c0  = inner.x, c2 = inner.x + w - ctl - 4;
        float c1  = c0 + (c2 - c0) * 0.55f;
        for (size_t i = 0; i < rows.size(); ++i) {
            float ry = ys[i];
            if (ry < 0) continue;
            auto const& r = rows[i];
            if (r.kind == 0) {
                separatorText(g, inner.x, ry, w, sectionName(r.value));
            } else if (r.kind == 1) {
                g.fill({inner.x, ry, w, m::frameH}, col::tableHead);
                g.text(c0 + 4, ry + m::padY, "機能・使用場面", col::text);
                g.text(c1 + 4, ry + m::padY, "現在キー", col::text);
                g.text(c2 + 4, ry + m::padY, "変更", col::text);
            } else {
                int         id   = r.value;
                auto const& o    = all[static_cast<size_t>(id)];
                float       h    = heights[i];
                g.fill({inner.x, ry + h - 1, w, 1}, col::tableLine);
                g.text(c0 + 4, ry + 4, optLabel(o), col::text);
                g.text(c0 + 4, ry + 4 + m::font, o.inGame ? "ゲーム操作中" : "所持品・収納画面", col::disabled);
                if (int n = conflictCount(id)) {
                    (void)n;
                    g.text(c0 + 4, ry + 4 + m::font * 2, "重複相手: " + conflictWith(id), col::warn);
                }
                auto keys = prettyKeys(o.keys);
                g.text(c1 + 4, ry + 4, keys, hotkey::parse(o.keys).empty() ? col::disabled : col::text);
                addHit({c0, ry, c2 - c0, h}, {}, {o.name, o.comment});
                float bx = c2 + 4, by = ry + 4;
                for (auto [label, action] : {std::pair{"割当", 0}, std::pair{"解除", 1}, std::pair{"初期化", 2}}) {
                    Rect b{bx, by, buttonW(g, label), m::frameH};
                    button(g, b, label);
                    addHit(b, [id, action](int btn) {
                        if (btn != 1) return;
                        auto& op = options()[static_cast<size_t>(id)];
                        if (action == 0) beginCapture(id);
                        else {
                            if (action == 1) op.keys.clear();
                            else op.keys = op.defKeys;
                            saveConfig();
                        }
                    });
                    bx += b.w + m::spX;
                }
            }
        }
    }
    Rect rb{c.x, c.y + c.h - m::frameH, buttonW(g, "全割当を初期化"), m::frameH};
    button(g, rb, "全割当を初期化");
    addHit(rb, [](int b) {
        if (b != 1) return;
        for (auto& o : options()) {
            if (o.kind == Kind::Hotkey) o.keys = o.defKeys;
        }
        saveConfig();
    });
}

void drawGeneral(G& g, Rect c) {
    float y = c.y;
    g.text(c.x, y, "一般設定", col::text);
    y += m::font + m::spY;
    {
        g.text(c.x, y + m::padY, "名前の表示:", col::text);
        float bx = c.x + g.tw("名前の表示:") + m::spX;
        int   i  = 0;
        for (auto const* label : {"日本語", "日本語 (English)", "English"}) {
            Rect b{bx, y, buttonW(g, label), m::frameH};
            button(g, b, label, gNameMode == i ? col::buttonAct : col::button);
            addHit(b, [i](int btn) {
                if (btn != 1) return;
                gNameMode = i;
                savePrefs();
            }, {"機能名・設定名の表示 (検索はどれでもできます)"});
            bx += b.w + m::spX;
            ++i;
        }
        y += m::frameH + m::spY;
    }
    {
        g.text(c.x, y + m::padY, "UIフォント:", col::text);
        float bx = c.x + std::max(g.tw("UIフォント:"), g.tw("名前の表示:")) + m::spX;
        int   i  = 0;
        for (auto const* label : {"Noto Sans JP + Inter", "IBM Plex Sans", "Corporate Logo"}) {
            Rect b{bx, y, buttonW(g, label), m::frameH};
            button(g, b, label, ttf::gFontMode == i ? col::buttonAct : col::button);
            addHit(b, [i](int btn) {
                if (btn != 1) return;
                ttf::setMode(i);
                savePrefs();
            }, {"Praxis と同じ UI フォント"});
            bx += b.w + m::spX;
            ++i;
        }
        y += m::frameH + m::spY;
    }
    searchBox(g, {c.x, y, c.w, m::frameH}, "設定名を検索 (modified で変更した項目)");
    y += m::frameH + m::spY;
    auto&              all = options();
    std::vector<int>   rows; // option id, or -1 / -2 for the headings
    std::vector<float> heights;
    for (auto [kind, heading] : {std::pair{Kind::Bool, -1}, std::pair{Kind::Int, -2}}) {
        bool any = false;
        for (int i = 0; i < static_cast<int>(all.size()); ++i) {
            if (all[i].tab != Tab::Generic || all[i].kind != kind || !optionMatches(all[i])) continue;
            if (!any) {
                rows.push_back(heading);
                heights.push_back(m::frameH + m::spY);
            }
            any = true;
            rows.push_back(i);
            heights.push_back(kRowH);
        }
    }
    if (rows.empty()) {
        g.text(c.x, y, "条件に一致する設定はありません。", col::disabled);
        return;
    }
    Rect  area{c.x, y, c.w, c.y + c.h - y};
    auto  ys  = listRows(g, area, heights, gScroll);
    bool  bar = gScrollAreas.back().track.w > 0;
    float w   = area.w - (bar ? m::scrollbar + m::spX : 0);
    for (size_t i = 0; i < rows.size(); ++i) {
        if (ys[i] < 0) continue;
        if (rows[i] < 0) separatorText(g, area.x, ys[i], w, rows[i] == -1 ? "オン / オフ" : "数値");
        else optionRow(g, area.x, ys[i], w, rows[i]);
    }
}

void drawInfo(G& g, Rect c) {
    float y = c.y;
    g.text(c.x, y, "Item Scroller", col::text);
    y += m::font + m::spY;
    g.text(c.x, y, "Minecraft Bedrock 1.26.60 / LeviLamina 26.60 / v" ITEM_SCROLLER_VERSION, col::disabled);
    y += m::font + m::spY;
    g.text(c.x, y, "by Noyn", col::disabled);
    y += m::font + m::spY;
    g.fill({c.x, y, c.w, 1}, col::separator);
    y += 1 + m::spY;
    for (auto const* para : {
             "masa さんの Java 版 Item Scroller (と TweakerMore の一部) を移植した設定画面です。プレイ中に I + C で開き、Esc で閉じます。",
             "設定は mods/ItemScroller/config/itemscroller.json に保存されます。",
         }) {
        for (auto const& l : g.wrap(para, c.w)) {
            g.text(c.x, y, l, col::text);
            y += m::font;
        }
        y += m::spY;
    }
}

void drawCaptureModal(G& g, float W, float H) {
    if (gCapture < 0) return;
    g.fill({0, 0, W, H}, col::modalDim);
    auto const& o     = options()[static_cast<size_t>(gCapture)];
    std::string l1    = optLabel(o);
    std::string l2    = "キー入力待ち / 押したキーを全部離すと確定 / Escで取消";
    std::string l3    = gCaptureKeys.empty() ? std::string("入力: -") : "入力: " + [&] {
        hotkey::Combo cmb;
        cmb.keys = gCaptureKeys;
        return prettyKeys(hotkey::toStorage(cmb));
    }();
    float w = std::max({g.tw(l1), g.tw(l2), g.tw(l3), g.tw("キーを割当")}) + 2 * m::winPad;
    w       = std::max(w, 280.0f);
    float h = m::frameH + m::winPad + 3 * (m::font + m::spY) + m::frameH + m::winPad;
    Rect  r{std::round((W - w) / 2), std::round((H - h) / 2), w, h};
    g.round(r, m::rounding, col::popup);
    g.round({r.x, r.y, r.w, m::frameH}, m::rounding, col::titleBg, true, false);
    g.ring(r, m::rounding, col::border);
    g.text(r.x + m::padX + 4, r.y + m::padY, "キーを割当", col::text);
    float y = r.y + m::frameH + m::winPad;
    g.text(r.x + m::winPad, y, l1, col::text);
    y += m::font + m::spY;
    g.text(r.x + m::winPad, y, l2, col::text);
    y += m::font + m::spY;
    g.text(r.x + m::winPad, y, l3, col::accent);
    y += m::font + m::spY;
    gCaptureCancel = {r.x + m::winPad, y, buttonW(g, "取消"), m::frameH};
    button(g, gCaptureCancel, "取消");
}

void drawWindow(G& g, float W, float H) {
    // window: 78 % of the display, centered (ImGuiCond_Appearing)
    float maxW = std::max(160.0f, W - 24), maxH = std::max(140.0f, H - 24);
    float ww = std::clamp(W * 0.78f, std::min(720.0f, maxW), maxW);
    float wh = std::clamp(H * 0.78f, std::min(440.0f, maxH), maxH);
    Rect  win{std::round((W - ww) / 2), std::round((H - wh) / 2), ww, wh};
    float titleH = m::frameH;

    g.round(win, m::rounding, col::windowBg);
    g.round({win.x, win.y, win.w, titleH}, m::rounding, col::titleBg, true, false);
    g.ring(win, m::rounding, col::border);
    g.text(win.x + m::padX + 4, win.y + m::padY, "Item Scroller", col::text);
    // resize grip (bottom right, follows the rounded corner)
    {
        float s = std::floor(std::max(m::font * 1.35f, m::rounding + 1 + m::font * 0.2f));
        float r = m::rounding, right = win.x + win.w - 1, bottom = win.y + win.h - 1;
        for (float i = 0; i < s; i += 1) {
            float y     = bottom - s + 1 + i;
            float wdt   = i + 1; // the triangle widens towards the bottom
            float d     = bottom - y;
            float inset = d < r ? r - std::sqrt(std::max(0.0f, r * r - (r - d) * (r - d))) : 0.0f;
            if (wdt - inset > 0) g.fill({right + 1 - wdt, y, wdt - inset, 1}, col::resizeGrip);
        }
    }

    Rect inner{win.x + m::winPad, win.y + titleH + m::winPad, win.w - 2 * m::winPad, win.h - titleH - 2 * m::winPad};

    // sidebar
    float longest = 0;
    for (auto const* l : {"機能", "キー割当", "一般設定", "情報"}) longest = std::max(longest, g.tw(l));
    float labelW = longest + 2 * m::padX + 2 * m::winPad + m::scrollbar;
    float sideW  = std::max(labelW, std::clamp(inner.w * 0.20f, 136.0f, 180.0f));
    Rect  side{inner.x, inner.y, sideW, inner.h};
    g.round(side, m::childRounding, col::childBg);
    g.ring(side, m::childRounding, col::border);
    float sx = side.x + m::winPad, sw = side.w - 2 * m::winPad, y = side.y + m::winPad;
    g.text(sx, y, "ITEM", col::accent);
    g.text(sx + g.tw("ITEM") + m::spX, y, "SCROLLER", col::disabled);
    y += m::font + m::spY;
    g.fill({side.x, y, side.w, 1}, col::separator);
    y += 1 + m::spY;

    auto pageButton = [&](Page page, char const* label) {
        bool active = gPage == page;
        Rect r{sx, y, sw, 31};
        g.round(r, m::frameRounding, hovered(r) ? col::buttonHov : active ? col::headerAct : col::childBg);
        g.ring(r, m::frameRounding, col::border);
        g.text(r.x + (r.w - g.tw(label)) / 2, r.y + (r.h - m::font) / 2, label, col::text);
        if (active) g.round({r.x + 2, r.y + 5, 3, r.h - 10}, 2, col::accent);
        addHit(r, [page](int b) {
            if (b == 1) setPage(page);
        });
        y += 31 + m::spY;
    };
    g.text(sx, y, "メイン", col::disabled);
    y += m::font + m::spY;
    pageButton(Modules, "機能");
    y += m::spY;
    g.text(sx, y, "設定", col::disabled);
    y += m::font + m::spY;
    pageButton(Keys, "キー割当");
    pageButton(General, "一般設定");
    pageButton(Info, "情報");

    if (gPage == Modules && gDetail < 0) {
        y += m::spY;
        separatorText(g, sx, y, sw, "カテゴリ");
        y += m::frameH + m::spY;
        auto category = [&](int cat, char const* label) {
            if (y + 31 > side.y + side.h - m::winPad) return;
            Rect r{sx, y, sw, 31};
            button(g, r, label, gCategory == cat ? col::buttonAct : col::button);
            addHit(r, [cat](int b) {
                if (b == 1) {
                    gCategory = cat;
                    gScroll   = 0;
                }
            });
            y += 31 + m::spY;
        };
        category(-1, "すべて");
        for (int ccat = 0; ccat < CatCount; ++ccat) category(ccat, catName(ccat));
        y += m::spY;
        if (y + m::frameH <= side.y + side.h - m::winPad) {
            Rect box{sx, y, m::frameH, m::frameH};
            Rect all{sx, y, m::frameH + m::inner + g.tw("お気に入りのみ"), m::frameH};
            g.round(box, m::frameRounding, hovered(all) ? col::frameHov : col::frame);
            g.ring(box, m::frameRounding, col::border);
            if (gFavOnly) checkMark(g, box);
            g.text(box.x + box.w + m::inner, y + m::padY, "お気に入りのみ", col::text);
            addHit(all, [](int b) {
                if (b == 1) {
                    gFavOnly = !gFavOnly;
                    gScroll  = 0;
                }
            });
        }
    }

    // content (child without border: no padding)
    Rect content{side.x + side.w + m::spX, inner.y, inner.x + inner.w - (side.x + side.w + m::spX), inner.h};
    switch (gPage) {
    case Modules:
        if (gDetail >= 0) drawDetail(g, content);
        else drawModules(g, content);
        break;
    case Keys:
        drawKeys(g, content);
        break;
    case General:
        drawGeneral(g, content);
        break;
    case Info:
        drawInfo(g, content);
        break;
    }
}

void handleKey(int vk) {
    if (gCapture >= 0) {
        if (vk == VK_ESCAPE) endCapture(false);
        else captureDown(vk);
        return;
    }
    if (gEdit >= 0) {
        if (vk == VK_RETURN || vk == VK_TAB || vk == VK_ESCAPE) applyEdit();
        else if (vk == VK_BACK) {
            if (!gEditText.empty()) gEditText.pop_back();
        } else if (char c = toChar(vk)) {
            bool list = options()[static_cast<size_t>(gEdit)].kind == Kind::List;
            if (list || (c >= '0' && c <= '9') || (c == '-' && gEditText.empty())) gEditText.push_back(c);
        }
        return;
    }
    bool searchable = gPage != Info && !(gPage == Modules && gDetail >= 0);
    if (gSearchFocus) {
        if (vk == VK_ESCAPE || vk == VK_RETURN) {
            gSearchFocus = false;
            if (vk == VK_ESCAPE) {
                gSearch.clear();
                gScroll = 0;
            }
        } else if (vk == VK_BACK) {
            if (!gSearch.empty()) gSearch.pop_back();
            gScroll = 0;
        } else if (char c = toChar(vk)) {
            gSearch.push_back(c);
            gScroll = 0;
        }
        return;
    }
    if (vk == VK_ESCAPE) {
        if (gPage == Modules && gDetail >= 0) setPage(Modules);
        else closeScreen();
        return;
    }
    if (vk == VK_BACK && gPage == Modules && gDetail >= 0) {
        setPage(Modules);
        return;
    }
    if (searchable) {
        if (char c = toChar(vk); c && c != ' ') { // typing searches
            gSearchFocus = true;
            gSearch.push_back(c);
            gScroll = 0;
        }
    }
}

void drawConfig(Painter& p, float W, float H, float mx, float my) {
    loadFavorites();
    loadPrefs();
    float k = gPx;
    G     g{p, k, 15.5f * k / 9.0f};
    float w = W / k, h = H / k;
    gMx     = mx < 0 ? -1 : mx / k;
    gMy     = my < 0 ? -1 : my / k;

    // drags (with the current pointer)
    if (gDragSlider >= 0) {
        auto& o       = options()[static_cast<size_t>(gDragSlider)];
        float sliderW = gDragRect.w - 4;
        int   range   = std::max(1, o.max - o.min);
        float grab    = std::clamp(sliderW / (range + 1), m::grabMin, sliderW);
        float t       = std::clamp((gMx - gDragRect.x - 2 - grab / 2) / std::max(1.0f, sliderW - grab), 0.0f, 1.0f);
        int   v       = o.min + static_cast<int>(std::round(t * range));
        if (v != o.i) {
            o.i = v;
            saveConfig();
        }
    }
    if (gDragScrollPtr && gDragScrollMax > 0) {
        float t         = std::clamp((gMy - gDragTrack.y - gDragThumb / 2) / std::max(1.0f, gDragTrack.h - gDragThumb), 0.0f, 1.0f);
        *gDragScrollPtr = static_cast<int>(std::round(t * gDragScrollMax));
    }

    gHits.clear();
    gScrollAreas.clear();
    refreshCombos();
    drawWindow(g, w, h);
    g.flushLayer();
    if (gCapture >= 0) {
        drawCaptureModal(g, w, h);
        g.flushLayer();
    }

    // tooltip of the top-most hovered element
    if (gCapture < 0 && gDragSlider < 0) {
        for (auto it = gHits.rbegin(); it != gHits.rend(); ++it) {
            if (hovered(it->r)) {
                tooltip(g, w, h, it->tip);
                break;
            }
        }
    }

    g.flushLayer();

    // input against what was just drawn
    std::vector<InEvent> in;
    {
        std::lock_guard lock(gInMutex);
        in.swap(gIn);
    }
    for (auto const& e : in) {
        switch (e.type) {
        case InEvent::Down:
            if (gCapture >= 0) {
                if (e.a == 1 && gCaptureCancel.contains(gMx, gMy)) endCapture(false);
                else captureDown(e.a == 1 ? VK_LBUTTON : e.a == 2 ? VK_RBUTTON : VK_MBUTTON);
                break;
            }
            {
                bool done = false;
                if (e.a == 1) { // scrollbar
                    for (auto& sa : gScrollAreas) {
                        if (sa.track.w > 0 && sa.track.contains(gMx, gMy)) {
                            gDragScrollPtr = sa.scroll;
                            gDragScrollMax = sa.max;
                            gDragTrack     = sa.track;
                            gDragThumb     = sa.thumb;
                            done           = true;
                            break;
                        }
                    }
                }
                if (done) break;
                bool focusBefore = gSearchFocus;
                gSearchFocus     = false;
                for (auto it = gHits.rbegin(); it != gHits.rend(); ++it) {
                    if (it->r.contains(gMx, gMy) && it->click) {
                        auto fn = it->click;
                        fn(e.a);
                        done = true;
                        break;
                    }
                }
                (void)focusBefore;
                if (!done) applyEdit();
            }
            break;
        case InEvent::Up:
            if (gCapture >= 0) {
                captureUp(e.a == 1 ? VK_LBUTTON : e.a == 2 ? VK_RBUTTON : VK_MBUTTON);
                break;
            }
            gDragSlider    = -1;
            gDragScrollPtr = nullptr;
            break;
        case InEvent::Wheel: {
            if (gCapture >= 0) break;
            bool used = false;
            for (auto it = gHits.rbegin(); it != gHits.rend(); ++it) {
                if (it->r.contains(gMx, gMy) && it->wheel) {
                    auto fn = it->wheel;
                    fn(e.a);
                    used = true;
                    break;
                }
            }
            if (used) break;
            for (auto& sa : gScrollAreas) {
                if (sa.r.contains(gMx, gMy) || (sa.track.w > 0 && sa.track.contains(gMx, gMy))) {
                    *sa.scroll = std::clamp(*sa.scroll - e.a, 0, sa.max);
                    break;
                }
            }
            break;
        }
        case InEvent::Key:
            handleKey(e.a);
            break;
        case InEvent::KeyUp:
            if (gCapture >= 0) captureUp(e.a);
            break;
        }
        if (!gConfigOpen) return;
    }
}

// OS cursor -> ScreenView units. The game does not report pointer moves while
// it has released the mouse, so the cursor is read from Windows directly.
std::optional<std::pair<float, float>> cursorInView(ScreenView& view) {
    HWND  wnd = GetForegroundWindow();
    DWORD pid = 0;
    if (!wnd || !GetWindowThreadProcessId(wnd, &pid) || pid != GetCurrentProcessId()) return std::nullopt;
    RECT  rc{};
    POINT pt{};
    if (!GetClientRect(wnd, &rc) || rc.right <= 0 || rc.bottom <= 0 || !GetCursorPos(&pt) || !ScreenToClient(wnd, &pt)) {
        return std::nullopt;
    }
    glm::vec2 size = view.mSize;
    gPx            = std::clamp(size.x / rc.right, 0.1f, 2.0f);
    return std::pair{pt.x * size.x / rc.right, pt.y * size.y / rc.bottom};
}

} // namespace

void drawItemIcons(MinecraftUIRenderContext& ui, Font& font, std::vector<std::tuple<ItemStack const*, float, float, float>> const& items) {
    Painter p{ui, font};
    p.items(items);
}

void requestOpenConfig() { gPendingOpen = true; }

void configMouse(int button, bool down, int, int) { pushIn({down ? InEvent::Down : InEvent::Up, button}); }
void configWheel(int dir, int, int) { pushIn({InEvent::Wheel, dir}); }
void configMove(int, int) {}
void configKey(int vk, bool down) { pushIn({down ? InEvent::Key : InEvent::KeyUp, vk}); }
void closeConfig() {
    if (gConfigOpen) closeScreen();
}

void render(ll::event::AfterUIRenderEvent& event, ContainerScreenController* active, int queuedClicks) {
    auto& view   = event.screenView();
    auto  client = ll::service::getClientInstance();
    if (!client) return;
    auto& ui = event.uiRenderContext();

    bool isTop = false;
    try {
        isTop = view.getScreenName() == client->getTopScreenName();
    } catch (...) {}

    // the regular game font (the debug font is monospaced)
    FontHandle fontHandle = client->getFontHandle();
    auto       fontPtr    = fontHandle.mDefaultFont.get();
    if (!fontPtr) fontPtr = ui.mDebugTextFontHandle->mDefaultFont.get();
    if (!fontPtr) return;
    Painter   p{ui, *fontPtr};
    glm::vec2 size = view.mSize;
    if (!(size.x > 0 && size.y > 0)) return;

    // ---- config screen (modal, on the top screen) ----
    if (gPendingOpen && isTop) {
        gPendingOpen = false;
        // openConfigGui has the INGAME context: only from plain gameplay (the HUD)
        std::string top;
        try {
            top = client->getTopScreenName();
        } catch (...) {}
        if (active != nullptr || !top.starts_with("hud_screen")) return;
        gConfigOpen   = true;
        gCapture      = -1;
        gEdit         = -1;
        gDragSlider   = -1;
        gSearchFocus  = false;
        gSearch.clear();
        gScroll       = 0;
        gOpenedInGame = true;
        gConfigCloseRequest = false;
        suppress::configVisibility(true); // releases the mouse and shows the arrow
        std::lock_guard lock(gInMutex);
        gIn.clear();
    }
    if (gConfigOpen) {
        if (gConfigCloseRequest.exchange(false)) {
            closeScreen();
            return;
        }
        { // as Praxis does every frame while its window is shown
            DWORD pid = 0;
            HWND  fg  = GetForegroundWindow();
            if (fg && GetWindowThreadProcessId(fg, &pid) && pid == GetCurrentProcessId() && !IsIconic(fg)) ClipCursor(nullptr);
        }
        if (!isTop) return;
        auto  pos = cursorInView(view);
        float px  = pos ? pos->first : -1, py = pos ? pos->second : -1;
        // Praxis draws with a smooth TTF font: use the game's smooth font
        bool drawn = false;
        try {
            auto&      game   = ui.mClient.getMinecraftGame_DEPRECATED();
            FontHandle smooth = game.getFontRepository()->getFontFromFontType("smooth");
            if (auto* f = smooth.mDefaultFont.get()) {
                Painter sp{ui, *f};
                drawConfig(sp, size.x, size.y, px, py);
                sp.flushRects();
                sp.flushText();
                drawn = true;
            }
        } catch (...) {}
        if (!drawn) {
            drawConfig(p, size.x, size.y, px, py);
            p.flushRects();
            p.flushText();
        }
        return;
    }

    // ---- container screen overlays ----
    if (!active || view.mController.get() != static_cast<ScreenController*>(active)) return;
    if (suppress::hidden(view.mController.get())) {
        // nothing is drawn, but auto trading still needs the row layout
        if (auto mgr = active->mContainerManagerController; mgr && trading::isTradeScreen(*mgr)) {
            inv::RegistryScope registry;
            Ctx                ctx{*active, *mgr};
            glm::vec2          pointer = view.mPointerLocationPrevious;
            drawTradeMarks(p, ctx, view, pointer.x, pointer.y, false);
        }
        return;
    }
    inv::RegistryScope registry;
    inv::ScreenScope   screenScope(active);
    auto mgr = active->mContainerManagerController;
    if (!mgr) return;
    Ctx       ctx{*active, *mgr};
    glm::vec2 pointer = view.mPointerLocationPrevious;

    if (queuedClicks > 0 && on(opt::rateLimitClickPackets)) {
        p.text(10, 10, "Buffered slot clicks: " + std::to_string(queuedClicks), 0xFFD0D0D0, false);
    }

    bool modOn = on(opt::modMainToggle);
    bool showRecipes = false;
    if (modOn && on(opt::enableCraftingFeatures) && crafting::isCraftingScreen(*mgr) && !gTextFocus) {
        auto hk     = hotkeys();
        showRecipes = hotkey::active(hk.combo(opt::recipeView), true);
    }
    gRecipeViewShown = showRecipes;
    if (showRecipes) {
        drawRecipeView(p, view, size.x, size.y, pointer.x, pointer.y);
    } else {
        gHoveredRecipe = -1;
    }
    if (modOn && trading::isTradeScreen(*mgr)) drawTradeMarks(p, ctx, view, pointer.x, pointer.y, true);
    p.flushRects();
    p.flushText();
}

} // namespace item_scroller::overlay
