// Overlays: the crafting recipe view (RenderEventHandler), villager favorite
// stars (MixinMerchantScreen) and the malilib-style config screen (GuiConfigs).

#include "Overlay.h"
#include "HarnessLink.h"
#include "Sprites.h"

#include "Config.h"
#include "Crafting.h"
#include "Hotkey.h"
#include "Inv.h"
#include "Lang.h"
#include "Suppress.h"
#include "Trading.h"
#include "mod/ItemScrollerMod.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <functional>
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
#include "mc/client/player/LocalPlayer.h"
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

#define ITEM_SCROLLER_VERSION ITEMSCROLLER_VERSION // set in xmake.lua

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

// Java draws every character with the font that has it: Latin letters keep the
// game's own font next to Japanese or Chinese ones. Bedrock takes one font for
// the whole text, so mixed texts are drawn in parts. Formatting codes carry over.
template <class F>
void eachRun(std::string const& s, F&& part) {
    std::string codes, run;
    int         kind = 0; // 1: the game's own font, 2: the font of wide characters
    for (std::size_t i = 0; i < s.size();) {
        auto const c = static_cast<unsigned char>(s[i]);
        if (c == 0xC2 && i + 2 < s.size() && static_cast<unsigned char>(s[i + 1]) == 0xA7) {
            std::string const code = s.substr(i, 3);
            run += code;
            codes = code[2] == 'r' ? std::string{} : codes + code;
            i += 3;
            continue;
        }
        std::size_t const n    = c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : (c >> 3) == 30 ? 4 : 1;
        int const         want = c == ' ' ? kind : n >= 3 ? 2 : 1;
        if (kind != 0 && want != kind) {
            part(run, kind == 1);
            run = codes;
        }
        if (want != 0) kind = want;
        run.append(s, i, n);
        i += n;
    }
    if (!run.empty()) part(run, kind != 2);
}
// The game draws the Latin letters of its smooth font smaller than the wide ones, low in the line and with a shadow a whole
// GUI pixel away: brought in line with each other here. As in MiniHUD.
constexpr float kLatin = 1.12f, kLatinUp = 1.4f, kShadow = 0.5f;
bool            gSmooth = false; // the font in use is that of the game's menus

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
        CaretMeasureData const caret{-1, false};
        bool const  wide = std::any_of(s.begin(), s.end(), [](char ch) { return static_cast<unsigned char>(ch) >= 0xE0; });
        float const top  = gSmooth && !wide ? y - kLatinUp * scale : y;
        auto const  draw = [&](std::string const& all, float left, float high, unsigned color, bool gameShadow) {
            eachRun(all, [&](std::string const& run, bool latin) {
                float const           size = gSmooth && latin ? scale * kLatin : scale, up = high - (size - scale) * 7.0f; // one base line
                TextMeasureData const measure{size, 0.0f, gameShadow, false, false, ui::TextAlignment::Left};
                ui.drawText(font, RectangleArea{left, left + w, up, up + 10 * size}, std::string(run), argb(color), alphaOf(color), ui::TextAlignment::Left, measure, caret);
                left += runWidth(run) * size;
            });
        };
        if (shadow && gSmooth) {
            std::string plain; // without the codes for colors
            for (size_t i = 0; i < s.size(); ++i) {
                if (static_cast<unsigned char>(s[i]) == 0xC2 && i + 2 < s.size() && static_cast<unsigned char>(s[i + 1]) == 0xA7) i += 2;
                else plain += s[i];
            }
            draw(plain, x + kShadow * scale, top + kShadow * scale, (c & 0xFF000000) | ((c >> 2) & 0x3F3F3F), false);
        }
        draw(s, x, top, c, shadow && !gSmooth);
    }
    float width(std::string const& s, float scale = 1.0f) {
        float w = 0;
        eachRun(s, [&](std::string const& run, bool latin) { w += runWidth(run) * (gSmooth && latin ? scale * kLatin : scale); });
        return w;
    }
    // Of a text in one font, at scale 1. Kept: measuring is the expensive part of a frame.
    float runWidth(std::string const& s) {
        static std::unordered_map<std::string, float> cache;
        static bool                                   smooth = false;
        if (smooth != gSmooth || cache.size() > 4096) cache.clear(), smooth = gSmooth;
        if (auto it = cache.find(s); it != cache.end()) return it->second;
        int w = 0;
        try {
            w = ui.getLineLength(font, s, 1.0f, false);
        } catch (...) {}
        if (w <= 0) w = static_cast<int>(s.size() * 6);
        return cache.emplace(s, static_cast<float>(w)).first->second;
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
        constexpr int kBlock = 0, kFlat = 2, kHead = 1000;
        std::vector<int> chunks(list.size(), -1);
        for (size_t i = 0; i < list.size(); ++i) {
            auto const* stack = std::get<0>(list[i]);
            if (!stack || stack->isNull() || !stack->mItem) continue;
            try {
                bool glint = stack->mItem->isGlint(*stack);
                chunks[i]  = glint ? -2 : static_cast<int>(InventoryItemRenderer::getRenderTypeFromItem(*stack));
                // heads count as blocks but are not on the terrain atlas
                auto name = stack->getTypeName();
                if (chunks[i] == kBlock && (name.ends_with("_skull") || name.ends_with("_head"))) chunks[i] = kHead;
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
    auto page = lang::tr("itemscroller.gui.label.recipe_page", {std::to_string(first / crafting::kPerPage + 1), std::to_string(crafting::kPages)});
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
// Config screen: malilib's (GuiConfigsBase), with a tab per mod (Item
// Scroller, TweakerMore, AmaTweaks).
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
float                gPx           = 0.5f; // half a GUI pixel in ScreenView units

void pushIn(InEvent e) {
    std::lock_guard lock(gInMutex);
    if (gIn.size() < 512) gIn.push_back(e);
}

// ---- palette (ARGB): vanilla Java buttons as malilib shows them ----
namespace col {
constexpr unsigned dim       = 0xB0000000;
constexpr unsigned edge      = 0xFF000000; // outlines
constexpr unsigned text      = 0xFFFFFFFF;
constexpr unsigned sub       = 0xFFAAAAAA;
constexpr unsigned faint     = 0xFFA0A0A0;
constexpr unsigned btn       = 0xFF707070;
constexpr unsigned btnHov    = 0xFF7C7C8C;
constexpr unsigned btnSide   = 0xFF555555;
constexpr unsigned btnHi     = 0xFFA8A8A8;
constexpr unsigned btnText   = 0xFFE0E0E0;
constexpr unsigned off       = 0xFF2D2D2D; // disabled button
constexpr unsigned offText   = 0xFFA0A0A0;
constexpr unsigned field     = 0xFF000000;
constexpr unsigned invalid   = 0xFFFF5555;
constexpr unsigned selection = 0xFF0000AA;
} // namespace col

// ---- metrics (one pixel here = half a GUI pixel of Java, at its automatic GUI scale) ----
namespace m {
constexpr float font = 21, knobW = 16, btnH = 40, rowH = 44;
} // namespace m

// ---- UTF-8 helpers ----
size_t cpLen(unsigned char c) { return c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : (c >> 3) == 30 ? 4 : 1; }

std::wstring wide(std::string const& s) {
    int          n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(static_cast<size_t>(std::max(0, n)), L'\0');
    if (n > 0) MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

// ---- Java's screen: the images (Sprites.h), one texture ----
namespace art {
bool              gTried = false;
sprites::Atlas    gAtlas;
bool              gDirty   = false;
ResourceLocation* gLoc     = nullptr;
int               gVersion = 0;
int               gMisses  = 0;

void init() {
    if (gTried) return;
    gTried = true;
    gAtlas = sprites::load(ItemScrollerMod::getInstance().getSelf().getModDir());
    gDirty = !gAtlas.pixels.empty();
    ItemScrollerMod::getInstance().getSelf().getLogger().info("java screen: icons {}, buttons {}", gAtlas.icons, gAtlas.buttons);
}

void upload(MinecraftUIRenderContext& ui) {
    if (!gDirty) return;
    auto group = ui.mClient.getTextureGroup();
    if (!group) return;
    auto*      loc = new ResourceLocation(Core::PathView("itemscroller/java_gui_" + std::to_string(gVersion++)), ResourceFileSystem::Raw);
    mce::Image img(sprites::kWidth, sprites::kHeight, mce::ImageFormat::RGBA8Unorm, mce::ImageUsage::SRGB);
    img.mAlphaUsage = mce::AlphaUsage::Transparent;
    img.setRawImage(mce::Blob(reinterpret_cast<uint8_t const*>(gAtlas.pixels.data()), gAtlas.pixels.size() * sizeof(uint32_t)));
    group->uploadTexture(*loc, cg::ImageBuffer(std::move(img)));
    if (gLoc) {
        try {
            group->unloadTexture(*gLoc, false);
        } catch (...) {}
    }
    gLoc    = loc; // old locations are leaked on purpose, as for the font
    gDirty  = false;
    gMisses = 0;
}
} // namespace art

struct G {
    Painter& p;
    float    k;  // units per pixel
    float    ts; // text scale

    struct SpriteCmd {
        Rect  r;
        float u, v, uw, vh; // pixels of the atlas
    };
    std::vector<SpriteCmd> images;

    // rectangles first, then this layer's text (the renderer batches text last)
    void flushLayer() {
        p.flushRects();
        static HashedString const material{"ui_textured_and_glcolor"};
        flushImages(material);
        p.flushText();
    }

    void image(Rect r, float u, float v, float uw, float vh) { images.push_back({r, u, v, uw, vh}); }
    void flushImages(HashedString const& material) {
        if (images.empty()) return;
        art::upload(p.ui);
        if (art::gLoc) {
            auto                                             tex  = p.ui.getTexture(*art::gLoc, false);
            std::shared_ptr<BedrockTextureData const> const& data = tex.mClientTexture;
            if (!data || data->mIsMissingTexture == IsMissingTexture::Yes) {
                if (++art::gMisses > 30) art::gDirty = true, art::gMisses = 0; // dropped by the game: again
            } else {
                float const w = sprites::kWidth, h = sprites::kHeight;
                for (auto const& s : images) {
                    p.ui.drawImage(
                        *data->mClientTexture,
                        glm::vec2{s.r.x * k, s.r.y * k},
                        glm::vec2{s.r.w * k, s.r.h * k},
                        glm::vec2{s.u / w, s.v / h},
                        glm::vec2{s.uw / w, s.vh / h},
                        false
                    );
                }
                p.ui.flushImages(argb(0xFFFFFFFF), 1.0f, material);
            }
        }
        images.clear();
    }
    // Java's 200x20 button at 2 pixels a unit: caps of 3 units, the middle repeated
    void javaButton(Rect r, int row) {
        constexpr float cap = 3, mid = sprites::kButtonW - 2 * cap;
        float const     v = static_cast<float>(row), h = sprites::kButtonH;
        image({r.x, r.y, cap * 2, r.h}, 0, v, cap, h);
        for (float x = cap * 2; x < r.w - cap * 2;) {
            float const n = std::min(mid * 2, r.w - cap * 2 - x);
            image({r.x + x, r.y, n, r.h}, cap, v, n / 2, h);
            x += n;
        }
        image({r.x + r.w - cap * 2, r.y, cap * 2, r.h}, sprites::kButtonW - cap, v, cap, h);
    }

    void fill(Rect r, unsigned c) {
        if (r.w <= 0 || r.h <= 0) return;
        p.rect(r.x * k, r.y * k, r.w * k, r.h * k, c);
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
    void text(float x, float y, std::string const& s, unsigned c) {
        if (s.empty()) return;
        p.text(x * k, y * k + (m::font * k - 9.0f * ts) / 2, s, c, true, ts, 4000.0f);
    }
    float tw(std::string const& s) { return p.width(s, ts) / k; }

    std::vector<std::string> wrap(std::string const& s, float width) {
        static std::unordered_map<std::string, std::vector<std::string>> cache;
        static float                                                     cachedTs = 0;
        if (cachedTs != ts || cache.size() > 1024) {
            cache.clear();
            cachedTs  = ts;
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

// ---- widgets: the same look and behaviour as MiniHUD for LeviLamina
// (src/gui/Theme.cpp, Widgets.cpp; LGPL-3.0, the same author) ----
struct Hit {
    Rect                     r;
    std::function<void(int)> click; // button 1 / 2 / 3
    std::function<void(int)> wheel; // +1 / -1
    std::vector<std::string> tip;
};
std::vector<Hit> gHits;

float gMx = -1, gMy = -1; // mouse in pixels
bool  gHeld    = false;   // a mouse button is down
int   gCapture = -1;      // option waiting for keys (a dialog over the screen)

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

enum class Btn { Gray, Off };
unsigned btnText(Btn s) { return s == Btn::Off ? col::offText : col::btnText; }

// face over a darker lip, a light line along the top
void button3d(G& g, Rect r, Btn style, bool hot) {
    if (art::gAtlas.buttons) { // Java's own button
        g.javaButton(r, style != Btn::Gray ? sprites::kDisabledV : hot ? sprites::kHoverV : sprites::kButtonV);
        return;
    }
    // no Java installation: a beveled stone, dark while disabled, white frame on hover
    bool const dark = style != Btn::Gray;
    g.fill(r, hot && style != Btn::Off ? col::text : col::edge);
    Rect const in = inset(r, 2);
    g.fill(in, dark ? col::off : hot ? col::btnHov : col::btn);
    // the grain of the stone texture: fixed specks, lighter or darker
    for (int y = 0; y * 4 + 2 <= in.h; ++y) {
        for (int x = 0; x * 4 + 4 <= in.w; ++x) {
            unsigned const n = (static_cast<unsigned>(x) * 73856093u ^ static_cast<unsigned>(y) * 19349663u) >> 3;
            if (n % 7 < 2) g.fill({in.x + x * 4.0f, in.y + y * 4.0f, 4, 2}, n % 7 ? 0x12FFFFFF : 0x18000000);
        }
    }
    if (dark) return;
    g.fill({in.x, in.y, in.w, 2}, col::btnHi);
    g.fill({in.x, in.y, 2, in.h}, col::btnHi);
    g.fill({in.x, in.y + in.h - 4, in.w, 4}, col::btnSide);
}
// the face of a button3d (where its label goes)
Rect faceOf(Rect r) { return Rect{r.x + 2, r.y + 2, r.w - 4, r.h - 6}; }

void button(G& g, Rect r, std::string const& label, Btn style = Btn::Gray, unsigned fg = 0) {
    button3d(g, r, style, style != Btn::Off && hovered(r));
    Rect f = faceOf(r);
    auto s = fitEnd(g, label, f.w - 8);
    g.text(f.x + (f.w - g.tw(s)) / 2, f.y + 1 + (f.h - m::font) / 2, s, fg ? fg : btnText(style));
}
float buttonW(G& g, std::string const& label) { return g.tw(label) + (20); }

void searchIcon(G& g, float x, float y, unsigned c) {
    g.circle(x + 6, y + 6, 5, 1.8f, c);
    g.line(x + 9.5f, y + 9.5f, x + 14, y + 14, 2.2f, c);
}

void tooltip(G& g, float W, float H, std::vector<std::string> const& lines) {
    if (lines.empty()) return;
    std::vector<std::pair<std::string, bool>> out; // line, first paragraph
    for (size_t i = 0; i < lines.size(); ++i) {
        if (lines[i].empty()) out.emplace_back("", false);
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
    y = std::max(16.0f, gMy - h - 12);
    Rect r{std::round(x), std::round(y), w, h};
    g.fill({r.x + 2, r.y, r.w - 4, r.h}, 0xF0100010);
    g.fill({r.x, r.y + 2, r.w, r.h - 4}, 0xF0100010);
    g.fill({r.x + 2, r.y + 2, r.w - 4, 2}, 0xFF28005F);
    g.fill({r.x + 2, r.y + r.h - 4, r.w - 4, 2}, 0xFF1A0038);
    g.fill({r.x + 2, r.y + 4, 2, r.h - 8}, 0xFF220050);
    g.fill({r.x + r.w - 4, r.y + 4, 2, r.h - 8}, 0xFF220050);
    for (size_t i = 0; i < out.size(); ++i) g.text(r.x + 10, r.y + 8 + i * lineH, out[i].first, col::text);
}

std::string lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

// ---- tabs: one per mod, below it the parts of that mod ----
enum class Part { All, Generic, Toggles, Hotkeys };
struct ModTab {
    char const*       name;
    std::vector<Part> parts;
};
std::vector<ModTab> const& modTabs() {
    static std::vector<ModTab> const v{
        {"Item Scroller", {Part::All, Part::Generic, Part::Toggles, Part::Hotkeys}},
        {"TweakerMore", {Part::All, Part::Toggles, Part::Generic}},
        {"AmaTweaks", {Part::All, Part::Toggles, Part::Generic}},
    };
    return v;
}
std::string partName(Part p) {
    switch (p) {
    case Part::All:
        return lang::tr("itemscroller.gui.tab.all");
    case Part::Generic:
        return lang::tr("itemscroller.gui.tab.generic");
    case Part::Toggles:
        return lang::tr("itemscroller.gui.tab.toggles");
    default:
        return lang::tr("itemscroller.gui.tab.hotkeys");
    }
}

// One row: an option, with the hotkey that toggles it (-1: none).
struct RowDef {
    int  id     = -1;
    int  hotkey = -1;
    int  mod    = 0;
    Part part   = Part::Generic;
};
std::vector<RowDef> const& allRows() {
    static std::vector<RowDef> const rows = [] {
        std::vector<RowDef> v;
        auto const&         all   = options();
        auto                keyOf = [&](Option const& o) { // the hotkey that toggles the option
            for (int i = 0; i < static_cast<int>(all.size()); ++i) {
                auto const& h = all[static_cast<size_t>(i)];
                if (h.kind != Kind::Hotkey) continue;
                if (o.tab == Tab::AmaTweaks && h.tab == Tab::AmaHotkeys && std::string_view(h.name) == o.name) return i;
                if (o.tab == Tab::TweakerMore && h.tab == Tab::TweakerMore && std::string(o.name) + "Toggle" == h.name) return i;
            }
            return -1;
        };
        for (int i = 0; i < static_cast<int>(all.size()); ++i) {
            auto const& o = all[static_cast<size_t>(i)];
            RowDef      r{i};
            if (noEffect(static_cast<opt::Id>(i))) continue;
            switch (o.tab) {
            case Tab::Generic:
                break;
            case Tab::Toggles:
                r.part = Part::Toggles;
                break;
            case Tab::Hotkeys:
                r.part = Part::Hotkeys;
                break;
            case Tab::TweakerMore:
            case Tab::AmaTweaks: {
                if (o.kind == Kind::Hotkey) continue; // in the row of its toggle
                r.mod        = o.tab == Tab::TweakerMore ? 1 : 2;
                r.hotkey     = o.kind == Kind::Bool ? keyOf(o) : -1;
                bool feature = r.hotkey >= 0 || i == opt::villagerOfferUsesDisplay || i == opt::shulkerBoxItemContentHint;
                r.part       = feature ? Part::Toggles : Part::Generic;
                break;
            }
            case Tab::AmaHotkeys:
                continue;
            }
            v.push_back(r);
        }
        return v;
    }();
    return rows;
}

// ---- state ----
// Remembered between openings, like malilib's per-mod tab memory.
int                gMod = 0;
std::array<int, 3> gPart{1, 0, 0}; // index in ModTab::parts; Item Scroller opens on Generic
int                gScroll = 0;
std::string        gSearch;
bool               gSearchOpen = false; // Java's screen: the field is shown
std::vector<int>   gCaptureKeys;
std::set<int>      gCaptureHeld;
int                gDragSlider = -1;
Rect               gDragRect; // the slider being dragged
// the scroll bar
bool  gDragScroll = false;
float gDragOffset = 0;
Rect  gTrack;
float gThumbY = 0, gThumbH = 0;
bool  gModsOpen = false; // the list of mods
Rect  gModsBox;
int   gMaxScroll = 0;

std::string optLabel(Option const& o) { return lang::tr(std::string("itemscroller.config.name.") + o.name); }

std::string keyLabel(int vk) {
    if (vk == VK_LBUTTON) return lang::tr("itemscroller.key.mouse1");
    if (vk == VK_RBUTTON) return lang::tr("itemscroller.key.mouse2");
    if (vk == VK_MBUTTON) return lang::tr("itemscroller.key.mouse3");
    if (vk == VK_XBUTTON1) return lang::tr("itemscroller.key.mouse4");
    if (vk == VK_XBUTTON2) return lang::tr("itemscroller.key.mouse5");
    std::string n     = hotkey::keyName(vk);
    auto        right = [](char const* key) { return lang::tr("itemscroller.key.right", {key}); };
    if (n == "CONTROL" || n == "LEFT_CONTROL") return "Ctrl";
    if (n == "SHIFT" || n == "LEFT_SHIFT") return "Shift";
    if (n == "ALT" || n == "LEFT_ALT") return "Alt";
    if (n == "RIGHT_CONTROL") return right("Ctrl");
    if (n == "RIGHT_SHIFT") return right("Shift");
    if (n == "RIGHT_ALT") return right("Alt");
    if (n.size() <= 1) return n;
    std::string out; // "PAGE_UP" -> "Page Up"
    bool        start = true;
    for (char c : n) {
        if (c == '_') {
            out += ' ';
            start = true;
            continue;
        }
        out += start ? c : static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        start = false;
    }
    return out;
}
std::string prettyKeys(std::vector<int> const& keys) {
    std::string out;
    for (int vk : keys) {
        if (!out.empty()) out += "+";
        out += keyLabel(vk);
    }
    return out;
}

// ---- hotkeys ----
std::vector<hotkey::Combo> gCombos; // parsed once per frame
void refreshCombos() {
    auto const& all = options();
    gCombos.resize(all.size());
    for (size_t i = 0; i < all.size(); ++i) gCombos[i] = all[i].kind == Kind::Hotkey ? hotkey::parse(all[i].keys) : hotkey::Combo{};
}
// the other options with the same keys ("": none)
std::string conflictWith(int id) {
    auto const& all = options();
    std::string with;
    auto const& combo = gCombos[static_cast<size_t>(id)];
    if (combo.empty()) return with;
    for (size_t i = 0; i < all.size(); ++i) {
        if (static_cast<int>(i) == id || all[i].kind != Kind::Hotkey || !(gCombos[i] == combo)) continue;
        std::string name = all[i].name; // a toggle hotkey goes by the name of its option
        if (all[i].tab == Tab::TweakerMore && name.ends_with("Toggle")) name.resize(name.size() - 6);
        if (!with.empty()) with += " / ";
        with += lang::tr("itemscroller.config.name." + name);
    }
    return with;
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

// ---- text editing: one field has the focus at a time. Click to place the
// caret, Left / Right / Home / End, Backspace / Delete, Ctrl+A / C / X / V,
// Enter applies, Escape restores the value, right click clears. ----
constexpr int kNoField = -1, kSearchField = -2; // >= 0: an option
struct TextEdit {
    int         target = kNoField;
    std::string text;
    size_t      caret   = 0;     // byte offset, on a character boundary
    size_t      view    = 0;     // first shown byte
    bool        all     = false; // everything is selected
    bool        invalid = false;
};
TextEdit gEd;
// character boundaries (byte offset, x) of the field under the pointer
std::vector<std::pair<size_t, float>> gStops;

bool   isCont(char c) { return (static_cast<unsigned char>(c) & 0xC0) == 0x80; }
size_t prevChar(std::string const& s, size_t i) {
    if (i == 0) return 0;
    --i;
    while (i > 0 && isCont(s[i])) --i;
    return i;
}
size_t nextChar(std::string const& s, size_t i) {
    if (i >= s.size()) return s.size();
    ++i;
    while (i < s.size() && isCont(s[i])) ++i;
    return i;
}

std::string optionText(Option const& o) { return o.kind == Kind::Int ? std::to_string(o.i) : o.keys; }

// Applies the typed value; false when it is not a number.
bool commitEdit() {
    if (gEd.target < 0) return true;
    auto& o = options()[static_cast<size_t>(gEd.target)];
    if (o.kind == Kind::Int) {
        long long   v = 0;
        auto const* b = gEd.text.data();
        auto const* e = b + gEd.text.size();
        auto [p, err] = std::from_chars(b, e, v);
        if (err != std::errc{} || p != e) return false;
        o.i = static_cast<int>(std::clamp<long long>(v, o.min, o.max));
    } else {
        o.keys = gEd.text;
    }
    saveConfig();
    return true;
}
void blur() {
    commitEdit();
    gEd = {};
}
void edited() {
    gEd.invalid = false;
    if (gEd.target == kSearchField) {
        gSearch = gEd.text;
        gScroll = 0;
    }
}
void focusField(int target, std::string const& value) {
    if (gEd.target == target) return;
    blur();
    gEd.target = target;
    gEd.text   = value;
    gEd.caret  = value.size();
}
bool eraseSelection() {
    if (!gEd.all) return false;
    gEd.all = false;
    gEd.text.clear();
    gEd.caret = gEd.view = 0;
    return true;
}
void insertText(std::string const& s) {
    eraseSelection();
    if (gEd.text.size() + s.size() > 4096) return;
    gEd.text.insert(gEd.caret, s);
    gEd.caret += s.size();
}

std::string clipboardText() { // one line, UTF-8
    std::string out;
    if (!OpenClipboard(nullptr)) return out;
    if (HANDLE h = GetClipboardData(CF_UNICODETEXT)) {
        if (auto const* w = static_cast<wchar_t const*>(GlobalLock(h))) {
            int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
            if (n > 1) {
                out.resize(static_cast<size_t>(n));
                WideCharToMultiByte(CP_UTF8, 0, w, -1, out.data(), n, nullptr, nullptr);
                out.resize(static_cast<size_t>(n - 1));
            }
            GlobalUnlock(h);
        }
    }
    CloseClipboard();
    if (auto p = out.find_first_of("\r\n"); p != std::string::npos) out.erase(p);
    std::erase_if(out, [](char c) { return static_cast<unsigned char>(c) < 0x20; });
    return out;
}
void setClipboardText(std::string const& s) {
    auto w = wide(s);
    if (!OpenClipboard(nullptr)) return;
    EmptyClipboard();
    size_t bytes = (w.size() + 1) * sizeof(wchar_t);
    if (HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, bytes)) {
        bool set = false;
        if (void* p = GlobalLock(mem)) {
            std::memcpy(p, w.c_str(), bytes);
            GlobalUnlock(mem);
            set = SetClipboardData(CF_UNICODETEXT, mem) != nullptr;
        }
        if (!set) GlobalFree(mem);
    }
    CloseClipboard();
}

char toChar(int vk) {
    BYTE state[256]{};
    if (hotkey::keyHeld(VK_SHIFT)) state[VK_SHIFT] = 0x80;
    wchar_t buf[4]{};
    int     n = ToUnicode(static_cast<UINT>(vk), MapVirtualKeyW(static_cast<UINT>(vk), MAPVK_VK_TO_VSC), state, buf, 4, 0);
    if (n == 1 && buf[0] >= 0x20 && buf[0] < 0x7F) return static_cast<char>(buf[0]);
    return 0;
}

void fieldKey(int vk) {
    if (hotkey::keyHeld(VK_CONTROL) && vk != VK_ESCAPE && vk != VK_RETURN) {
        if (vk == 'A') {
            gEd.all = !gEd.text.empty();
        } else if ((vk == 'C' || vk == 'X') && gEd.all) {
            setClipboardText(gEd.text);
            if (vk == 'X') {
                eraseSelection();
                edited();
            }
        } else if (vk == 'V') {
            if (auto s = clipboardText(); !s.empty()) {
                insertText(s);
                edited();
            }
        }
        return; // nothing else is typed while Ctrl is held
    }
    switch (vk) {
    case VK_BACK:
        if (!eraseSelection() && gEd.caret > 0) {
            size_t p = prevChar(gEd.text, gEd.caret);
            gEd.text.erase(p, gEd.caret - p);
            gEd.caret = p;
        }
        edited();
        break;
    case VK_DELETE:
        if (!eraseSelection() && gEd.caret < gEd.text.size()) gEd.text.erase(gEd.caret, nextChar(gEd.text, gEd.caret) - gEd.caret);
        edited();
        break;
    case VK_LEFT:
        gEd.caret = gEd.all ? 0 : prevChar(gEd.text, gEd.caret);
        gEd.all   = false;
        break;
    case VK_RIGHT:
        gEd.caret = gEd.all ? gEd.text.size() : nextChar(gEd.text, gEd.caret);
        gEd.all   = false;
        break;
    case VK_HOME:
        gEd.caret = 0;
        gEd.all   = false;
        break;
    case VK_END:
        gEd.caret = gEd.text.size();
        gEd.all   = false;
        break;
    case VK_RETURN:
        gEd.invalid = !commitEdit();
        if (!gEd.invalid && gEd.target >= 0) { // shows the value as it was taken (in range)
            gEd.text  = optionText(options()[static_cast<size_t>(gEd.target)]);
            gEd.caret = std::min(gEd.caret, gEd.text.size());
        }
        break;
    case VK_ESCAPE:
        if (gEd.target == kSearchField) { // malilib closes the search
            gSearch.clear();
            gSearchOpen = false;
            gScroll     = 0;
        }
        gEd = {}; // the search text stays
        break;
    default:
        if (char c = toChar(vk)) {
            insertText(std::string(1, c));
            edited();
        }
        break;
    }
}

void textField(
    G&                       g,
    Rect                     r,
    int                      target,
    std::string const&       value
) {
    bool const focus = gEd.target == target;
    bool const hot   = hovered(r);
    g.fill(r, focus && gEd.invalid ? col::invalid : focus ? col::text : col::faint);
    g.fill(inset(r, 2), col::field);
    float const        inner = r.w - 16, tx = r.x + 8, ty = r.y + (r.h - m::font) / 2;
    std::string const& full = focus ? gEd.text : value;
    size_t             view = 0;
    std::string        shown;
    if (!full.empty() || focus) {
        if (focus) { // keep the caret in view
            gEd.view = std::min(gEd.view, gEd.caret);
            while (gEd.view < gEd.caret && g.tw(full.substr(gEd.view, gEd.caret - gEd.view)) > inner - 4) gEd.view = nextChar(full, gEd.view);
            view = gEd.view;
        }
        shown = full.substr(view);
        while (!shown.empty() && g.tw(shown) > inner) shown.erase(prevChar(shown, shown.size()));
        if (focus && gEd.all && !shown.empty()) g.fill({tx, ty - 2, g.tw(shown), m::font + 4}, col::selection);
        g.text(tx, ty, shown, col::text);
        if (focus && !gEd.all && (GetTickCount64() / 530) % 2 == 0) {
            g.fill({tx + g.tw(full.substr(view, gEd.caret - view)), ty - 1, 2, m::font + 2}, col::text);
        }
    }
    if (hot) {
        gStops.clear();
        for (size_t i = 0;; i = nextChar(shown, i)) {
            gStops.emplace_back(view + i, i == 0 ? 0.0f : g.tw(shown.substr(0, i)));
            if (i >= shown.size()) break;
        }
    }
    addHit(r, [target, value, tx](int b) {
        if (b != 1 && b != 2) return;
        focusField(target, value);
        gEd.all = false;
        if (b == 2) { // malilib: right click clears the field
            gEd.text.clear();
            gEd.caret = gEd.view = 0;
            edited();
            return;
        }
        float best = 1e9f; // the character boundary nearest to the click
        for (auto const& [i, x] : gStops) {
            if (float d = std::abs(x - (gMx - tx)); d < best) {
                best      = d;
                gEd.caret = std::min(i, gEd.text.size());
            }
        }
    });
}

// ---- search ----
std::string squash(std::string s) { // lower case, no spaces: "Auto Clean" == "autoclean"
    s = lower(std::move(s));
    std::erase(s, ' ');
    return s;
}
bool containsText(std::string const& hay, std::string const& needle) {
    auto n = squash(needle);
    return n.empty() || squash(hay).find(n) != std::string::npos;
}
bool rowModified(RowDef const& r) {
    auto const& all = options();
    return all[static_cast<size_t>(r.id)].isModified() || (r.hotkey >= 0 && all[static_cast<size_t>(r.hotkey)].isModified());
}
bool rowMatches(RowDef const& r) {
    if (gSearch.empty()) return true;
    auto const& o = options()[static_cast<size_t>(r.id)];
    return containsText(o.name, gSearch) || containsText(optLabel(o), gSearch) || (lower(gSearch) == "modified" && rowModified(r));
}
// the rows of the current tab that match the search
std::vector<RowDef> shownRows() {
    std::vector<RowDef> out;
    auto const          part = modTabs()[static_cast<size_t>(gMod)].parts[static_cast<size_t>(gPart[static_cast<size_t>(gMod)])];
    for (auto const& r : allRows()) {
        if (r.mod == gMod && (part == Part::All || r.part == part) && rowMatches(r)) out.push_back(r);
    }
    return out;
}

void setTab(int mod, int part) {
    blur();
    gMod                            = mod;
    gPart[static_cast<size_t>(mod)] = part;
    gScroll                         = 0;
    gSearch.clear(); // the search applies to the tab it was typed in
    gSearchOpen = false;
}

void closeScreen() {
    blur();
    endCapture(false);
    saveConfig();
    gConfigOpen = false;
    if (gOpenedInGame) suppress::configVisibility(false); // gives the mouse back to the game
    gOpenedInGame = false;
}

// ---- option rows ----
std::vector<std::string> optionTip(Option const& o) {
    std::vector<std::string> tip{optLabel(o) + "  (" + o.name + ")"};
    auto const               key = std::string("itemscroller.config.comment.") + o.name;
    for (auto const& l : splitLines(lang::has(key) ? lang::tr(key) : std::string(o.comment))) tip.push_back(l);
    return tip;
}
std::vector<std::string> hintTip(char const* key) { return splitLines(lang::tr(std::string("itemscroller.gui.label.") + key)); }

void setInt(int id, int v) {
    auto& o = options()[static_cast<size_t>(id)];
    v       = std::clamp(v, o.min, o.max);
    if (v == o.i) return;
    o.i = v;
    if (gEd.target == id) {
        gEd.text  = std::to_string(v);
        gEd.caret = gEd.text.size();
        gEd.all   = false;
    }
    saveConfig();
}

void setLanguage(std::string const& code) {
    option(opt::language).keys = code;
    lang::refresh(code);
    saveConfig();
}

void resetRow(RowDef const& def) {
    if (gEd.target == def.id) gEd = {};
    blur();
    options()[static_cast<size_t>(def.id)].reset();
    if (def.hotkey >= 0) options()[static_cast<size_t>(def.hotkey)].reset();
    lang::refresh(option(opt::language).keys);
    saveConfig();
}

// ---- Java's screen: the layout of malilib's GuiConfigsBase /
// WidgetConfigOption (maruohon, LGPL-3.0). Sizes are pixels = GUI units x 2. ----
std::set<int> gSliders; // the number options shown as a slider

// malilib's button text is white-gray, gray when disabled, light yellow hovered
unsigned labelColor(Rect r) { return hovered(r) ? 0xFFFFFFA0 : 0xFFE0E0E0; }

// "> KEYS <" while waiting for the keys, the keys in yellow
void keyButton(G& g, Rect r, int id) {
    auto const& combo = gCombos[static_cast<size_t>(id)];
    if (gCapture == id) {
        button(g, r, "");
        std::string const keys = !gCaptureKeys.empty() ? prettyKeys(gCaptureKeys) : combo.empty() ? "NONE" : prettyKeys(combo.keys);
        float const       a = g.tw("> "), b = g.tw(keys), c = g.tw(" <"), y = r.y + (r.h - m::font) / 2;
        float const       x = std::round(r.x + (r.w - a - b - c) / 2);
        g.text(x, y, "> ", col::text);
        g.text(x + a, y, keys, 0xFFFFFF55);
        g.text(x + a + b, y, " <", col::text);
        addHit(r, {});
        return;
    }
    auto const with = conflictWith(id);
    button(g, r, combo.empty() ? std::string("NONE") : prettyKeys(combo.keys), Btn::Gray, !with.empty() ? 0xFFFFAA00 : labelColor(r));
    auto tip = hintTip("hotkey_hint");
    if (!with.empty()) tip.push_back(lang::tr("itemscroller.gui.label.hotkey_conflict", {with}));
    addHit(r, [id](int b) {
        blur();
        if (b == 1) {
            gCapture = id;
            gCaptureKeys.clear();
            gCaptureHeld.clear();
        } else if (b == 2) {
            options()[static_cast<size_t>(id)].keys.clear();
            saveConfig();
        }
    }, tip);
}

// a dark track, a button as the knob, the value over both
void slider(G& g, Rect r, int id) {
    auto const& o = options()[static_cast<size_t>(id)];
    button3d(g, {r.x + 2, r.y, r.w - 6, r.h}, Btn::Off, false);
    float const t  = static_cast<float>(o.i - o.min) / std::max(1, o.max - o.min);
    float const kx = std::round(r.x + t * (r.w - m::knobW));
    button3d(g, {kx, r.y, m::knobW, r.h}, Btn::Gray, gDragSlider == id);
    std::string const v = std::to_string(o.i);
    g.text(r.x + (r.w - g.tw(v)) / 2, r.y + (r.h - m::font) / 2, v, 0xFFFFFFA0);
    addHit(r, [id, r](int b) {
        if (b != 1) return;
        blur();
        gDragSlider = id;
        gDragRect   = r;
    });
}

// the small button next to a number: text field <-> slider
void sliderToggle(G& g, Rect r, int id) {
    bool const slider = gSliders.count(id) != 0;
    if (art::gAtlas.icons) { // BTN_TXTFIELD (153, 16) / BTN_SLIDER (153, 0), 16x16, hovered one over
        g.image(r, hovered(r) ? 185.0f : 169.0f, slider ? 16.0f : 0.0f, 16, 16);
        addHit(r, [id](int b) {
            if (b != 1) return;
            blur();
            if (!gSliders.erase(id)) gSliders.insert(id);
        });
        return;
    }
    button(g, r, "");
    unsigned const c = labelColor(r);
    if (slider) { // back to the field: a framed cursor
        g.fill({r.x + 7, r.y + 9, 18, 2}, c);
        g.fill({r.x + 7, r.y + 21, 18, 2}, c);
        g.fill({r.x + 15, r.y + 9, 2, 14}, c);
    } else { // to the slider: a track with its knob
        g.fill({r.x + 5, r.y + 15, 22, 2}, c);
        g.fill({r.x + 9, r.y + 8, 6, 16}, c);
    }
    addHit(r, [id](int b) {
        if (b != 1) return;
        blur();
        if (!gSliders.erase(id)) gSliders.insert(id);
    });
}

void optionRow(G& g, float y, float ctlX, float valueW, RowDef const& def) {
    int const id = def.id;
    auto&     o  = options()[static_cast<size_t>(id)];
    float const top = y + 2;
    Rect const  ctl{ctlX, top, valueW, m::btnH};
    float const labelW = ctlX - 20 - 24;
    g.text(24, y + m::rowH / 2 - m::font / 2, fitEnd(g, optLabel(o), labelW), col::text);
    addHit({24, y + 8, labelW, 24}, {}, optionTip(o));

    auto valueButton = [&](Rect r, std::string const& label, std::function<void(int)> click) {
        button(g, r, label, Btn::Gray, labelColor(r));
        addHit(r, std::move(click));
    };
    auto boolButton = [&](Rect r) {
        button(g, r, o.b ? "true" : "false", Btn::Gray, o.b ? 0xFF00AA00 : 0xFFAA0000);
        addHit(r, [id](int b) {
            if (b != 1) return;
            blur();
            auto& op = options()[static_cast<size_t>(id)];
            op.b     = !op.b;
            saveConfig();
        });
    };

    switch (o.kind) {
    case Kind::Bool:
        if (def.hotkey >= 0) { // the toggle, then its key
            boolButton({ctlX, top, 120, m::btnH});
            keyButton(g, {ctlX + 124, top, valueW - 124, m::btnH}, def.hotkey);
        } else {
            boolButton(ctl);
        }
        break;
    case Kind::Int:
        if (gSliders.count(id)) {
            slider(g, {ctlX, top, valueW - 36, m::btnH}, id);
        } else {
            textField(g, {ctlX, top + 2, valueW - 44, 34}, id, std::to_string(o.i));
        }
        sliderToggle(g, {ctlX + valueW - 32, top + 4, 32, 32}, id);
        break;
    case Kind::List:
        textField(g, {ctlX, top + 2, valueW - 8, 34}, id, o.keys);
        break;
    case Kind::Hotkey:
        keyButton(g, ctl, id);
        break;
    case Kind::Language: {
        auto const& list = lang::languages();
        int         cur  = 0;
        for (size_t i = 0; i < list.size(); ++i) {
            if (lower(o.keys) == lower(list[i].code)) cur = static_cast<int>(i);
        }
        char const* name = list[static_cast<size_t>(cur)].name;
        valueButton(ctl, *name ? name : lang::tr("itemscroller.gui.label.language_auto"), [cur](int b) {
            blur();
            if (b != 1 && b != 2) return;
            int const n = static_cast<int>(lang::languages().size());
            setLanguage(lang::languages()[static_cast<size_t>((cur + (b == 2 ? n - 1 : 1)) % n)].code);
        });
        break;
    }
    }

    std::string reset = lang::tr("itemscroller.gui.button.reset"); // "RESET" in malilib's English
    for (char& c : reset) {
        if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
    }
    Rect const rb{ctlX + valueW + 4, top, buttonW(g, reset), m::btnH};
    bool const mod = rowModified(def);
    button(g, rb, reset, mod ? Btn::Gray : Btn::Off, mod ? labelColor(rb) : 0xFFA0A0A0);
    addHit(rb, [def, mod](int b) {
        if (b == 1 && mod) resetRow(def);
    });
}

// The open list of mods, over everything else and with all clicks to itself.
void drawMods(G& g, float W, float H) {
    std::vector<std::string> names;
    for (auto const& mod : modTabs()) names.emplace_back(mod.name);
    if (harness_link::hasMiniHud()) names.emplace_back("MiniHUD");
    gHits.clear();
    addHit({0, 0, W, H}, [](int) { gModsOpen = false; });
    float const top = gModsBox.y + gModsBox.h, rowH = gModsBox.h;
    Rect const  box{gModsBox.x, top, gModsBox.w, names.size() * rowH + 4};
    g.fill(box, 0xFFE0E0E0);
    g.fill(inset(box, 2), 0xFF101010);
    for (size_t i = 0; i < names.size(); ++i) {
        Rect const row{box.x + 2, top + 2 + i * rowH, box.w - 4, rowH};
        g.fill(row, hovered(row) ? 0x60FFFFFF : i % 2 ? 0x20FFFFFF : 0x30FFFFFF);
        g.text(row.x + 6, row.y + (rowH - m::font) / 2, names[i], 0xFFE0E0E0);
        addHit(row, [i](int b) {
            if (b != 1) return;
            gModsOpen = false;
            if (i < modTabs().size()) {
                setTab(static_cast<int>(i), gPart[i]);
                return;
            }
            closeScreen();
            harness_link::pressMiniHud();
        });
    }
}

void drawWindow(G& g, float W, float H) {
    art::init();
    g.fill({0, 0, W, H}, gOpenedInGame ? col::dim : 0xFF000000); // black without a world, as malilib
    g.text(40, 18, lang::tr("itemscroller.gui.title.config", {modTabs()[static_cast<size_t>(gMod)].name, ITEM_SCROLLER_VERSION}), col::text);

    float x = 20, y = 52;
    auto  tab = [&](std::string const& name, bool selected, int mod, int part) {
        float const bw = buttonW(g, name);
        Rect const  b{x, y, bw, m::btnH};
        button(g, b, name, selected ? Btn::Off : Btn::Gray, selected ? 0xFFA0A0A0 : labelColor(b));
        addHit(b, [mod, part](int btn) {
            if (btn == 1) setTab(mod, part);
        });
        x += bw + 4;
    };
    // malilib's list of the mods with such a screen
    gModsBox = {W - 310, 8, 260, 36};
    g.fill({gModsBox.x + 2, gModsBox.y, gModsBox.w - 4, gModsBox.h - 2}, 0xFFC0C0C0);
    g.fill({gModsBox.x + 4, gModsBox.y + 2, gModsBox.w - 8, gModsBox.h - 6}, 0xFF101010);
    g.text(gModsBox.x + 8, gModsBox.y + (gModsBox.h - m::font) / 2, modTabs()[static_cast<size_t>(gMod)].name, 0xFFE0E0E0);
    if (!gModsOpen) {
        if (art::gAtlas.icons) g.image({gModsBox.x + gModsBox.w - 32, gModsBox.y + 4, 30, 30}, 108, 15, 15, 15); // malilib's ARROW_DOWN
        else for (int i = 0; i < 5; ++i) g.fill({gModsBox.x + gModsBox.w - 28 + i * 2.0f, gModsBox.y + 12 + i * 2.0f, 18 - i * 4.0f, 2}, 0xFFE0E0E0);
    }
    addHit(gModsBox, [](int b) {
        if (b != 1) return;
        blur();
        gModsOpen = true;
    });
    auto const& parts = modTabs()[static_cast<size_t>(gMod)].parts;
    for (int i = 0; i < static_cast<int>(parts.size()); ++i) {
        tab(partName(parts[static_cast<size_t>(i)]), i == gPart[static_cast<size_t>(gMod)], gMod, i);
    }
    y += m::btnH; // malilib's list starts here, at 100 px with one row of tabs

    // search: the magnifier opens and closes the field; typing opens it too
    if (gEd.target == kSearchField || !gSearch.empty()) gSearchOpen = true;
    Rect const icon{28, y + 10, 24, 24};
    if (art::gAtlas.icons) g.image(icon, 201, 0, 12, 12); // malilib's SEARCH
    else searchIcon(g, icon.x + 4, icon.y + 4, col::sub);
    if (hovered(icon)) { // malilib frames a hovered icon
        g.fill(icon, 0x20C0C0C0);
        g.fill({icon.x, icon.y, icon.w, 2}, col::text);
        g.fill({icon.x, icon.y + icon.h - 2, icon.w, 2}, col::text);
        g.fill({icon.x, icon.y, 2, icon.h}, col::text);
        g.fill({icon.x + icon.w - 2, icon.y, 2, icon.h}, col::text);
    }
    addHit(icon, [](int b) {
        if (b != 1) return;
        if (gSearchOpen) {
            gSearchOpen = false;
            gEd         = {};
            gSearch.clear();
            gScroll = 0;
        } else {
            gSearchOpen = true;
            focusField(kSearchField, gSearch);
        }
    });
    if (gSearchOpen) textField(g, {60, y + 8, W - 106, 28}, kSearchField, gSearch);
    y += 42;

    auto const  rows    = shownRows();
    int const   count   = static_cast<int>(rows.size());
    int const   visible = std::max(1, static_cast<int>((H - y - 60) / m::rowH));
    float const barH    = std::max(40.0f, H - y - 68);
    gMaxScroll          = std::max(0, count - visible);
    gScroll             = std::clamp(gScroll, 0, gMaxScroll);
    gTrack              = {W - 38, y, 16, barH};
    float const slide   = barH - 4;
    gThumbH             = std::min(1.0f, slide / std::max(1.0f, count * m::rowH)) * slide;
    if (gDragScroll && gMaxScroll > 0) {
        float t = std::clamp((gMy - gDragOffset - gTrack.y - 2) / std::max(1.0f, slide - gThumbH), 0.0f, 1.0f);
        gScroll = static_cast<int>(std::lround(t * gMaxScroll));
    }
    gThumbY = gTrack.y + 2 + (gMaxScroll > 0 ? (slide - gThumbH) * gScroll / gMaxScroll : 0.0f);
    g.fill(gTrack, 0x44FFFFFF);
    g.fill({gTrack.x + 2, std::round(gThumbY), 12, std::round(gThumbH)}, col::text);
    if (count == 0) {
        g.text(24, y + 8, lang::tr("itemscroller.gui.label.no_matches"), col::sub);
        return;
    }

    // Item Scroller's widths: 140 units, 204 where keys are shown
    float labelW = 0;
    bool  keys   = false;
    for (auto const& r : rows) {
        auto const& o  = options()[static_cast<size_t>(r.id)];
        labelW         = std::max(labelW, std::ceil(g.tw(optLabel(o))));
        keys           = keys || r.hotkey >= 0 || o.kind == Kind::Hotkey;
    }
    // where the names need the room, the key button gives way first
    float const valueW = keys ? std::clamp(std::floor(W - labelW - 44 - 170), 300.0f, 408.0f) : 280.0f;
    float const ctlX   = std::ceil(std::min(24 + labelW + 20, std::max(240.0f, W - valueW - 170)));
    for (int i = 0; i < visible && gScroll + i < count; ++i) {
        optionRow(g, y + i * m::rowH, ctlX, valueW, rows[static_cast<size_t>(gScroll + i)]);
    }
}

void handleKey(int vk) {
    if (gCapture >= 0) {
        if (vk == VK_ESCAPE) {
            if (gCaptureKeys.empty()) {
                options()[static_cast<size_t>(gCapture)].keys.clear();
                saveConfig();
            }
            endCapture(false);
        } else {
            captureDown(vk);
        }
        return;
    }
    if (gModsOpen) {
        if (vk == VK_ESCAPE) gModsOpen = false;
        return;
    }
    if (gEd.target != kNoField) {
        fieldKey(vk);
        return;
    }
    if (vk == VK_ESCAPE) {
        closeScreen();
        return;
    }
    if (vk == VK_TAB) { // the next tab (Shift: the previous one), on into the next mod
        int const dir  = hotkey::keyHeld(VK_SHIFT) ? -1 : 1;
        int const mods = static_cast<int>(modTabs().size());
        int       mod = gMod, part = gPart[static_cast<size_t>(gMod)] + dir;
        if (part < 0 || part >= static_cast<int>(modTabs()[static_cast<size_t>(mod)].parts.size())) {
            mod  = (mod + dir + mods) % mods;
            part = dir > 0 ? 0 : static_cast<int>(modTabs()[static_cast<size_t>(mod)].parts.size()) - 1;
        }
        setTab(mod, part);
        return;
    }
    if (char c = toChar(vk); c && c != ' ' && !hotkey::keyHeld(VK_CONTROL)) { // typing anywhere searches
        focusField(kSearchField, gSearch);
        insertText(std::string(1, c));
        edited();
    }
}

void mouseDown(int button) {
    if (gCapture >= 0) {
        captureDown(button == 1 ? VK_LBUTTON : button == 2 ? VK_RBUTTON : VK_MBUTTON);
        return;
    }
    gHeld = true;
    if (!gModsOpen && button == 1 && gTrack.contains(gMx, gMy)) {
        // on the thumb: keep the grab point; elsewhere: center the thumb there
        gDragOffset = gMy >= gThumbY && gMy < gThumbY + gThumbH ? gMy - gThumbY : gThumbH / 2;
        gDragScroll = true;
        return;
    }
    for (auto it = gHits.rbegin(); it != gHits.rend(); ++it) {
        if (it->r.contains(gMx, gMy) && it->click) {
            auto fn = it->click;
            fn(button);
            return;
        }
    }
    blur();
}

void mouseWheel(int dir) {
    if (gCapture >= 0 || gModsOpen) return;
    for (auto it = gHits.rbegin(); it != gHits.rend(); ++it) {
        if (it->r.contains(gMx, gMy) && it->wheel) {
            auto fn = it->wheel;
            fn(dir);
            return;
        }
    }
    gScroll = std::clamp(gScroll - (3) * dir, 0, gMaxScroll);
}

void drawConfig(Painter& p, float W, float H, float mx, float my) {
    float       k = gPx;
    G           g{p, k, 2.0f * k}; // a font pixel is a GUI pixel
    float const w = W / k, h = H / k;
    gMx           = mx < 0 ? -1 : mx / k;
    gMy           = my < 0 ? -1 : my / k;

    // the slider being dragged follows the pointer
    if (gDragSlider >= 0) {
        auto const& o = options()[static_cast<size_t>(gDragSlider)];
        float       t = std::clamp((gMx - gDragRect.x - m::knobW / 2) / std::max(1.0f, gDragRect.w - m::knobW), 0.0f, 1.0f);
        setInt(gDragSlider, o.min + static_cast<int>(std::lround(t * (o.max - o.min))));
    }

    gHits.clear();
    refreshCombos();
    drawWindow(g, w, h);
    g.flushLayer();
    if (gModsOpen) {
        drawMods(g, w, h);
        g.flushLayer();
    }
    if (!gHeld) { // the tooltip of the top-most hovered element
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
            mouseDown(e.a);
            break;
        case InEvent::Up:
            gHeld       = false;
            gDragSlider = -1;
            gDragScroll = false;
            if (gCapture >= 0) captureUp(e.a == 1 ? VK_LBUTTON : e.a == 2 ? VK_RBUTTON : VK_MBUTTON);
            break;
        case InEvent::Wheel:
            mouseWheel(e.a);
            break;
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
    // Java's automatic GUI scale: the largest that leaves 320 x 240
    float const scale = std::max(1.0f, std::floor(std::min(rc.right / 320.0f, rc.bottom / 240.0f)));
    gPx               = std::clamp(size.x / rc.right * scale / 2.0f, 0.05f, 4.0f);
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

    // the smooth font of the game's own menus; the pixel font until it is loaded
    FontHandle fontHandle = client->getFontHandle();
    auto       fontPtr    = fontHandle.mDefaultFont.get();
    if (auto* fonts = fontHandle.mFontRepository.get().get()) {
        auto const  id  = fonts->mSmoothFontLatinFontId;
        auto const& all = fonts->mLoadedFonts.get();
        if (id < all.size()) fontPtr = all[id].get().get();
    }
    gSmooth = fontPtr != fontHandle.mDefaultFont.get();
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
        // The title screen too: there the pointer is the game's already.
        bool const onTitle = client->getLocalPlayer() == nullptr && top == "start_screen";
        if (active != nullptr || !(onTitle || top.starts_with("hud_screen"))) return;
        gConfigOpen   = true;
        gCapture      = -1;
        gEd           = {};
        gDragSlider   = -1;
        gDragScroll   = false;
        gHeld         = false;
        gSearch.clear();
        gSearchOpen   = false;
        gModsOpen     = false;
        gOpenedInGame = !onTitle;
        gConfigCloseRequest = false;
        if (gOpenedInGame) suppress::configVisibility(true); // releases the mouse and shows the arrow
        std::lock_guard lock(gInMutex);
        gIn.clear();
    }
    if (gConfigOpen) {
        std::string const top     = client->getTopScreenName();
        bool const        wentOn  = !gOpenedInGame && top != "start_screen"; // from the title screen to another one
        if (gConfigCloseRequest.exchange(false) || wentOn) {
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
        drawConfig(p, size.x, size.y, px, py);
        p.flushRects();
        p.flushText();
        return;
    }

    // ---- TweakerMore containerProcessorHint ----
    if (isTop && !active && on(opt::modMainToggle) && on(opt::containerProcessorHint)) {
        std::vector<std::string> lines;
        for (auto id : {opt::autoCleanContainer, opt::autoFillContainer, opt::autoPutBackExistedItem}) {
            if (on(id)) lines.push_back("\xC2\xA7" "7" + lang::tr(std::string("itemscroller.config.name.") + option(id).name));
        }
        std::string top;
        try {
            top = client->getTopScreenName();
        } catch (...) {}
        if (!lines.empty() && top.starts_with("hud_screen")) {
            lines.insert(lines.begin(), lang::tr("itemscroller.message.container_processors"));
            float y = 2;
            for (auto const& line : lines) {
                float w = p.width(line, 1.0f);
                p.rect(size.x - w - 6, y - 1, w + 4, 11, 0x80000000);
                p.text(size.x - w - 4, y, line, 0xFFFFFFFF, true);
                y += 11;
            }
            p.flushRects();
            p.flushText();
        }
        if (!lines.empty()) return;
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
        p.text(10, 10, lang::tr("itemscroller.gui.label.buffered_clicks", {std::to_string(queuedClicks)}), 0xFFD0D0D0, false);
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
