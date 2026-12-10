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

#define ITEM_SCROLLER_VERSION "0.9.0"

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
// Config screen: the layout of the Java mod's malilib config screen (tabs, one
// row per option: name, value, reset) drawn in the look of Bedrock's OreUI.
// Everything is laid out in screen pixels and converted to ScreenView units
// when drawn.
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

// ---- palette (ARGB): Bedrock's OreUI ----
namespace col {
constexpr unsigned dim       = 0xA6000000;
constexpr unsigned edge      = 0xFF1E1E1F; // outlines
constexpr unsigned panel     = 0xFF313233;
constexpr unsigned header    = 0xFF48494A;
constexpr unsigned row       = 0xFF48494A;
constexpr unsigned rowHov    = 0xFF58595B;
constexpr unsigned rowSide   = 0xFF3A3B3C;
constexpr unsigned text      = 0xFFFFFFFF;
constexpr unsigned sub       = 0xFFB1B2B5;
constexpr unsigned faint     = 0xFF8C8D90;
constexpr unsigned btn       = 0xFFD0D1D4;
constexpr unsigned btnHov    = 0xFFB1B2B5;
constexpr unsigned btnSide   = 0xFF58585A;
constexpr unsigned btnHi     = 0xFFECEDEE;
constexpr unsigned btnText   = 0xFF1E1E1F;
constexpr unsigned btnFaint  = 0xFF6D6E70; // "unset" on a gray button
constexpr unsigned conflict  = 0xFFB3261E; // duplicate key on a gray button
constexpr unsigned off       = 0xFF5A5B5C; // disabled button
constexpr unsigned offSide   = 0xFF3A3B3C;
constexpr unsigned offText   = 0xFF8C8D90;
constexpr unsigned green     = 0xFF3C8527;
constexpr unsigned greenHov  = 0xFF2A641C;
constexpr unsigned greenSide = 0xFF1D4D13;
constexpr unsigned greenHi   = 0xFF4F913C;
constexpr unsigned green2    = 0xFF6CC349; // green text on the panel
constexpr unsigned track     = 0xFF8C8D90;
constexpr unsigned trackHov  = 0xFF7A7B7E;
constexpr unsigned field     = 0xFF1E1E1F;
constexpr unsigned warn      = 0xFFFFE866;
constexpr unsigned tipBg     = 0xF5101011;
constexpr unsigned tipLine   = 0xFF5A5B5C;
} // namespace col

// ---- metrics (pixels) ----
namespace m {
constexpr float font = 21, pad = 14, gap = 6, lip = 4, knobW = 16, scrollbar = 12;
constexpr float headerH = 54, tabH = 38, ctlH = 34, rowH = 48, rowGap = 4;
} // namespace m

// ---- UTF-8 helpers ----
size_t cpLen(unsigned char c) { return c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : (c >> 3) == 30 ? 4 : 1; }

// ---- UI font: Noto Sans JP (SIL OFL 1.1), as OreUI uses Noto Sans,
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

int   gFontGen    = 0; // bumped when the font changes (width caches)
HFONT gPrimary    = nullptr;
HFONT gFallback   = nullptr; // Japanese for the Latin fonts
int   gAscPrimary = 0, gAscFallback = 0, gAscent = 0;

