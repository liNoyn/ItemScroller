// TweakerMore shulkerBoxItemContentHint (ShulkerBoxItemContentHintCommon /
// ShulkerBoxItemContentHintRenderer), ported to Bedrock.
//
// Java draws the hint right after ItemRenderer.renderGuiItem. Here every slot
// item goes through InventoryItemRenderer::_render, which hands the item to an
// IInventoryItemRendererRenderContext: that context is wrapped, the position the
// game uses for the box is recorded, and the content item is drawn through the
// same context, smaller, at the lower-left corner. The text and the fill bar are
// plain UI drawing and follow when the screen has been drawn.

#include "ShulkerHint.h"

#include "Config.h"
#include "Inv.h"
#include "Overlay.h" // UIRenderEvent.h (no include guard of its own)
#include "Scroller.h"
#include "Suppress.h"
#include "mod/ItemScrollerMod.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include "ll/api/event/EventBus.h"
#include "ll/api/event/ListenerBase.h"
#include "ll/api/memory/Hook.h"
#include "ll/api/service/TargetedBedrock.h"

#include "mc/client/game/ClientInstance.h"
#include "mc/client/gui/screens/controllers/ContainerScreenController.h"
#include "mc/client/player/LocalPlayer.h"
#include "mc/deps/json/Value.h"
#include "mc/world/actor/player/Inventory.h"
#include "mc/world/containers/managers/controllers/ContainerManagerController.h"
#include "mc/client/gui/CaretMeasureData.h"
#include "mc/client/gui/Font.h"
#include "mc/client/gui/FontHandle.h"
#include "mc/client/gui/TextAlignment.h"
#include "mc/client/gui/TextMeasureData.h"
#include "mc/client/gui/controls/UIControl.h"
#include "mc/client/gui/controls/UIPropertyBag.h"
#include "mc/client/gui/controls/renderers/HoverTextRenderer.h"
#include "mc/client/gui/controls/renderers/IInventoryItemRendererRenderContext.h"
#include "mc/client/gui/controls/renderers/InventoryItemRenderOwnerData.h"
#include "mc/client/gui/controls/renderers/InventoryItemRenderer.h"
#include "mc/client/gui/screens/ScreenView.h"
#include "mc/client/renderer/actor/ItemRenderChunkType.h"
#include "mc/client/renderer/screen/MinecraftUIRenderContext.h"
#include "mc/deps/core/math/Color.h"
#include "mc/deps/core/string/HashedString.h"
#include "mc/deps/nbt/CompoundTag.h"
#include "mc/deps/nbt/ListTag.h"
#include "mc/deps/nbt/Tag.h"
#include "mc/world/item/ItemStack.h"

