#include "Inv.h"

#include <algorithm>
#include <array>

#include "ll/api/memory/Memory.h"


#include "mc/client/gui/screens/controllers/ContainerScreenController.h"
#include "mc/world/containers/SlotData.h"
#include "mc/world/containers/managers/controllers/ContainerManagerController.h"
#include "mc/deps/nbt/CompoundTag.h"
#include "mc/world/containers/controllers/ItemTransferAmount.h"
#include "mc/world/item/Item.h"
#include "mc/world/item/ItemStack.h"
#include "mc/world/item/SaveContext.h"
#include "mc/world/item/SaveContextFactory.h"
#include "mc/world/item/registry/ItemRegistryManager.h"
#include "mc/world/item/registry/ItemRegistryRef.h"

#include "ll/api/service/TargetedBedrock.h"
#include "mc/client/game/ClientInstance.h"

#include <cstring>

// The SDK declares these but the game does not export them; the struct is plain data.
ItemTransferAmount::ItemTransferAmount() { std::memset(static_cast<void*>(this), 0, sizeof(ItemTransferAmount)); }
ItemTransferAmount::ItemTransferAmount(ItemTransferAmount const& other) {
    std::memcpy(static_cast<void*>(this), static_cast<void const*>(&other), sizeof(ItemTransferAmount));
}
ItemTransferAmount& ItemTransferAmount::operator=(ItemTransferAmount const& other) {
    std::memcpy(static_cast<void*>(this), static_cast<void const*>(&other), sizeof(ItemTransferAmount));
    return *this;
}