HFONT makeFont(wchar_t const* face) {
    LOGFONTW lf{};
    lf.lfHeight  = 21; // cell height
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

bool selectFonts() {
    if (gPrimary) DeleteObject(gPrimary);
    if (gFallback) DeleteObject(gFallback);
    gFallback = nullptr;
    gPrimary  = makeFont({L"Noto Sans JP Regular", L"Noto Sans JP"});
    if (!gPrimary) return false;
    gAscPrimary  = ascentOf(gPrimary);
    gAscFallback = 0;
    gAscent      = gAscPrimary;
    gCellH       = 21 + 4;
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
        for (auto const* file : {"NotoSansJP-wght.ttf"}) {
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
        if (!selectFonts()) {
            logger.warn("font: Noto Sans JP could not be selected, using the game font");
            return false;
        }
        gOk = true;
        logger.info("font: Noto Sans JP loaded");
    } catch (...) {}
    return gOk;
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
    std::vector<TextCmd> queue; // UI-font text, drawn when the layer is flushed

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

// ---- widgets (OreUI look: square corners, a dark outline, a lip under the face) ----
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

Rect inset(Rect r, float d) { return {r.x + d, r.y + d, r.w - 2 * d, r.h - 2 * d}; }

// Drops whole code points from the end until the text fits ("..." added).
std::string fitEnd(G& g, std::string s, float w) {
    if (g.tw(s) <= w) return s;
    auto pop = [&] {
        while (!s.empty() && (static_cast<unsigned char>(s.back()) & 0xC0) == 0x80) s.pop_back();
        if (!s.empty()) s.pop_back();
    };
    while (!s.empty() && g.tw(s + "...") > w) pop();
    return s + "...";
}
// Drops code points from the front (text being typed keeps its end visible).
std::string fitStart(G& g, std::string s, float w) {
    while (!s.empty() && g.tw(s) > w) s.erase(0, cpLen(static_cast<unsigned char>(s[0])));
    return s;
}

enum class Btn { Gray, Green, Off };
unsigned btnText(Btn s) { return s == Btn::Green ? col::text : s == Btn::Off ? col::offText : col::btnText; }

// face over a darker lip, a light line along the top
void button3d(G& g, Rect r, Btn style, bool hot) {
    unsigned face = col::btn, lip = col::btnSide, hi = col::btnHi;
    if (style == Btn::Green) face = hot ? col::greenHov : col::green, lip = col::greenSide, hi = col::greenHi;
    else if (style == Btn::Off) face = col::off, lip = col::offSide, hi = col::off;
    else if (hot) face = col::btnHov;
    g.fill(r, col::edge);
    Rect in = inset(r, 1);
    g.fill({in.x, in.y + in.h - m::lip, in.w, m::lip}, lip);
    Rect f{in.x, in.y, in.w, in.h - m::lip};
    g.fill(f, face);
    g.fill({f.x, f.y, f.w, 2}, hi);
}
// the face of a button3d (where its label goes)
Rect faceOf(Rect r) { return {r.x + 1, r.y + 1, r.w - 2, r.h - 2 - m::lip}; }

void button(G& g, Rect r, std::string const& label, Btn style = Btn::Gray, unsigned fg = 0) {
    button3d(g, r, style, style != Btn::Off && hovered(r));
    Rect  f = faceOf(r);
    auto  s = fitEnd(g, label, f.w - 8);
    g.text(f.x + (f.w - g.tw(s)) / 2, f.y + 1 + (f.h - m::font) / 2, s, fg ? fg : btnText(style));
}
float buttonW(G& g, std::string const& label) { return g.tw(label) + 28; }

// OreUI switch: green with a bar when on, gray with a ring when off, square knob
void toggle(G& g, Rect r, bool on) {
    bool hot = hovered(r);
    g.fill(r, col::edge);
    Rect t = inset(r, 2);
    g.fill(t, on ? (hot ? col::greenHov : col::green) : (hot ? col::trackHov : col::track));
    float kw = t.h;
    float free = t.w - kw;
    float cx = on ? t.x + free / 2 : t.x + kw + free / 2, cy = t.y + t.h / 2;
    if (on) g.fill({std::round(cx - 1), std::round(cy - t.h * 0.28f), 2, std::round(t.h * 0.56f)}, col::text);
    else g.circle(cx, cy, t.h * 0.22f, 1.6f, col::text);
    button3d(g, {on ? t.x + t.w - kw : t.x, t.y, kw, t.h}, Btn::Gray, false);
}

// track with a green filled part and a square knob
void slider(G& g, Rect r, float t, bool active) {
    float cy = std::round(r.y + r.h / 2);
    Rect  bar{r.x, cy - 4, r.w, 8};
    g.fill(bar, col::edge);
    Rect in = inset(bar, 1);
    g.fill(in, col::track);
    float kx = std::round(r.x + t * (r.w - m::knobW));
    g.fill({in.x, in.y, std::max(0.0f, kx + m::knobW / 2 - in.x), in.h}, col::green);
    button3d(g, {kx, r.y, m::knobW, r.h}, Btn::Gray, active || hovered(r));
}

void field(G& g, Rect r, std::string const& text, bool focus, std::string const& hint = {}) {
    g.fill(r, focus ? col::text : hovered(r) ? col::sub : col::faint);
    Rect in = inset(r, 2);
    g.fill(in, col::field);
    float tx = in.x + 8, tw = in.w - 16, ty = in.y + (in.h - m::font) / 2;
    if (text.empty() && !focus) g.text(tx, ty, fitEnd(g, hint, tw), col::faint);
    else if (focus) g.text(tx, ty, fitStart(g, text + "_", tw), col::text);
    else g.text(tx, ty, fitEnd(g, text, tw), col::text);
}

void closeIcon(G& g, Rect f, unsigned c) {
    float cx = f.x + f.w / 2, cy = f.y + f.h / 2, s = std::min(f.w, f.h) * 0.26f;
    g.line(cx - s, cy - s, cx + s, cy + s, 2.2f, c);
    g.line(cx - s, cy + s, cx + s, cy - s, 2.2f, c);
}
void searchIcon(G& g, float x, float y, unsigned c) {
    g.circle(x + 6, y + 6, 5, 1.8f, c);
    g.line(x + 9.5f, y + 9.5f, x + 14, y + 14, 2.2f, c);
}

void tooltip(G& g, float W, float H, std::vector<std::string> const& lines) {
    if (lines.empty()) return;
    std::vector<std::pair<std::string, bool>> out; // line, first paragraph
    for (size_t i = 0; i < lines.size(); ++i) {
        for (auto const& l : g.wrap(lines[i], 440)) out.emplace_back(l, i == 0);
    }
    float w = 0;
    for (auto const& [l, first] : out) w = std::max(w, g.tw(l));
    float lineH = m::font + 2;
    float h     = out.size() * lineH + 16;
    w += 20;
    float x = gMx + 16, y = gMy + 12;
    if (x + w > W) x = std::max(0.0f, gMx - w - 6);
    if (y + h > H) y = std::max(0.0f, H - h);
    Rect r{std::round(x), std::round(y), w, h};
    g.fill(r, col::edge);
    g.fill(inset(r, 1), col::tipLine);
    g.fill(inset(r, 2), col::tipBg);
    for (size_t i = 0; i < out.size(); ++i) {
        g.text(r.x + 10, r.y + 8 + i * lineH, out[i].first, out[i].second ? col::text : col::sub);
    }
}

// Scrollable column of rows of known height; scrolled by whole rows.
// Returns the y of each visible row (-1 for hidden ones).
std::vector<float> listRows(G& g, Rect area, std::vector<float> const& heights, int& scroll) {
    float total = 0;
    for (float h : heights) total += h;
    bool  bar = total > area.h + 0.5f;
    int   fit = 0;
    float acc = 0;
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
        g.fill(track, col::edge);
        float frac = std::clamp(area.h / total, 0.05f, 1.0f);
        float th   = std::max(24.0f, (track.h - 2) * frac);
        float ty   = track.y + 1 + (track.h - 2 - th) * (maxScroll ? static_cast<float>(scroll) / maxScroll : 0);
        button3d(g, {track.x + 1, std::round(ty), track.w - 2, std::round(th)}, Btn::Gray, gDragScrollPtr == &scroll || hovered(track));
        sa.track = track;
        sa.thumb = th;
    }
    gScrollAreas.push_back(sa);
    return ys;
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
// The tabs of the Java config screen (malilib), plus the display settings.
struct TabDef {
    char const* jp;
    char const* en;
    int         tab; // Tab, or -1: display settings
};
std::vector<TabDef> const& tabs() {
    static std::vector<TabDef> const v{
        {"一般", "Generic", static_cast<int>(Tab::Generic)},
        {"トグル", "Toggles", static_cast<int>(Tab::Toggles)},
        {"ホットキー", "Hotkeys", static_cast<int>(Tab::Hotkeys)},
        {"TweakerMore", "TweakerMore", static_cast<int>(Tab::TweakerMore)},
        {"AmaTweaks", "AmaTweaks", static_cast<int>(Tab::AmaTweaks)},
        {"AmaTweaks ホットキー", "AmaTweaks Hotkeys", static_cast<int>(Tab::AmaHotkeys)},
        {"表示", "Display", -1},
    };
    return v;
}

int                   gTab = 0;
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
Rect                  gDragRect; // the slider being dragged
int                   gDragScrollMax = 0;
Rect                  gDragTrack;
float                 gDragThumb = 0;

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
    }
}
void savePrefs() {
    std::ofstream out(prefsPath(), std::ios::trunc);
    out << "nameMode=" << gNameMode << "\n";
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

void setTab(int tab) {
    applyEdit();
    gTab         = std::clamp(tab, 0, static_cast<int>(tabs().size()) - 1);
    gScroll      = 0;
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

// ---- option rows ----
std::string tabName(TabDef const& t) { return gNameMode == 2 ? t.en : t.jp; }

std::vector<std::string> optionTip(Option const& o) {
    std::vector<std::string> tip{optLabel(o) + "  (" + o.name + ")"};
    for (auto const& l : splitLines(o.comment)) tip.push_back(l);
    if (o.kind == Kind::Hotkey) tip.push_back(o.inGame ? "ゲーム操作中に使えます" : "所持品・収納画面で使えます");
    return tip;
}

void setInt(int id, int v) {
    auto& o = options()[static_cast<size_t>(id)];
    v       = std::clamp(v, o.min, o.max);
    if (v == o.i) return;
    o.i = v;
    saveConfig();
}

// One row: the name on the left, the value from `ctlX`, a reset button on the right.
void optionRow(G& g, Rect row, float ctlX, int id) {
    auto&      o   = options()[static_cast<size_t>(id)];
    auto const tip = optionTip(o);
    bool       hot = hovered(row);
    g.fill(row, col::edge);
    Rect body = inset(row, 1);
    g.fill({body.x, body.y + body.h - 2, body.w, 2}, col::rowSide);
    g.fill({body.x, body.y, body.w, body.h - 2}, hot ? col::rowHov : col::row);
    float cy = body.y + (body.h - 2) / 2;
    g.text(body.x + m::pad, cy - m::font / 2, fitEnd(g, optLabel(o), ctlX - body.x - 2 * m::pad), col::text);
    addHit({row.x, row.y, ctlX - row.x, row.h}, {}, tip);

    // reset (malilib keeps it in place, greyed out while the value is the default)
    std::string reset  = "リセット";
    float       resetW = buttonW(g, reset);
    Rect        rb{body.x + body.w - m::pad - resetW, cy - m::ctlH / 2, resetW, m::ctlH};
    bool        mod    = o.isModified();
    button(g, rb, reset, mod ? Btn::Gray : Btn::Off);
    if (mod) {
        addHit(rb, [id](int b) {
            if (b != 1) return;
            options()[static_cast<size_t>(id)].reset();
            if (gEdit == id) gEdit = -1;
            saveConfig();
        }, {"初期値に戻す"});
    }
    float right = rb.x - m::gap * 2;
    float avail = std::max(60.0f, right - ctlX);

    switch (o.kind) {
    case Kind::Bool: {
        Rect t{ctlX, cy - 13, 56, 26};
        toggle(g, t, o.b);
        g.text(t.x + t.w + 10, cy - m::font / 2, o.b ? "オン" : "オフ", o.b ? col::text : col::sub);
        Rect area{ctlX, row.y, std::min(avail, t.w + 10 + g.tw("オフ") + 4), row.h};
        addHit(area, [id](int b) {
            if (b != 1) return;
            applyEdit();
            auto& op = options()[static_cast<size_t>(id)];
            op.b     = !op.b;
            saveConfig();
        }, tip);
        break;
    }
    case Kind::Int: {
        bool  editing = gEdit == id;
        Rect  box{ctlX, cy - m::ctlH / 2, 76, m::ctlH};
        field(g, box, editing ? gEditText : std::to_string(o.i), editing);
        auto& hb = addHit(box, [id](int b) {
            if (b != 1 && b != 2) return;
            if (gEdit != id) applyEdit();
            gEdit     = id;
            gEditText = b == 2 ? std::string() : std::to_string(options()[static_cast<size_t>(id)].i);
        }, {"クリックで数値を入力 (Enter で確定)", "右クリックで空にして入力"});
        auto wheel = [id](int dir) {
            auto const& op = options()[static_cast<size_t>(id)];
            setInt(id, op.i + dir * (hotkey::keyHeld(VK_SHIFT) ? 10 : 1));
        };
        hb.wheel = wheel;
        float sw = std::min(300.0f, avail - box.w - m::gap * 2);
        if (sw >= 60) {
            Rect  s{box.x + box.w + m::gap * 2, cy - 11, sw, 22};
            int   range = std::max(1, o.max - o.min);
            slider(g, s, static_cast<float>(o.i - o.min) / range, gDragSlider == id);
            auto& sh = addHit(s, [id, s](int b) {
                if (b != 1) return;
                applyEdit();
                gDragSlider = id;
                gDragRect   = s;
            }, {"ドラッグ / ホイールで変更 (Shift で 10 ずつ)", std::to_string(o.min) + " 〜 " + std::to_string(o.max)});
            sh.wheel = wheel;
        }
        break;
    }
    case Kind::List: {
        bool editing = gEdit == id;
        Rect f{ctlX, cy - m::ctlH / 2, avail, m::ctlH};
        field(g, f, editing ? gEditText : o.keys, editing, "(空)");
        addHit(f, [id](int b) {
            if (b != 1 && b != 2) return;
            if (gEdit != id) applyEdit();
            gEdit     = id;
            gEditText = b == 2 ? std::string() : options()[static_cast<size_t>(id)].keys;
        }, {"クリックで編集 (Enter で確定)", "アイテム ID をカンマで区切って入力 (例: minecraft:firework_rocket)"});
        break;
    }
    case Kind::Hotkey: {
        Rect b{ctlX, cy - m::ctlH / 2, std::min(avail, 260.0f), m::ctlH};
        int  conf  = conflictCount(id);
        bool unset = hotkey::parse(o.keys).empty();
        button(g, b, prettyKeys(o.keys), Btn::Gray, conf ? col::conflict : unset ? col::btnFaint : col::btnText);
        std::vector<std::string> btip{"クリックで割り当て / 右クリックで解除"};
        if (conf) btip.insert(btip.begin(), "ほかのキーと重複: " + conflictWith(id));
        addHit(b, [id](int btn) {
            if (btn == 1) beginCapture(id);
            else if (btn == 2) {
                options()[static_cast<size_t>(id)].keys.clear();
                saveConfig();
            }
        }, btip);
        if (conf) g.text(b.x + b.w + 10, cy - m::font / 2, "重複", col::warn);
        break;
    }
    }
}

// a row of choices, the chosen one green
void choiceRow(G& g, Rect row, float ctlX, std::string const& label, std::vector<std::string> const& choices, int chosen,
               std::function<void(int)> pick, std::string const& tip) {
    g.fill(row, col::edge);
    Rect body = inset(row, 1);
    g.fill({body.x, body.y + body.h - 2, body.w, 2}, col::rowSide);
    g.fill({body.x, body.y, body.w, body.h - 2}, hovered(row) ? col::rowHov : col::row);
    float cy = body.y + (body.h - 2) / 2;
    g.text(body.x + m::pad, cy - m::font / 2, label, col::text);
    addHit({row.x, row.y, ctlX - row.x, row.h}, {}, {label, tip});
    float x = ctlX;
    for (int i = 0; i < static_cast<int>(choices.size()); ++i) {
        Rect b{x, cy - m::ctlH / 2, buttonW(g, choices[static_cast<size_t>(i)]), m::ctlH};
        button(g, b, choices[static_cast<size_t>(i)], i == chosen ? Btn::Green : Btn::Gray);
        addHit(b, [pick, i](int btn) {
            if (btn == 1) pick(i);
        }, {tip});
        x += b.w + m::gap;
    }
}

// options of the current tab that match the search
std::vector<int> tabOptions() {
    std::vector<int> ids;
    int              t = tabs()[static_cast<size_t>(gTab)].tab;
    if (t < 0) return ids;
    auto const& all = options();
    for (int i = 0; i < static_cast<int>(all.size()); ++i) {
        if (static_cast<int>(all[static_cast<size_t>(i)].tab) == t && optionMatches(all[static_cast<size_t>(i)])) ids.push_back(i);
    }
    return ids;
}

void drawList(G& g, Rect area) {
    bool display = tabs()[static_cast<size_t>(gTab)].tab < 0;
    auto ids     = tabOptions();
    int  count   = display ? 1 : static_cast<int>(ids.size());
    if (count == 0) {
        g.text(area.x + m::pad, area.y + m::pad, "条件に一致する設定はありません。", col::sub);
        return;
    }
    std::vector<float> heights(static_cast<size_t>(count), m::rowH + m::rowGap);
    auto               ys  = listRows(g, area, heights, gScroll);
    bool               bar = gScrollAreas.back().track.w > 0;
    float              w   = area.w - (bar ? m::scrollbar + m::gap : 0);

    // the value column starts after the longest name, as in malilib
    float labelW = display ? g.tw("名前の表示") : 0;
    for (int id : ids) labelW = std::max(labelW, g.tw(optLabel(options()[static_cast<size_t>(id)])));
    float ctlX = area.x + std::clamp(labelW + 2 * m::pad + 12, 160.0f, w * 0.48f);

    for (int i = 0; i < count; ++i) {
        float y = ys[static_cast<size_t>(i)];
        if (y < 0) continue;
        Rect row{area.x, y, w, m::rowH};
        if (display) {
            choiceRow(g, row, ctlX, "名前の表示", {"日本語", "日本語 (English)", "English"}, gNameMode, [](int i2) {
                gNameMode = i2;
                savePrefs();
            }, "設定名とタブの表示 (検索はどれでもできます)");
        } else {
            optionRow(g, row, ctlX, ids[static_cast<size_t>(i)]);
        }
    }
}

void drawWindow(G& g, float W, float H) {
    g.fill({0, 0, W, H}, col::dim);
    float maxW = std::max(320.0f, W - 24), maxH = std::max(240.0f, H - 24);
    float ww   = std::clamp(W * 0.84f, std::min(760.0f, maxW), std::min(1280.0f, maxW));
    float wh   = std::clamp(H * 0.86f, std::min(460.0f, maxH), maxH);
    Rect  win{std::round((W - ww) / 2), std::round((H - wh) / 2), ww, wh};
    g.fill(win, col::edge);
    Rect body = inset(win, 2);
    g.fill(body, col::panel);

    // header: title in the middle, close on the right
    Rect hd{body.x, body.y, body.w, m::headerH};
    g.fill(hd, col::header);
    g.fill({hd.x, hd.y + hd.h - 2, hd.w, 2}, col::edge);
    std::string title = "Item Scroller";
    std::string ver   = "v" ITEM_SCROLLER_VERSION;
    float       tw    = g.tw(title) + 10 + g.tw(ver);
    float       ty    = hd.y + (hd.h - 2 - m::font) / 2;
    g.text(hd.x + (hd.w - tw) / 2, ty, title, col::text);
    g.text(hd.x + (hd.w - tw) / 2 + g.tw(title) + 10, ty, ver, col::sub);
    Rect cb{hd.x + hd.w - m::pad - 34, hd.y + (hd.h - 2 - 34) / 2, 34, 34};
    button3d(g, cb, Btn::Gray, hovered(cb));
    closeIcon(g, faceOf(cb), col::btnText);
    addHit(cb, [](int b) {
        if (b == 1) closeScreen();
    }, {"閉じる (Esc)"});

    // tabs (they wrap onto more lines when the window is narrow)
    float x = body.x + m::pad, y = hd.y + hd.h + m::pad;
    float right = body.x + body.w - m::pad;
    for (int i = 0; i < static_cast<int>(tabs().size()); ++i) {
        auto  name = tabName(tabs()[static_cast<size_t>(i)]);
        float bw   = buttonW(g, name);
        if (x + bw > right && x > body.x + m::pad) {
            x = body.x + m::pad;
            y += m::tabH + m::gap;
        }
        Rect b{x, y, bw, m::tabH};
        button(g, b, name, i == gTab ? Btn::Green : Btn::Gray);
        addHit(b, [i](int btn) {
            if (btn == 1) setTab(i);
        });
        x += bw + m::gap;
    }
    y += m::tabH + m::pad;

    // search
    bool display = tabs()[static_cast<size_t>(gTab)].tab < 0;
    if (!display) {
        Rect s{body.x + m::pad, y, body.w - 2 * m::pad, m::ctlH + 2};
        field(g, {s.x, s.y, s.w, s.h}, gSearch, gSearchFocus, "      設定名で検索 (modified で変更した項目)");
        if (gSearch.empty() && !gSearchFocus) searchIcon(g, s.x + 10, s.y + (s.h - 14) / 2, col::faint);
        addHit(s, [](int b) {
            applyEdit();
            gSearchFocus = true;
            if (b == 2) {
                gSearch.clear();
                gScroll = 0;
            }
        });
        y += s.h + m::pad;
    }

    g.fill({body.x, y - m::pad / 2 - 1, body.w, 2}, col::edge);
    drawList(g, {body.x + m::pad, y + m::pad / 2, body.w - 2 * m::pad, body.y + body.h - m::pad - (y + m::pad / 2)});
}

void drawCaptureModal(G& g, float W, float H) {
    if (gCapture < 0) return;
    g.fill({0, 0, W, H}, col::dim);
    auto const& o  = options()[static_cast<size_t>(gCapture)];
    std::string l1 = optLabel(o);
    std::string l2 = "割り当てるキーを押してください。全部離すと決定、Esc で取り消し";
    std::string l3 = gCaptureKeys.empty() ? std::string("-") : [&] {
        hotkey::Combo cmb;
        cmb.keys = gCaptureKeys;
        return prettyKeys(hotkey::toStorage(cmb));
    }();
    float w = std::max({g.tw(l1), g.tw(l2), g.tw(l3)}) + 2 * 20 + 24;
    w       = std::max(w, 360.0f);
    float h = m::headerH + 20 + 3 * (m::font + 10) + m::ctlH + 20;
    Rect  r{std::round((W - w) / 2), std::round((H - h) / 2), w, h};
    g.fill(r, col::edge);
    Rect body = inset(r, 2);
    g.fill(body, col::panel);
    Rect hd{body.x, body.y, body.w, m::headerH};
    g.fill(hd, col::header);
    g.fill({hd.x, hd.y + hd.h - 2, hd.w, 2}, col::edge);
    std::string title = "キーの割り当て";
    g.text(hd.x + (hd.w - g.tw(title)) / 2, hd.y + (hd.h - 2 - m::font) / 2, title, col::text);
    float y = hd.y + hd.h + 20;
    g.text(body.x + 20, y, l1, col::text);
    y += m::font + 10;
    g.text(body.x + 20, y, l2, col::sub);
    y += m::font + 10;
    g.text(body.x + 20, y, l3, col::green2);
    y += m::font + 10;
    gCaptureCancel = {body.x + body.w - 20 - buttonW(g, "キャンセル"), y, buttonW(g, "キャンセル"), m::ctlH};
    button(g, gCaptureCancel, "キャンセル");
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
        closeScreen();
        return;
    }
    if (vk == VK_TAB) { // next tab (Shift: previous)
        int n = static_cast<int>(tabs().size());
        setTab((gTab + (hotkey::keyHeld(VK_SHIFT) ? n - 1 : 1)) % n);
        return;
    }
    if (tabs()[static_cast<size_t>(gTab)].tab >= 0) {
        if (char c = toChar(vk); c && c != ' ') { // typing searches
            gSearchFocus = true;
            gSearch.push_back(c);
            gScroll = 0;
        }
    }
}

void drawConfig(Painter& p, float W, float H, float mx, float my) {

    loadPrefs();
    float k = gPx;
    G     g{p, k, 15.5f * k / 9.0f};
    float w = W / k, h = H / k;
    gMx     = mx < 0 ? -1 : mx / k;
    gMy     = my < 0 ? -1 : my / k;

    // drags (with the current pointer)
    if (gDragSlider >= 0) {
        auto& o     = options()[static_cast<size_t>(gDragSlider)];
        int   range = std::max(1, o.max - o.min);
        float t     = std::clamp((gMx - gDragRect.x - m::knobW / 2) / std::max(1.0f, gDragRect.w - m::knobW), 0.0f, 1.0f);
        setInt(gDragSlider, o.min + static_cast<int>(std::round(t * range)));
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
        { // the cursor stays free while the screen is shown
            DWORD pid = 0;
            HWND  fg  = GetForegroundWindow();
            if (fg && GetWindowThreadProcessId(fg, &pid) && pid == GetCurrentProcessId() && !IsIconic(fg)) ClipCursor(nullptr);
        }
        if (!isTop) return;
        auto  pos = cursorInView(view);
        float px  = pos ? pos->first : -1, py = pos ? pos->second : -1;
        // without the UI font: the game's smooth font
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