namespace item_scroller::shulker_hint {

namespace {

constexpr float kSlot = 16.0f; // SLOT_WIDTH

long long nowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

// ShulkerBoxItemContentHintCommon.Info
struct Info {
    bool                       enabled = false;
    bool                       allItemSame = true;
    bool                       allItemSameIgnoreNbt = true;
    std::unique_ptr<ItemStack> stack;
    double                     fillRatio = -1;
};

bool isShulkerBox(ItemStack const& item) {
    if (item.isNull() || item.mCount == 0) return false;
    return item.getTypeName().find("shulker_box") != std::string::npos;
}

CompoundTag const* compoundOf(UniqueTagPtr const& p) {
    return p.hold(Tag::Type::Compound) ? static_cast<CompoundTag const*>(p.get()) : nullptr;
}

bool sameTag(CompoundTag const& a, CompoundTag const& b) {
    Tag const* ta = a.get("tag");
    Tag const* tb = b.get("tag");
    if (!ta || !tb) return !ta && !tb;
    return ta->equals(*tb);
}

// computeCustomNameOverride: a box renamed to an item id shows that item
std::unique_ptr<ItemStack> customNameOverride(ItemStack const& box) {
    std::string name;
    try {
        name = box.getCustomName();
    } catch (...) {}
    if (name.empty() || name.find(' ') != std::string::npos) return nullptr;
    if (name.find(':') == std::string::npos) name = "minecraft:" + name;
    auto stack = inv::fromSnbt("{Name:\"" + name + "\",Count:1b,Damage:0s}");
    return stack && !stack->isNull() ? std::move(stack) : nullptr;
}

std::shared_ptr<Info> prepare(ItemStack const& box) {
    auto info = std::make_shared<Info>();
    auto const* user = box.mUserData.get();
    if (!user) return info;
    Tag const* itemsTag = user->get("Items");
    if (!itemsTag || itemsTag->getId() != Tag::Type::List) return info;
    auto const& items = *static_cast<ListTag const*>(itemsTag);

    std::unique_ptr<ItemStack> override;
    if (on(opt::shulkerBoxItemContentHintCustomNamesOverrideItem)) override = customNameOverride(box);

    CompoundTag const*         stdTag = nullptr;
    std::unique_ptr<ItemStack> std;
    double                     sum = 0;
    for (auto const& e : items) {
        auto const* tag = compoundOf(e);
        if (!tag) continue;
        ItemStack stack;
        try {
            stack = ItemStack::fromTag(*tag);
        } catch (...) {
            continue;
        }
        if (stack.isNull() || stack.mCount == 0) continue;
        int max = std::max<int>(1, stack.getMaxStackSize());
        sum += static_cast<double>(stack.mCount) / max;
        if (override && !inv::matches(stack, inv::keyOf(*override))) continue; // stackFilter
        if (!std) {
            std    = std::make_unique<ItemStack>(stack);
            stdTag = tag;
            continue;
        }
        bool itemEqual       = inv::matches(stack, inv::keyOf(*std));
        bool itemAndNbtEqual = itemEqual && sameTag(*tag, *stdTag);
        if (!itemAndNbtEqual) info->allItemSame = false;
        if (!itemEqual) info->allItemSameIgnoreNbt = false;
    }
    if (!std) return info;
    info->stack   = std::move(std);
    // a stack made now counts as just picked up and bounces (getPickupPopPercentage)
    info->stack->mShowPickUp = false;
    info->stack->mPickupTime = std::chrono::steady_clock::now() - std::chrono::hours(1);
    info->enabled = true;
    double ratio  = sum / 27.0; // getInventorySlotAmount of a shulker box
    if (ratio >= 0 && ratio <= 1) info->fillRatio = ratio;
    return info;
}

// The box contents only change with a new user data tag; this cache is still
// dropped twice a second so a reused address never shows old contents for long.
// What a box holds is kept by the contents themselves, so that then only their
// hash is taken again instead of making every item inside anew.
std::unordered_map<unsigned long long, std::shared_ptr<Info>> gByContents;
std::unordered_map<CompoundTag const*, std::shared_ptr<Info>> gCache;
long long                                                      gCacheAt = 0;

std::shared_ptr<Info> infoFor(ItemStack const& box) {
    auto now = nowMs();
    if (now - gCacheAt > 500) {
        gCache.clear();
        gCacheAt = now;
    }
    auto const* key = box.mUserData.get();
    if (!key) return nullptr;
    if (auto it = gCache.find(key); it != gCache.end()) return it->second;
    auto contents = key->hash() * 2 + (on(opt::shulkerBoxItemContentHintCustomNamesOverrideItem) ? 1 : 0);
    auto it       = gByContents.find(contents);
    if (it == gByContents.end()) {
        if (gByContents.size() >= 1024) gByContents.clear();
        inv::RegistryScope registry;
        it = gByContents.emplace(contents, prepare(box)).first;
    }
    auto info = it->second;
    gCache.emplace(key, info);
    return info;
}

// ---- the game's render calls for one slot ----

struct Placement {
    ItemRenderChunkType chunk{};
    float               x = 0, y = 0, light = 1, alpha = 1, scale = 1;
    int                 zOrder = 0;
};

class RecordingContext final : public IInventoryItemRendererRenderContext {
public:
    explicit RecordingContext(IInventoryItemRendererRenderContext& inner) : mInner(inner) {}

    void setHUDOpacity(float opacity) override { mInner.setHUDOpacity(opacity); }

    void renderGuiItemInChunk(
        ItemRenderChunkType                            chunk,
        ItemStack const&                               item,
        float                                          x,
        float                                          y,
        float                                          light,
        float                                          alpha,
        float                                          scale,
        int                                            frame,
        bool                                           allowAnimation,
        int                                            zOrder,
        std::optional<TextureUVCoordinateSet> const& uv
    ) override {
        mInner.renderGuiItemInChunk(chunk, item, x, y, light, alpha, scale, frame, allowAnimation, zOrder, uv);
        mPlaced = Placement{chunk, x, y, light, alpha, scale, zOrder};
    }