namespace item_scroller::inv {

namespace {
bool contains(std::string_view s, std::string_view part) { return s.find(part) != std::string_view::npos; }

// {int tag; int value; bool} - tag 0 = RequestAmount (an exact item count)
ItemTransferAmount requestAmount(int n) {
    ItemTransferAmount amount;
    auto*              bytes = reinterpret_cast<unsigned char*>(&amount);
    int                tag   = static_cast<int>(ItemTransferAmount::ItemTransferAmountTag::RequestAmount);
    std::memcpy(bytes, &tag, 4);
    std::memcpy(bytes + 4, &n, 4);
    return amount;
}
} // namespace

struct RegistryScope::Impl {
    ItemRegistryRef                                        ref;
    std::optional<ItemRegistryManager::ScopedItemRegistry> scope;
};

RegistryScope::RegistryScope() {
    try {
        if (auto client = ll::service::getClientInstance()) {
            mImpl      = std::make_unique<Impl>();
            mImpl->ref = client->getItemRegistry();
            mImpl->scope.emplace(mImpl->ref.mWeakRegistry);
        }
    } catch (...) {
        mImpl.reset();
    }
}

RegistryScope::~RegistryScope() = default;

std::string toSnbt(ItemStackBase const& stack) {
    if (stack.isNull() || stack.mCount == 0) return {};
    try {
        auto ctx = SaveContextFactory::createCloneSaveContext();
        auto tag = stack.save(*ctx);
        return tag ? tag->toSnbt(SnbtFormat::Minimize, 0) : std::string();
    } catch (...) {
        return {};
    }
}

std::unique_ptr<ItemStack> fromSnbt(std::string const& snbt) {
    if (snbt.empty()) return nullptr;
    try {
        auto tag = CompoundTag::fromSnbt(snbt);
        if (!tag) return nullptr;
        auto stack = std::make_unique<ItemStack>(ItemStack::fromTag(*tag));
        if (stack->isNull()) return nullptr;
        return stack;
    } catch (...) {
        return nullptr;
    }
}

unsigned long long dataHash(ItemStackBase const& stack) {
    auto const* user = stack.mUserData.get();
    return user && user->size() ? user->hash() : 0;
}

// nothing would be lost with it: no data, or only the "not damaged" entry
bool plain(ItemStackBase const& stack) {
    auto const* user = stack.mUserData.get();
    if (!user || user->size() == 0) return true;
    if (user->size() != 1) return false;
    auto const* damage = user->get("Damage");
    return damage && damage->getId() == Tag::Type::Int && static_cast<IntTag const*>(damage)->data == 0;
}

ItemKey keyOf(ItemStackBase const& stack, ItemKey::Data data) {
    if (stack.isNull() || stack.mCount == 0) return {};
    return {stack.getTypeName(), static_cast<int>(stack.getAuxValue()), data, data == ItemKey::Data::Any ? 0 : dataHash(stack)};
}

bool matches(ItemStackBase const& stack, ItemKey const& key) {
    if (key.empty() || stack.isNull() || stack.mCount == 0) return false;
    if (static_cast<int>(stack.getAuxValue()) != key.aux) return false;
    // the item's own name: getTypeName would make a new string for every slot
    auto const* item = stack.mItem.get();
    if (item ? item->mFullName->getString() != key.type : stack.getTypeName() != key.type) return false;
    if (key.data == ItemKey::Data::Any) return true;
    return (key.data == ItemKey::Data::PlainOrSame && plain(stack)) || dataHash(stack) == key.dataHash;
}

std::string displayName(ItemStackBase const& stack) {
    try {
        auto name = stack.getHoverName();
        if (!name.empty()) return name;
    } catch (...) {}
    return stack.getTypeName();
}

bool isPlayerCollection(std::string_view n) {
    return n == "inventory_items" || n == "hotbar_items" || n == "combined_hotbar_and_inventory_items";
}

bool isExcluded(std::string_view n) {
    return n.starts_with("cursor") || contains(n, "armor") || contains(n, "offhand") || contains(n, "output")
        || contains(n, "result") || contains(n, "creative") || contains(n, "recipe") || contains(n, "preview");
}

std::string groupOf(std::string_view n) { return isPlayerCollection(n) ? std::string("player") : std::string(n); }

std::vector<std::string> collectionNames(ContainerManagerController& mgr) {
    std::vector<std::string> names;
    for (auto const& [name, controller] : mgr.mContainers.get()) {
        if (controller) names.push_back(name);
    }
    // The combined view aliases inventory_items + hotbar_items; prefer the split views.
    if (std::find(names.begin(), names.end(), "inventory_items") != names.end()) {
        std::erase_if(names, [](std::string const& n) { return n == "combined_hotbar_and_inventory_items"; });
    }
    std::sort(names.begin(), names.end());
    return names;
}

std::vector<std::string> inGroup(ContainerManagerController& mgr, std::string const& group) {
    std::vector<std::string> out;
    for (auto& n : collectionNames(mgr)) {
        if (!isExcluded(n) && groupOf(n) == group) out.push_back(n);
    }
    return out;
}

std::vector<std::string> outsideGroup(ContainerManagerController& mgr, std::string const& group) {
    std::vector<std::string> out;
    for (auto& n : collectionNames(mgr)) {
        if (!isExcluded(n) && groupOf(n) != group) out.push_back(n);
    }
    return out;
}

std::vector<std::string> playerCollections(ContainerManagerController& mgr) {
    // hotbar last so main inventory is preferred as source/target
    std::vector<std::string> out;
    for (auto const* n : {"inventory_items", "hotbar_items"}) {
        if (has(mgr, n)) out.emplace_back(n);
    }
    if (out.empty() && has(mgr, "combined_hotbar_and_inventory_items")) out.emplace_back("combined_hotbar_and_inventory_items");
    return out;
}

bool has(ContainerManagerController& mgr, std::string const& collection) {
    return mgr.hasContainerController(collection) && mgr.getContainerSize(collection) > 0;
}

namespace {
thread_local ContainerScreenController* tScreen = nullptr;
}

bool isOutputCollection(std::string_view n) {
    return n.ends_with("_output_items") || n.ends_with("_result_items") || n == "trade2_result_item";
}

ScreenScope::ScreenScope(ContainerScreenController* screen) : mPrev(tScreen) { tScreen = screen; }
ScreenScope::~ScreenScope() { tScreen = mPrev; }

ItemStackBase const* stackAt(ContainerManagerController& mgr, Slot const& s) {
    if (!s.valid() || !mgr.hasContainerController(s.collection)) return nullptr;
    if (s.index >= mgr.getContainerSize(s.collection)) return nullptr;
    ItemStackBase const* stack;
    if (isOutputCollection(s.collection)) {
        if (!tScreen) return nullptr;
        stack = &tScreen->_getVisualItemStack(s.collection, s.index);
    } else {
        stack = &mgr.getItemStack(s.collection, s.index);
    }
    if (stack->isNull() || stack->mCount == 0) return nullptr;
    return stack;
}

int countOf(ContainerManagerController& mgr, Slot const& slot) {
    auto const* s = stackAt(mgr, slot);
    return s ? s->mCount : 0;
}

bool cursorEmpty(ContainerManagerController& mgr) {
    auto const& cursor = ContainerScreenController::mCursorSlotData();
    Slot         c{cursor.mCollectionName.get(), cursor.mCollectionIndex};
    if (!c.valid()) c = {"cursor_items", 0};
    return stackAt(mgr, c) == nullptr;
}

Slot hovered(ContainerScreenController& s) {
    auto const& h = s.mHoveredSlotData.get();
    return {h.mCollectionName.get(), h.mCollectionIndex};
}

int countMatching(ContainerManagerController& mgr, std::vector<std::string> const& collections, ItemKey const& key) {
    int total = 0;
    for (auto const& c : collections) {
        int size = mgr.getContainerSize(c);
        for (int i = 0; i < size; ++i) {
            if (auto const* s = stackAt(mgr, {c, i}); s && matches(*s, key)) total += s->mCount;
        }
    }
    return total;
}

int roomFor(ContainerManagerController& mgr, std::vector<std::string> const& collections, ItemKey const& key, int maxStack) {
    int room = 0;
    for (auto const& c : collections) {
        int size = mgr.getContainerSize(c);
        for (int i = 0; i < size; ++i) {
            auto const* s = stackAt(mgr, {c, i});
            if (!s) room += maxStack;
            else if (matches(*s, key)) room += std::max(0, static_cast<int>(s->getMaxStackSize()) - s->mCount);
        }
    }
    return room;
}

namespace {
long long gIssued = 0;
}
long long issued() { return gIssued; }

void autoPlace(Ctx& ctx, Slot const& slot, int amount) {
    if (amount <= 0) return;
    ++gIssued;
    ctx.screen._handleAutoPlace(amount, slot.collection, slot.index);
}

// Verified in game (v0.1): ContainerScreenController::_handleDropItem with the
// amount {int tag = TakeType(1); int value (2 = one item, 0 = whole stack); bool}.
void drop(Ctx& ctx, Slot const& slot, bool one) {
    ++gIssued;
    std::array<unsigned char, 12> data{};
    data[0] = 1;
    data[4] = one ? 2 : 0;
    // A 12-byte by-value argument is passed by hidden pointer on x64.
    using Fn = void (*)(ContainerScreenController*, std::string const&, int, void const*);
    auto fn  = reinterpret_cast<Fn>(ll::memory::toFuncPtr(&ContainerScreenController::_handleDropItem));
    fn(&ctx.screen, slot.collection, slot.index, data.data());
}

bool dropAmount(Ctx& ctx, Slot const& slot, int amount) {
    if (amount <= 0) return false;
    ++gIssued;
    return ctx.mgr.handleDrop(SlotData(slot.collection, slot.index), requestAmount(amount));
}

void quickMoveOutput(Ctx& ctx, Slot const& output) {
    if (!stackAt(ctx.mgr, output)) return;
    gIssued += 2; // the result often goes to two slots
    ctx.screen._handleAutoPlace(64 * 36, output.collection, output.index);
}

bool takeOutputToCursor(Ctx& ctx, Slot const& output) {
    if (!stackAt(ctx.mgr, output)) return false;
    ++gIssued;
    return ctx.mgr.handleTakeAll(SlotData("cursor_items", 0), SlotData(output.collection, output.index));
}

bool place(Ctx& ctx, Slot const& from, int amount, Slot const& to) {
    if (amount <= 0) return false;
    ++gIssued;
    return ctx.mgr.handlePlaceAmount(SlotData(from.collection, from.index), amount, SlotData(to.collection, to.index));
}

int moveInto(Ctx& ctx, Slot const& src, int amount, std::vector<std::string> const& targets, int budget) {
    int used = 0;
    for (int pass = 0; pass < 2 && amount > 0 && used < budget; ++pass) {
        for (auto const& c : targets) {
            int size = ctx.mgr.getContainerSize(c);
            for (int i = 0; i < size && amount > 0 && used < budget; ++i) {
                Slot dst{c, i};
                if (dst == src) continue;
                auto const* from = stackAt(ctx.mgr, src);
                if (!from) return used;
                auto const* to = stackAt(ctx.mgr, dst);
                int         n  = 0;
                if (pass == 0) {
                    if (!to || !to->isStackable(*from)) continue;
                    n = std::min({amount, static_cast<int>(from->mCount), static_cast<int>(to->getMaxStackSize()) - to->mCount});
                } else {
                    if (to) continue;
                    n = std::min(amount, static_cast<int>(from->mCount));
                }
                if (n <= 0) continue;
                place(ctx, src, n, dst);
                amount -= n;
                ++used;
            }
        }
    }
    return used;
}

int pullInto(Ctx& ctx, Slot const& dst, ItemKey const& key, int amount, std::vector<std::string> const& sources, int budget, bool fullFirst) {
    int used = 0;
    // fullFirst: items picked up go to the others, and the server refuses
    // a move from a slot that has changed meanwhile - with all that builds on it.
    for (bool full : {true, false}) {
        if (full && !fullFirst) continue;
        for (auto const& c : sources) {
            int size = ctx.mgr.getContainerSize(c);
            for (int i = 0; i < size && amount > 0 && used < budget; ++i) {
                Slot src{c, i};
                if (src == dst) continue;
                auto const* from = stackAt(ctx.mgr, src);
                if (!from || (full && from->mCount < from->getMaxStackSize()) || !matches(*from, key)) continue;
                auto const* to = stackAt(ctx.mgr, dst);
                int         room;
                if (to) {
                    if (!to->isStackable(*from)) return used;
                    room = static_cast<int>(to->getMaxStackSize()) - to->mCount;
                } else {
                    room = from->getMaxStackSize();
                }
                int n = std::min({amount, room, static_cast<int>(from->mCount)});
                if (n <= 0) return used;
                place(ctx, src, n, dst);
                amount -= n;
                ++used;
            }
        }
    }
    return used;
}

} // namespace item_scroller::inv