    std::optional<Placement> mPlaced;

private:
    IInventoryItemRendererRenderContext& mInner;
};

struct Mark {
    float                 x, y, scale;
    std::shared_ptr<Info> info; // keeps the content stack alive until drawn
    bool                  mini;
    bool                  bar;
    std::string           text; // "", "*" or "..."
    bool                  textOnRight;
};
// Marks belong to the screen whose render drew the slot: a screen redrawn
// without its slots keeps showing the marks of its last drawn slots.
struct ViewMarks {
    std::vector<Mark> pending, shown;
    int               calls = 0; // slot renders since the screen started drawing
    size_t            drawn = 0; // pending marks already drawn this frame (before a tooltip)
};
std::mutex                                        gMarksMutex;
std::unordered_map<ScreenView const*, ViewMarks> gByView;
ScreenView const*                                 gView        = nullptr; // the screen being drawn
int                                               gOrphanCalls = 0;


// The control being drawn (InventoryItemRenderer::render passes it on to _render).
thread_local UIControl* gOwner = nullptr;
std::string             gLastCollection;
int                     gLastIndex = -1;

bool isPlayerCollection(std::string const& n) {
    return n == "hotbar_items" || n == "inventory_items" || n == "combined_hotbar_and_inventory_items";
}

ItemStack const* stackIn(std::string const& collection, int index) {
    try {
        if (auto* screen = scroller::activeScreen()) {
            if (auto mgr = screen->mContainerManagerController) {
                if (auto const* s = inv::stackAt(*mgr, {collection, index})) return static_cast<ItemStack const*>(s);
                if (!isPlayerCollection(collection)) return nullptr;
            }
        }
        if (isPlayerCollection(collection)) {
            auto  client = ll::service::getClientInstance();
            auto* player = client ? client->getLocalPlayer() : nullptr;
            if (player && index >= 0 && index < player->getInventory().getContainerSize()) {
                auto const& s = player->getInventory().getItem(index);
                return s.isNull() ? nullptr : &s;
            }
        }
    } catch (...) {}
    return nullptr;
}

// The slot of a grid cell: UIControl::findCollectionIndex walks up to the grid
// item of the named collection; every collection of the screen is tried and the
// stack must be the item that is drawn.
ItemStack const* realStack(UIControl* control, ItemStack const& shown) {
    if (!control) return nullptr;
    // the collections the cell really belongs to (findCollectionIndex answers 0
    // for any other name, which cannot be told apart from slot 0)
    std::vector<std::pair<std::string, int>> pairs;
    try {
        control->findAllCollectionIndices([&](std::string const& name, int index) { pairs.emplace_back(name, index); });
    } catch (...) {}
    std::string      type = shown.getTypeName();
    static int       logged = 0;
    std::string      tried;
    ItemStack const* found = nullptr;
    for (auto const& [name, reported] : pairs) {
        // the names are right; the index passed to the callback is not usable here
        (void)reported;
        int index = -1;
        try {
            index = control->findCollectionIndex(name);
        } catch (...) {}
        if (index < 0) continue;
        auto const* stack = stackIn(name, index);
        bool        same  = stack && stack->getTypeName() == type;
        if (logged < 12) tried += name + "=" + std::to_string(index) + (same ? "(box) " : " ");
        if (same && !found) {
            found           = stack;
            gLastCollection = name;
            gLastIndex      = index;
        }
    }
    if (logged < 12 && !found && scroller::activeScreen()) {
        ++logged;
        ItemScrollerMod::getInstance().getSelf().getLogger().info(
            "shulkerBoxItemContentHint: slot candidates {}-> {}[{}]",
            tried,
            found ? gLastCollection : std::string("none"),
            found ? gLastIndex : -1
        );
    }
    return found;
}

LL_TYPE_INSTANCE_HOOK(
    SlotOwnerHook,
    ll::memory::HookPriority::Normal,
    InventoryItemRenderer,
    &InventoryItemRenderer::$render,
    void,
    MinecraftUIRenderContext& renderContext,
    IClientInstance&          client,
    UIControl&                owner,
    int                       pass
) {
    UIControl* previous = gOwner;
    gOwner              = &owner;
    origin(renderContext, client, owner, pass);
    gOwner = previous;
}

LL_TYPE_INSTANCE_HOOK(
    SlotItemRenderHook,
    ll::memory::HookPriority::Normal,
    InventoryItemRenderer,
    &InventoryItemRenderer::_render,
    void,
    IInventoryItemRendererRenderContext& ctx,
    InventoryItemRenderOwnerData const&  owner,
    int                                  pass
) {
    if (!on(opt::modMainToggle) || !on(opt::shulkerBoxItemContentHint)) return origin(ctx, owner, pass);
    RecordingContext recording(ctx);
    origin(recording, owner, pass);
    try {
        {
            std::lock_guard lock(gMarksMutex);
            if (gView) ++gByView[gView].calls;
            else ++gOrphanCalls;
        }
        // the renderer keeps the item without its user data: read the slot's own stack
        if (!isShulkerBox(mItemInstance)) return;
        ItemStack const* real = realStack(gOwner, mItemInstance);
        if (!real) return;
        auto info = infoFor(*real);
        if (!info || !info->enabled) return;
        bool wantMini = (info->allItemSame || info->allItemSameIgnoreNbt) && info->stack;
        // The slot's textures were picked for the box before this call: content of
        // another render type (an item in a block's slot) comes out as a white
        // square there, so it is drawn with the overlay icons instead.
        bool sameType = wantMini && InventoryItemRenderer::getRenderTypeFromItem(*info->stack) == mItemRenderType;
        if (recording.mPlaced) {
            auto const& box = *recording.mPlaced;
            // the hint is drawn over the screen once it has been drawn
            bool mixed = !info->allItemSameIgnoreNbt && !info->allItemSame;
            Mark m{box.x, box.y, box.scale, info, false, false, "", false}; // the icon itself is drawn below
            m.mini = wantMini && !sameType;
            m.bar = (!mixed || on(opt::shulkerBoxItemContentHintShowBarOnMixed)) && 0 < info->fillRatio && info->fillRatio < 1;
            if (!info->allItemSame) {
                m.text        = info->allItemSameIgnoreNbt ? "*" : "...";
                m.textOnRight = info->allItemSameIgnoreNbt && num(opt::shulkerBoxItemContentHintScale) <= 75;
            }
            std::lock_guard lock(gMarksMutex);
            if (gView) gByView[gView].pending.push_back(std::move(m));
        }
        // renderMiniItem: the game draws the content in this slot once more, smaller,
        // at the lower-left corner: the renderer's item and the owner's placement are
        // swapped for that call and put back afterwards.
        if (wantMini && sameType) {
            auto& o      = const_cast<InventoryItemRenderOwnerData&>(owner);
            float k      = num(opt::shulkerBoxItemContentHintScale) / 100.0f;
            float oldX   = o.mScreenAlignedX, oldY = o.mScreenAlignedY, oldScale = o.mScale;
            int   oldZ   = o.mZOrder;
            ItemStack oldItem  = mItemInstance;
            auto      oldType  = mItemRenderType;
            int       oldId    = mItemId, oldAux = mAuxVal;
            bool      oldGlint = mIsEnchanted;
            bool      oldShow  = mIsShowPickup;
            auto      oldPick  = mPickupTime.get();
            auto      oldCache = mCachedProperties.get();
            WeakPtr<Item> oldPtr = mItem.get();
            ItemStack const& c = *info->stack;
            try {
                o.mScreenAlignedY = oldY + kSlot * oldScale * (1 - k);
                o.mScale          = oldScale * k;
                o.mZOrder         = oldZ; // the box's own layer: tooltips stay on top
                mItemInstance     = c;
                mItemRenderType   = InventoryItemRenderer::getRenderTypeFromItem(c);
                mItemId           = c.getId();
                mAuxVal           = c.getAuxValue();
                mIsEnchanted      = false;
                mIsShowPickup     = false; // no pickup bounce for the hint
                // long ago, so no bounce is in progress whichever of them the renderer reads
                mPickupTime       = std::chrono::steady_clock::now() - std::chrono::hours(1);
                mCachedProperties->mIsShowPickup = false;
                mCachedProperties->mRawPickUpTime = std::chrono::duration_cast<std::chrono::milliseconds>(mPickupTime.get().time_since_epoch()).count();
                mItem             = c.mItem;
                origin(ctx, owner, pass);
            } catch (...) {}
            o.mScreenAlignedX = oldX;
            o.mScreenAlignedY = oldY;
            o.mScale          = oldScale;
            o.mZOrder         = oldZ;
            mItemInstance     = oldItem;
            mItemRenderType   = oldType;
            mItemId           = oldId;
            mAuxVal           = oldAux;
            mIsEnchanted      = oldGlint;
            mIsShowPickup     = oldShow;
            mPickupTime       = oldPick;
            mCachedProperties = oldCache;
            mItem             = oldPtr;
        }
    } catch (...) {}
}

// ---- text and fill bar (renderText / renderBar) ----

mce::Color rgb(unsigned c) {
    return mce::Color{((c >> 16) & 0xFF) / 255.0f, ((c >> 8) & 0xFF) / 255.0f, (c & 0xFF) / 255.0f, 1.0f};
}

// Mth.hsvToRgb(fillRatio / 3, 1, 1): red when empty, green when full
unsigned barColor(double ratio) {
    double h = ratio / 3 * 6;
    int    i = static_cast<int>(std::floor(h)) % 6;
    double f = h - std::floor(h);
    double r = 0, g = 0, b = 0;
    switch (i) {
    case 0: r = 1, g = f; break;
    case 1: r = 1 - f, g = 1; break;
    default: g = 1; break;
    }
    return (static_cast<unsigned>(r * 255) << 16) | (static_cast<unsigned>(g * 255) << 8) | static_cast<unsigned>(b * 255);
}

void beforeRender(ll::event::BeforeUIRenderEvent& event) {
    std::lock_guard lock(gMarksMutex);
    gView    = &event.screenView();
    auto& vm = gByView[gView];
    vm.pending.clear();
    vm.calls = 0;
    vm.drawn = 0;
}

void drawMarks(MinecraftUIRenderContext& ui, std::vector<Mark> const& marks);

// Tooltips are drawn by the hover renderer after the slots: the marks drawn so
// far go first, so the tooltip covers them.
LL_TYPE_INSTANCE_HOOK(
    TooltipHook,
    ll::memory::HookPriority::Normal,
    HoverTextRenderer,
    &HoverTextRenderer::$render,
    void,
    MinecraftUIRenderContext& renderContext,
    IClientInstance&          client,
    UIControl&                owner,
    int                       pass
) {
    std::vector<Mark> marks;
    {
        std::lock_guard lock(gMarksMutex);
        if (gView) {
            auto& vm = gByView[gView];
            if (vm.drawn < vm.pending.size()) {
                marks.assign(vm.pending.begin() + static_cast<long long>(vm.drawn), vm.pending.end());
                vm.drawn = vm.pending.size();
            }
        }
    }
    if (!marks.empty()) {
        try {
            drawMarks(renderContext, marks);
        } catch (...) {}
    }
    origin(renderContext, client, owner, pass);
}

void afterRender(ll::event::AfterUIRenderEvent& event) {
    std::vector<Mark> marks;
    {
        std::lock_guard lock(gMarksMutex);
        auto& vm = gByView[&event.screenView()];
        // empty slots are not drawn at all: what this frame drew is all there is
        size_t drawn = std::min(vm.drawn, vm.pending.size());
        vm.shown     = std::move(vm.pending);
        vm.pending.clear();
        vm.calls     = 0;
        vm.drawn     = 0;
        gOrphanCalls = 0;
        gView        = nullptr;
        marks.assign(vm.shown.begin() + static_cast<long long>(drawn), vm.shown.end()); // the rest
    }
    if (marks.empty()) return;
    try {
        if (suppress::hidden(event.screenView().mController.get())) return;
        drawMarks(event.uiRenderContext(), marks);
    } catch (...) {}
}

void drawMarks(MinecraftUIRenderContext& ui, std::vector<Mark> const& marks) {
    try {
        auto client = ll::service::getClientInstance();
        if (!client) return;
        auto  fill = [&](float x, float y, float w, float h, unsigned c) {
            ui.fillRectangle(RectangleArea{x, x + w, y, y + h}, rgb(c), 1.0f);
        };
        float k = num(opt::shulkerBoxItemContentHintScale) / 100.0f;
        bool  anyText = false;
        FontHandle fontHandle = client->getFontHandle();
        Font*      font       = fontHandle.mDefaultFont.get();
        if (!font) return;
        // renderMiniItem: the content at the lower-left corner, scaled around (x, y + 16)
        std::vector<std::tuple<ItemStack const*, float, float, float>> icons;
        for (auto const& m : marks) {
            if (!m.mini || !m.info || !m.info->stack) continue;
            icons.emplace_back(m.info->stack.get(), m.x, m.y + kSlot * m.scale * (1 - k), m.scale * k);
        }
        if (!icons.empty()) {
            inv::RegistryScope registry;
            overlay::drawItemIcons(ui, *font, icons);
        }
        for (auto const& m : marks) {
            if (!m.bar) continue;
            float s = m.scale;
            float x = m.x + (kSlot - 1) * s, y = m.y + kSlot * s / 2, w = s, h = kSlot * s / 2;
            int   filled = static_cast<int>(std::lround(m.info->fillRatio * kSlot / 2));
            unsigned color = barColor(m.info->fillRatio);
            if (filled == 0) { // keep it visible, darker
                filled = 1;
                color  = ((color >> 1) & 0x7F7F7F);
            }
            fill(x, y, w, h, 0x040404);
            fill(x, y + h - filled * s, w, filled * s, color);
        }
        static HashedString const material{"ui_flush"};
        ui.flushImages(rgb(0xFFFFFF), 1.0f, material);

        for (auto const& m : marks) {
            if (m.text.empty()) continue;
            anyText = true;
            float box   = kSlot * m.scale * k; // the hint area at the lower-left corner
            float bx    = m.x, by = m.y + kSlot * m.scale - box;
            float scale = box * 0.7f / 8.0f * (m.textOnRight ? 0.9f : 1.0f);
            float tw    = static_cast<float>(ui.getLineLength(*font, m.text, scale, false));
            float th    = 8.0f * scale;
            float tx    = m.textOnRight ? bx + box + 0.5f * m.scale : bx + (box - tw) * 0.5f;
            float ty    = m.textOnRight ? by + (box - th) * 0.5f : by + box - th - 3.0f * m.scale * k;
            TextMeasureData const  measure{scale, 0.0f, true, false, false, ui::TextAlignment::Left};
            CaretMeasureData const caret{-1, false};
            ui.drawText(*font, RectangleArea{tx, tx + tw + 4, ty, ty + th + 2}, m.text, rgb(0xDDDDDD), 1.0f, ui::TextAlignment::Left, measure, caret);
        }
        if (anyText) ui.flushText(0.0f, std::nullopt);
    } catch (...) {}
}

bool                  gHook = false;
bool                  gTooltipHook = false;
ll::event::ListenerPtr gListener;
ll::event::ListenerPtr gBeforeListener;

} // namespace

void clear() {
    gCache.clear();
    gByContents.clear();
}

bool install() {
    if (!gHook) gHook = SlotItemRenderHook::hook(true) == 0 && SlotOwnerHook::hook(true) == 0;
    if (!gTooltipHook) gTooltipHook = TooltipHook::hook(true) == 0;
    if (!gListener) gListener = ll::event::EventBus::getInstance().emplaceListener<ll::event::AfterUIRenderEvent>(afterRender);
    if (!gBeforeListener) gBeforeListener = ll::event::EventBus::getInstance().emplaceListener<ll::event::BeforeUIRenderEvent>(beforeRender);
    return gHook;
}

void uninstall() {
    if (gTooltipHook && TooltipHook::unhook(true)) gTooltipHook = false;
    if (gHook) {
        SlotItemRenderHook::unhook(true);
        SlotOwnerHook::unhook(true);
        gHook = false;
    }
    if (gListener) {
        ll::event::EventBus::getInstance().removeListener(gListener);
        gListener = nullptr;
    }
    if (gBeforeListener) {
        ll::event::EventBus::getInstance().removeListener(gBeforeListener);
        gBeforeListener = nullptr;
    }
}

} // namespace item_scroller::shulker_hint
