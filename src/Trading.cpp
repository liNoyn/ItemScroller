// Villager trading features, following fi.dy.masa.itemscroller (pre-rewrite 1.20.x):
// VillagerDataStorage / VillagerUtils / MixinMerchantScreen / InventoryUtils.

#include "Trading.h"

#include "Lang.h"
#include "Config.h"
#include "ItemRequest.h"
#include "Suppress.h"
#include "Tweaks.h"
#include "mod/ItemScrollerMod.h"

#include <algorithm>
#include <chrono>
#include <deque>
#include <fstream>
#include <map>
#include <memory>
#include <optional>
#include <utility>
#include <unordered_map>

#include "nlohmann/json.hpp"

#include "ll/api/memory/Hook.h"
#include "ll/api/service/TargetedBedrock.h"

#include "mc/locale/I18n.h"
#include "mc/client/game/ClientInstance.h"
#include "mc/client/network/ClientNetworkHandler.h"
#include "mc/deps/nbt/ByteTag.h"
#include "mc/deps/nbt/CompoundTag.h"
#include "mc/deps/nbt/IntTag.h"
#include "mc/deps/nbt/ListTag.h"
#include "mc/deps/nbt/ShortTag.h"
#include "mc/deps/nbt/StringTag.h"
#include "mc/deps/nbt/Tag.h"
#include "mc/deps/nbt/UniqueTagPtr.h"
#include "mc/network/MinecraftPacketIds.h"
#include "mc/network/MinecraftPackets.h"
#include "mc/network/NetworkIdentifier.h"
#include "mc/network/packet/UpdateTradePacket.h"
#include "mc/network/packet/UpdateTradePacketPayload.h"
#include "mc/client/gui/ViewRequest.h"
#include "mc/client/gui/controls/UIPropertyBag.h"
#include "mc/client/gui/screens/HoverScreenEventData.h"
#include "mc/client/gui/screens/ScreenController.h"
#include "mc/client/gui/screens/ScreenEvent.h"
#include "mc/client/gui/screens/ScreenEventData.h"
#include "mc/client/gui/screens/ScreenEventType.h"
#include "mc/client/gui/screens/controllers/ContainerScreenController.h"
#include "mc/client/gui/screens/controllers/Trade2ScreenController.h"
#include "mc/client/player/LocalPlayer.h"
#include "mc/deps/json/Value.h"
#include "mc/deps/shared_types/legacy/ContainerType.h"
#include "mc/world/actor/Actor.h"
#include "mc/world/actor/player/Inventory.h"
#include "mc/world/containers/managers/controllers/ContainerManagerController.h"
#include "mc/world/containers/managers/models/Trade2ContainerManagerModel.h"
#include "mc/world/item/ItemInstance.h"
#include "mc/world/item/ItemStack.h"
#include "mc/world/item/trading/MerchantRecipe.h"
#include "mc/world/item/trading/MerchantRecipeList.h"
#include "mc/world/level/Level.h"

namespace item_scroller::trading {

std::atomic<int> gHoveredTier{-1};
std::atomic<int> gHoveredRow{-1};

namespace {

// FNV-1a 32 of the trade screen's row button name.
constexpr uint kSelectRow = 2196830738u; // "button.trade_select"

// TradeType: the item types plus their data value and enchantments, so trades of
// the same item (enchanted books, potions, wool colors) are told apart.
// Entries saved before the details were stored (exact = false) match on type only.
struct TradeType {
    std::string buy1, buy2, sell;
    std::string buy1Detail, buy2Detail, sellDetail;
    bool        exact = true;
};

// does the saved favorite `fav` stand for the trade `t`
bool matches(TradeType const& fav, TradeType const& t) {
    if (fav.buy1 != t.buy1 || fav.buy2 != t.buy2 || fav.sell != t.sell) return false;
    return !fav.exact || (fav.buy1Detail == t.buy1Detail && fav.buy2Detail == t.buy2Detail && fav.sellDetail == t.sellDetail);
}

struct VillagerData {
    // Favorite trades in toggle order. Java keeps the original trade index; the
    // Bedrock list is re-ordered when it arrives (favorites first), so the trade
    // type is stored instead.
    std::vector<TradeType> favorites;
    int                    listPosition = 0;
};

std::unordered_map<long long, VillagerData> gVillagers;
std::vector<TradeType>                      gGlobal;
std::string                                 gWorld;
bool                                        gDirty = false;
unsigned                                    gFavoritesVersion = 0; // the favorites or the offers changed

enum class Phase { Select, Take, Check };

struct Job {
    int     tier = 0, row = 0, index = -1;
    ItemKey sell;
    Phase   phase = Phase::Select;
    int     stall = 0, lastProgress = -1;
    int       waits     = 0; // frames spent waiting for the result after selecting
    long long waitStart = 0;
    bool    adopt = false; // clicked row: trade whatever the selection shows
    bool    fromModel = false; // tier / row computed from the offer list (not clicked)
    long long queuedAt  = 0;
    int       burst     = 0; // extra takes done within a frame
};

std::deque<Job>  gJobs;
long long        gLastActionAt = 0;

long long nowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

std::vector<int> gRowsPerTier; // from the trade list UI
int              gLayoutStable = 0; // frames the layout has stayed the same

std::string sanitize(std::string s) {
    for (auto& c : s) {
        if (!(std::isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '_' || c == '.' || static_cast<unsigned char>(c) >= 0x80))
            c = '_';
    }
    return s;
}

std::filesystem::path dataPath() {
    return configDir() / (gWorld.empty() ? std::string("villager_data.json") : "villager_data_" + sanitize(gWorld) + ".json");
}

TradeType fromJson(nlohmann::json const& j) {
    TradeType t;
    t.buy1  = j.value("Buy1", std::string());
    t.buy2  = j.value("Buy2", std::string());
    t.sell  = j.value("Sell", std::string());
    t.exact = j.contains("SellDetail");
    if (t.exact) {
        t.buy1Detail = j.value("Buy1Detail", std::string());
        t.buy2Detail = j.value("Buy2Detail", std::string());
        t.sellDetail = j.value("SellDetail", std::string());
    }
    return t;
}

nlohmann::json toJson(TradeType const& t) {
    nlohmann::json j{{"Buy1", t.buy1}, {"Buy2", t.buy2}, {"Sell", t.sell}};
    if (t.exact) {
        j["Buy1Detail"] = t.buy1Detail;
        j["Buy2Detail"] = t.buy2Detail;
        j["SellDetail"] = t.sellDetail;
    }
    return j;
}

void load() {
    ++gFavoritesVersion;
    gVillagers.clear();
    gGlobal.clear();
    gDirty = false;
    try {
        std::ifstream in(dataPath());
        if (!in) return;
        auto j = nlohmann::json::parse(in, nullptr, false);
        if (j.is_discarded()) return;
        for (auto const& v : j.value("VillagerData", nlohmann::json::array())) {
            VillagerData d;
            d.listPosition = v.value("ListPosition", 0);
            for (auto const& f : v.value("Favorites", nlohmann::json::array())) {
                if (f.is_object()) d.favorites.push_back(fromJson(f));
            }
            gVillagers[v.value("UUID", 0LL)] = std::move(d);
        }
        for (auto const& g : j.value("GlobalFavorites", nlohmann::json::array())) {
            if (g.is_object()) gGlobal.push_back(fromJson(g));
        }
    } catch (...) {}
}

std::shared_ptr<Trade2ContainerManagerModel> modelOf(ContainerManagerController& mgr) {
    auto base = mgr.mContainerManagerModel.lock();
    if (!base || *reinterpret_cast<void***>(base.get()) != Trade2ContainerManagerModel::$vftable()) return nullptr;
    return std::static_pointer_cast<Trade2ContainerManagerModel>(base);
}

std::vector<MerchantRecipe>* offersOf(ContainerScreenController& screen) {
    auto client = ll::service::getClientInstance();
    if (!client) return nullptr;
    auto* player = client->getLocalPlayer();
    if (!player) return nullptr;
    auto* actor = player->getLevel().fetchEntity(screen.mEntityUniqueID.get(), false);
    if (!actor) return nullptr;
    auto* list = actor->getTradeOffers();
    return list ? &list->mRecipeList.get() : nullptr;
}

long long villagerId(Ctx& ctx) { return ctx.screen.mEntityUniqueID.get().rawID; }

std::string typeName(ItemStackBase const& i) { return i.isNull() || i.mCount == 0 ? std::string() : i.getTypeName(); }

int tagNumber(Tag const* t) {
    if (!t) return 0;
    switch (t->getId()) {
    case Tag::Type::Byte: return static_cast<ByteTag const*>(t)->data;
    case Tag::Type::Short: return static_cast<ShortTag const*>(t)->data;
    case Tag::Type::Int: return static_cast<IntTag const*>(t)->data;
    default: return 0;
    }
}

// "<data value>" plus "#<id>:<level>,..." for the enchantments (sorted)
std::string detailOf(ItemStackBase const& i) {
    if (i.isNull() || i.mCount == 0) return {};
    std::string out = std::to_string(i.mAuxValue);
    auto const* user = i.mUserData.get();
    if (!user) return out;
    auto const* ench = user->get("ench");
    if (!ench || ench->getId() != Tag::Type::List) return out;
    std::vector<std::pair<int, int>> list;
    for (auto const& e : *static_cast<ListTag const*>(ench)) {
        if (!e || e->getId() != Tag::Type::Compound) continue;
        auto const& c = static_cast<CompoundTag const&>(*e);
        list.emplace_back(tagNumber(c.get("id")), tagNumber(c.get("lvl")));
    }
    if (list.empty()) return out;
    std::sort(list.begin(), list.end());
    out += '#';
    for (size_t k = 0; k < list.size(); ++k) {
        if (k) out += ',';
        out += std::to_string(list[k].first) + ':' + std::to_string(list[k].second);
    }
    return out;
}

TradeType typeOf(MerchantRecipe const& r) {
    auto const& a = r.mBuyA.get();
    auto const& b = r.mBuyB.get();
    auto const& s = r.mSell.get();
    return {typeName(a), typeName(b), typeName(s), detailOf(a), detailOf(b), detailOf(s)};
}

// the same from a recipe as the server sends it
TradeType typeOf(CompoundTag const& recipe) {
    TradeType t;
    std::pair<std::string_view, std::pair<std::string*, std::string*>> parts[] = {
        {"buyA", {&t.buy1, &t.buy1Detail}},
        {"buyB", {&t.buy2, &t.buy2Detail}},
        {"sell", {&t.sell, &t.sellDetail}},
    };
    for (auto& [key, out] : parts) {
        auto const* item = recipe.get(key);
        if (!item || item->getId() != Tag::Type::Compound) continue;
        try {
            ItemStack stack = ItemStack::fromTag(*static_cast<CompoundTag const*>(item));
            *out.first      = typeName(stack);
            *out.second     = detailOf(stack);
        } catch (...) {}
    }
    return t;
}

struct Favorites {
    std::vector<int> indices;
    bool             global = false;
};

// VillagerDataStorage.getFavoritesForCurrentVillager: the villager's own
// favorites, else the global ones.
std::vector<TradeType> const* favoriteTypes(long long villager, bool& global) {
    global  = false;
    auto it = gVillagers.find(villager);
    if (it != gVillagers.end() && !it->second.favorites.empty()) return &it->second.favorites;
    if (on(opt::villagerTradeUseGlobalFavorites) && !gGlobal.empty()) {
        global = true;
        return &gGlobal;
    }
    return nullptr;
}

Favorites favoritesFor(Ctx& ctx, std::vector<MerchantRecipe> const& offers) {
    Favorites f;
    auto const* types = favoriteTypes(villagerId(ctx), f.global);
    if (!types) return f;
    std::vector<bool> used(offers.size(), false);
    for (auto const& t : *types) {
        for (size_t i = 0; i < offers.size(); ++i) {
            if (!used[i] && matches(t, typeOf(offers[i]))) {
                used[i] = true;
                f.indices.push_back(static_cast<int>(i));
                break;
            }
        }
    }
    return f;
}

// ---------------------------------------------------------------------------
// Favorites first (MixinMerchantScreenHandler.setOffers / buildCustomTradeList).
// The offers arrive as NBT in UpdateTradePacket; favorites that are already
// unlocked move to the front of the first tier before the game builds the
// list. Trades are executed by their recipe net id, so the order is client-side.
// ---------------------------------------------------------------------------

void sortFavoritesFirst(UpdateTradePacketPayload& payload) {
    bool        global = false;
    auto const* types  = favoriteTypes(payload.mEntityUniqueID.get().rawID, global);
    if (!types || types->empty()) return;
    auto* tag = payload.mData->get("Recipes");
    if (!tag || tag->getId() != Tag::Type::List) return;
    auto& list    = static_cast<ListTag&>(*tag);
    int   current = payload.mTraderTier;

    std::vector<bool>         taken(list.size(), false);
    std::vector<UniqueTagPtr> front;
    for (auto const& t : *types) {
        for (size_t i = 0; i < list.size(); ++i) {
            auto* entry = list[i].get();
            if (taken[i] || !entry || entry->getId() != Tag::Type::Compound) continue;
            auto&     recipe = static_cast<CompoundTag&>(*entry);
            if (!matches(t, typeOf(recipe))) continue;
            int tier = 0;
            if (auto const* tierTag = recipe.get("tier"); tierTag && tierTag->getId() == Tag::Type::Int)
                tier = static_cast<IntTag const*>(tierTag)->data;
            if (tier > current) break; // still locked: leave it where it is
            recipe.putInt("tier", 0);
            taken[i] = true;
            front.push_back(std::move(list[i]));
            break;
        }
    }
    if (front.empty()) return;
    std::vector<UniqueTagPtr> rest;
    for (size_t i = 0; i < list.size(); ++i) {
        if (!taken[i]) rest.push_back(std::move(list[i]));
    }
    list.clear();
    for (auto& e : front) list.push_back(std::move(e));
    for (auto& e : rest) list.push_back(std::move(e));
}

bool tierRowOf(Trade2ContainerManagerModel& model, int index, int& tier, int& row) {
    // only rows that exist in the list: getTradeIndex is not unique outside of them
    int tiers = gRowsPerTier.empty() ? 8 : static_cast<int>(gRowsPerTier.size());
    for (int t = 0; t < tiers; ++t) {
        int rows = gRowsPerTier.empty() ? 32 : gRowsPerTier[static_cast<size_t>(t)];
        for (int r = 0; r < rows; ++r) {
            if (model.getTradeIndex(t, r) == index) {
                tier = t;
                row  = r;
                return true;
            }
        }
    }
    return false;
}

// switchToTradeByVisibleIndex: select the trade; vanilla then fills the buy slots
bool selectTrade(ContainerScreenController& screen, int tier, int row) {
    auto& map = screen.mButtonInteractedEventCallbackMap.get();
    auto  it  = map.find(kSelectRow);
    if (it == map.end() || it->second.size() != 1 || !it->second.front()) return false;
    UIPropertyBag bag;
    auto&         json                  = bag.mJsonValue.get();
    json["#collections"]["trade_tiers"] = Json::Value(tier);
    json["#collections"]["trades"]      = Json::Value(row);
    json["#enabled"]                    = Json::Value(true);
    json["#toggle_state"]               = Json::Value(true);
    try {
        it->second.front()(&bag);
    } catch (...) {
        return false;
    }
    return true;
}

// villagerClearTradeInputSlots
void clearInputSlots(Ctx& ctx) {
    for (auto const* name : {inv::kTradeIn1, inv::kTradeIn2}) {
        if (int n = inv::countOf(ctx.mgr, {name, 0}); n > 0) inv::autoPlace(ctx, {name, 0}, n);
    }
}

void queueTradeEverything(Ctx& ctx, int index, int tier = -1, int row = -1) {
    auto  model  = modelOf(ctx.mgr);
    auto* offers = offersOf(ctx.screen);
    if (!model || !offers || index < 0 || index >= static_cast<int>(offers->size())) return;
    Job job;
    job.index = index;
    if (tier >= 0 && row >= 0) {
        job.tier  = tier;
        job.row   = row;
        job.adopt = true;
    } else if (!tierRowOf(*model, index, job.tier, job.row)) {
        return;
    } else {
        job.fromModel = true;
    }
    job.queuedAt = nowMs();
    job.sell = inv::keyOf((*offers)[static_cast<size_t>(index)].mSell.get());
    gJobs.push_back(job);
}

void finishJob(Ctx& ctx) {
    gJobs.pop_front();
    clearInputSlots(ctx);
}

// One step of villagerTradeEverythingPossibleWithTrade, spread over UI ticks.
bool step(Ctx& ctx) {
    auto& job    = gJobs.front();
    auto* offers = offersOf(ctx.screen);
    if (!offers || job.index >= static_cast<int>(offers->size())) {
        finishJob(ctx);
        return false;
    }
    auto const& r    = (*offers)[static_cast<size_t>(job.index)];
    Slot        out{inv::kTradeOut, 0};
    auto        players = inv::playerCollections(ctx.mgr);

    switch (job.phase) {
    case Phase::Select:
        // Rows computed from the offer list are selected before the (hidden) list
        // is laid out, as TweakerMore trades right when the offers arrive.
        if (!(job.fromModel && gRowsPerTier.empty())
            && (job.tier < 0 || job.tier >= static_cast<int>(gRowsPerTier.size())
                || job.row < 0 || job.row >= gRowsPerTier[static_cast<size_t>(job.tier)])) {
            ItemScrollerMod::getInstance().getSelf().getLogger().info("trade: row {}/{} is not in the list, skipped", job.tier, job.row);
            finishJob(ctx);
            return false;
        }
        ItemScrollerMod::getInstance().getSelf().getLogger().info("trade: select tier {} row {} (offer {})", job.tier, job.row, job.index);
        if (!selectTrade(ctx.screen, job.tier, job.row)) {
            if (job.fromModel && nowMs() - job.queuedAt < 300) return true; // the screen is still being built
            ItemScrollerMod::getInstance().getSelf().getLogger().info("trade: select button not found (tier {}, row {})", job.tier, job.row);
            finishJob(ctx);
            return false;
        }
        job.phase = Phase::Take;
        return true;
    case Phase::Take:
    case Phase::Check: {
        auto const* o = inv::stackAt(ctx.mgr, out);
        if (o && job.adopt && job.phase == Phase::Take) {
            job.sell  = inv::keyOf(*o);
            job.adopt = false;
        }
        if ((!o || !inv::matches(*o, job.sell)) && job.phase == Phase::Take) {
            // vanilla fills the buy slots and shows the result a frame or two later
            if (job.waits++ == 0) job.waitStart = nowMs();
            if (nowMs() - job.waitStart < 600) return true;
        }
        if (!o || !inv::matches(*o, job.sell)) {
            ItemScrollerMod::getInstance().getSelf().getLogger().info(
                "trade: result slot {} (expected {})",
                o ? o->getTypeName() : std::string("<empty>"),
                job.sell.type
            );
            if (job.phase == Phase::Check && r.mUses < r.mMaxUses) { // used up the inputs: refill
                job.phase = Phase::Select;
                return step(ctx);
            }
            finishJob(ctx);
            return false;
        }
        if (inv::roomFor(ctx.mgr, players, job.sell, o->getMaxStackSize()) < o->mCount) { // inventory full
            finishJob(ctx);
            return false;
        }
        int progress = r.mUses + inv::countMatching(ctx.mgr, players, job.sell);
        if (progress == job.lastProgress) {
            if (++job.stall >= 10) {
                finishJob(ctx);
                return false;
            }
        } else {
            job.stall = 0;
        }
        job.lastProgress = progress;
        if (job.waits > 0) {
            ItemScrollerMod::getInstance().getSelf().getLogger().info(
                "trade: result shown {} ms after selecting",
                nowMs() - job.waitStart
            );
        }
        job.waits = 0;
        inv::quickMoveOutput(ctx, out); // shift-click the result: trades while the inputs last
        // As Java does it in one go: take the result again in the same frame
        // while the predicted inventory keeps changing.
        for (int extra = 0; extra < 16; ++extra) {
            auto const* again = inv::stackAt(ctx.mgr, out);
            if (!again || !inv::matches(*again, job.sell)) break;
            if (inv::roomFor(ctx.mgr, players, job.sell, again->getMaxStackSize()) < again->mCount) break;
            int now = r.mUses + inv::countMatching(ctx.mgr, players, job.sell);
            if (now == job.lastProgress) break; // nothing moved: wait for the next frame
            job.lastProgress = now;
            inv::quickMoveOutput(ctx, out);
            ++job.burst;
        }
        job.phase = Phase::Check;
        return true;
    }
    }
    return false;
}

void markDirty() {
    ++gFavoritesVersion;
    gDirty = true;
    save();
}

LL_TYPE_INSTANCE_HOOK(
    TradeHoverHook,
    ll::memory::HookPriority::Normal,
    ScreenController,
    &ScreenController::$handleEvent,
    ::ui::ViewRequest,
    ScreenEvent& event
) {
    try {
        if (event.type == ScreenEventType::HoverEvent) {
            auto const& h = event.data->hover.get();
            if (h.properties) {
                auto const& json = h.properties->mJsonValue.get();
                if (json.isMember("#collections")) {
                    auto const& c = json["#collections"];
                    if (c.isMember("trade_tiers") && c.isMember("trades")) {
                        int tier = c["trade_tiers"].asInt(-1), row = c["trades"].asInt(-1);
                        if (h.hover) {
                            gHoveredTier = tier;
                            gHoveredRow  = row;
                        } else if (gHoveredTier == tier && gHoveredRow == row) {
                            gHoveredRow = -1;
                        }
                    }
                }
            }
        }
    } catch (...) {}
    return origin(event);
}

// The last trade list as the server sent it, so a favorite toggle can re-sort
// the open screen at once (Java rebuilds the list in setOffers).
struct SavedOffers {
    ClientNetworkHandler*             net = nullptr;
    std::optional<NetworkIdentifier>  source; // no default constructor is exported
    ContainerID                       containerId{};
    SharedTypes::Legacy::ContainerType type{};
    std::string                       displayName;
    int                               size = 0, traderTier = 0;
    ActorUniqueID                     entity{}, lastPlayer{};
    std::unique_ptr<CompoundTag>      data;
    bool                              useNewScreen = false, economy = false;
};
SavedOffers gSaved;
bool        gResendPending = false;
bool        gRelayout      = false;
bool        gResending     = false;

void saveOffers(ClientNetworkHandler* net, NetworkIdentifier const& source, UpdateTradePacketPayload const& p) {
    gSaved.net          = net;
    gSaved.source.reset();
    gSaved.source.emplace(source);
    gSaved.containerId  = p.mContainerId;
    gSaved.type         = p.mType;
    gSaved.displayName  = p.mDisplayName.get();
    gSaved.size         = p.mSize;
    gSaved.traderTier   = p.mTraderTier;
    gSaved.entity       = p.mEntityUniqueID.get();
    gSaved.lastPlayer   = p.mLastTradingPlayer.get();
    gSaved.data         = p.mData->clone();
    gSaved.useNewScreen = p.mUseNewTradeScreen;
    gSaved.economy      = p.mUsingEconomyTrade;
}

// Hands the saved list to the game (again).
bool replayOffers() {
    if (!gSaved.net || !gSaved.data || !gSaved.source) return false;
    auto packet = MinecraftPackets::createPacket(MinecraftPacketIds::UpdateTrade);
    if (!packet) return false;
    auto& p                    = static_cast<UpdateTradePacket&>(*packet);
    auto& payload              = static_cast<UpdateTradePacketPayload&>(p);
    payload.mContainerId       = gSaved.containerId;
    payload.mType              = gSaved.type;
    payload.mDisplayName       = gSaved.displayName;
    payload.mSize              = gSaved.size;
    payload.mTraderTier        = gSaved.traderTier;
    payload.mEntityUniqueID    = gSaved.entity;
    payload.mLastTradingPlayer = gSaved.lastPlayer;
    payload.mData->deepCopy(*gSaved.data);
    payload.mUseNewTradeScreen = gSaved.useNewScreen;
    payload.mUsingEconomyTrade = gSaved.economy;
    gResending                 = true;
    gSaved.net->handle(*gSaved.source, p);
    gResending = false;
    return true;
}

// ---------------------------------------------------------------------------
// autoVillagerTradeFavorites without a screen. The trade list is taken when it
// arrives, so the game opens nothing; every favorite is traded as often as the
// stock, the ingredients and the room allow with one request per stack of
// results, and the villager is left again.
// ---------------------------------------------------------------------------

struct Offer {
    TradeType type;
    ItemStack buy[2], sell;
    int       price[2] = {0, 0};
    int       netId = 0, left = 0;
    bool      locked = false;
};

struct SilentTrade {
    bool                            active = false;
    long long                       villager = 0, begun = 0;
    int                             trades = 0;
    std::shared_ptr<request::Batch> batch;
    std::vector<struct Offer>       offers; // the favorites, in their order
    int                             packets = 0;
} gSilent;
// The server refuses a request that puts items onto a slot an unanswered request
// changed, and every trade adds to the same stacks: one at a time, each sent as
// soon as the one before is answered.
constexpr int kRequestsPerPacket = 1;
int gSilentRefused = 0; // in a row by this world's server: after two the hidden screen trades

int numberIn(CompoundTag const& tag, std::string_view key, int fallback) {
    auto const* t = tag.get(key);
    return t ? tagNumber(t) : fallback;
}

std::vector<Offer> readOffers(CompoundTag const& data, int tier) {
    std::vector<Offer> out;
    auto const*        tag = data.get("Recipes");
    if (!tag || tag->getId() != Tag::Type::List) return out;
    for (auto const& entry : static_cast<ListTag const&>(*tag)) {
        if (!entry || entry->getId() != Tag::Type::Compound) continue;
        auto const& recipe = static_cast<CompoundTag const&>(*entry);
        Offer       o;
        auto        item = [&](std::string_view key, ItemStack& to) {
            auto const* t = recipe.get(key);
            if (t && t->getId() == Tag::Type::Compound) to = ItemStack::fromTag(static_cast<CompoundTag const&>(*t));
        };
        item("buyA", o.buy[0]);
        item("buyB", o.buy[1]);
        item("sell", o.sell);
        // the price of today: demand and discounts included
        o.price[0] = o.buy[0].isNull() ? 0 : std::max(1, numberIn(recipe, "buyCountA", o.buy[0].mCount));
        o.price[1] = o.buy[1].isNull() ? 0 : std::max(1, numberIn(recipe, "buyCountB", o.buy[1].mCount));
        o.netId    = numberIn(recipe, "netId", 0);
        o.left     = numberIn(recipe, "maxUses", 0) - numberIn(recipe, "uses", 0);
        o.locked   = numberIn(recipe, "tier", 0) > tier;
        o.type     = typeOf(recipe);
        out.push_back(std::move(o));
    }
    return out;
}

// Queues one request of this trade; returns how many trades it makes.
int queueTrade(request::Batch& batch, Offer const& offer) {
    if (offer.netId == 0 || offer.sell.isNull() || !offer.price[0]) return 0;
    auto      sell    = request::identOf(offer.sell);
    int const perSell = std::max<int>(1, offer.sell.mCount), maxSell = offer.sell.getMaxStackSize();
    int       n       = std::min({offer.left, maxSell / perSell, 255});

    ItemKey keys[2];
    auto    pays = [&](int k, int slot) {
        auto const* c = batch.at(request::player(slot));
        return c && c->stack && inv::matches(*c->stack, keys[k]) ? c->count : 0;
    };
    for (int k = 0; k < 2; ++k) {
        if (!offer.price[k]) continue;
        keys[k]  = inv::keyOf(offer.buy[k], ItemKey::Data::PlainOrSame);
        int have = 0;
        for (int i = 0; i < 36; ++i) have += pays(k, i);
        // both ingredients the same item: they share the stock
        bool shared = k == 1 && keys[0] == keys[1];
        n = std::min({n, have / (offer.price[k] + (shared ? offer.price[0] : 0)), static_cast<int>(offer.buy[k].getMaxStackSize()) / offer.price[k]});
    }
    if (n <= 0) return 0;

    // room for the results, counting the slots the payment empties
    std::map<int, int> left;
    for (int k = 0; k < 2; ++k) {
        int want = offer.price[k] * n;
        for (int i = 0; i < 36 && want > 0; ++i) {
            int have = pays(k, i);
            if (!have) continue;
            if (!left.contains(i)) left[i] = have;
            int take = std::min(left[i], want);
            left[i] -= take;
            want    -= take;
        }
    }
    int room = 0;
    for (int i = 0; i < 36; ++i) {
        auto const* c = batch.at(request::player(i));
        if (!c || (left.contains(i) && left[i] == 0)) room += maxSell;
        else if (c->ident == sell) room += std::max(0, maxSell - c->count);
    }
    n = std::min(n, room / perSell);
    if (n <= 0) return 0;

    batch.begin();
    std::vector<std::pair<request::Loc, int>> consume;
    for (int k = 0; k < 2; ++k) {
        int want = offer.price[k] * n;
        if (!want) continue;
        consume.emplace_back(request::tradeInput(k), want);
        for (int i = 0; i < 36 && want > 0; ++i) {
            int take = std::min(want, pays(k, i));
            if (take > 0 && !batch.place(request::player(i), request::tradeInput(k), take)) return -1;
            want -= take;
        }
    }
    if (!batch.trade(offer.netId, n, consume, offer.sell)) return -1;
    for (int pass = 0; pass < 2; ++pass) { // onto the same item first, then into empty slots
        for (int i = 0; i < 36; ++i) {
            auto const* made = batch.at(request::created());
            if (!made) break;
            auto const* there = batch.at(request::player(i));
            if (pass == 0 ? !there || !(there->ident == made->ident) || there->count >= made->max : there != nullptr) continue;
            if (!batch.place(request::created(), request::player(i), std::min(made->count, made->max - (there ? there->count : 0)))) return -1;
        }
    }
    return batch.at(request::created()) ? -1 : n;
}

std::string traderName() {
    std::string name = gSaved.displayName;
    try {
        if (!name.empty()) name = getI18n().get(name, nullptr);
    } catch (...) {}
    return name.empty() ? std::string("this villager") : name;
}

void leaveSilently(char const* why) {
    ItemScrollerMod::getInstance().getSelf().getLogger().info(
        "autoVillagerTradeFavorites: {} trades in {} packets without a screen ({}, {} ms)", gSilent.trades, gSilent.packets, why, nowMs() - gSilent.begun
    );
    gSilent = {};
    request::closeContainer(gSaved.containerId, gSaved.type);
}

// Sends the next packet of trades, or leaves when there is nothing more to trade.
// False = it cannot be done this way.
bool sendTrades() {
    auto& logger = ItemScrollerMod::getInstance().getSelf().getLogger();
    int   trades = 0;
    for (auto& o : gSilent.offers) {
        while (o.left > 0 && gSilent.batch->requests() < kRequestsPerPacket) {
            int n = queueTrade(*gSilent.batch, o);
            if (n < 0) {
                logger.warn("autoVillagerTradeFavorites: could not build the request, using the screen");
                return false;
            }
            if (n == 0) break;
            o.left -= n;
            trades += n;
        }
    }
    if (trades == 0) {
        leaveSilently("done");
        return true;
    }
    ++gSilent.packets;
    return gSilent.batch->send([trades](request::Result const& r) {
        if (!gSilent.active) return;
        if (r.ok) {
            gSilentRefused  = 0;
            gSilent.trades += trades;
            if (sendTrades()) return;
        } else {
            ++gSilentRefused;
            ItemScrollerMod::getInstance().getSelf().getLogger().warn("autoVillagerTradeFavorites: refused ({}), using the screen", r.code);
        }
        gSilent = {};
        replayOffers(); // the villager is still open on the server
    });
}

// The saved list just arrived: trade without a screen. False = let the game open it.
bool tradeSilently() {
    auto& logger = ItemScrollerMod::getInstance().getSelf().getLogger();
    if (gSilent.active && gSilent.villager == gSaved.entity.rawID) return true; // the list again, after our trades
    if (gSilentRefused >= 2 || !gSaved.data || !gSaved.useNewScreen) return false;
    auto  client = ll::service::getClientInstance();
    auto* player = client ? client->getLocalPlayer() : nullptr;
    if (!player || !client->getTopScreenName().starts_with("hud_screen")) return false;
    inv::RegistryScope registry;
    bool               global = false;
    auto const*        types  = favoriteTypes(gSaved.entity.rawID, global);
    auto               offers = readOffers(*gSaved.data, gSaved.traderTier);
    std::vector<Offer*> picked;
    if (types) {
        for (auto const& t : *types) {
            for (auto& o : offers) {
                if (!matches(t, o.type) || std::find(picked.begin(), picked.end(), &o) != picked.end()) continue;
                picked.push_back(&o);
                break;
            }
        }
    }
    gSilent          = {};
    gSilent.active   = true;
    gSilent.villager = gSaved.entity.rawID;
    gSilent.begun    = nowMs();
    if (picked.empty()) {
        tweaks::actionbar(lang::tr("itemscroller.message.no_favorite", {traderName()}));
        leaveSilently("no favorite");
        return true;
    }
    for (auto* o : picked) {
        if (!o->locked) gSilent.offers.push_back(std::move(*o));
    }
    gSilent.batch = std::make_shared<request::Batch>();
    gSilent.batch->loadPlayer(*player);
    tweaks::actionbar(lang::tr("itemscroller.message.trade_triggered", {traderName()}));
    if (sendTrades()) return true;
    gSilent = {};
    return false;
}

LL_TYPE_INSTANCE_HOOK(
    TradeOffersHook,
    ll::memory::HookPriority::Normal,
    ClientNetworkHandler,
    &ClientNetworkHandler::$handle,
    void,
    NetworkIdentifier const& source,
    UpdateTradePacket const& packet
) {
    try {
        auto& payload = const_cast<UpdateTradePacketPayload&>(static_cast<UpdateTradePacketPayload const&>(packet));
        if (!gResending) {
            saveOffers(this, source, payload);
            if (on(opt::modMainToggle) && on(opt::enableVillagerTradeFeatures) && on(opt::autoVillagerTradeFavorites) && tradeSilently()) return;
        }
        if (on(opt::modMainToggle) && on(opt::enableVillagerTradeFeatures)) sortFavoritesFirst(payload);
    } catch (...) {}
    origin(source, packet);
    ++gFavoritesVersion;
}

bool gHookInstalled   = false;
bool gOffersInstalled = false;

} // namespace

void onWorldJoin(std::string const& worldName) {
    gWorld         = worldName;
    gSilent        = {};
    gSilentRefused = 0;
    load();
}

void onWorldLeave() {
    save();
    cancel();
}

void save() {
    if (!gDirty) return;
    try {
        nlohmann::json j;
        auto&          vs = j["VillagerData"] = nlohmann::json::array();
        for (auto const& [id, d] : gVillagers) {
            if (d.favorites.empty() && d.listPosition == 0) continue;
            auto favs = nlohmann::json::array();
            for (auto const& t : d.favorites) favs.push_back(toJson(t));
            vs.push_back({{"UUID", id}, {"ListPosition", d.listPosition}, {"Favorites", favs}});
        }
        auto& gs = j["GlobalFavorites"] = nlohmann::json::array();
        for (auto const& t : gGlobal) gs.push_back(toJson(t));
        std::filesystem::create_directories(configDir());
        std::ofstream out(dataPath());
        out << j.dump(2);
        gDirty = false;
    } catch (...) {}
}

bool isTradeScreen(ContainerManagerController& mgr) {
    return mgr.getContainerType() == SharedTypes::Legacy::ContainerType::Trade && inv::has(mgr, inv::kTradeOut);
}

void middleClickRow(Ctx& ctx, int tier, int row, bool global) {
    auto  model  = modelOf(ctx.mgr);
    auto* offers = offersOf(ctx.screen);
    if (!model || !offers) return;
    int index = model->getTradeIndex(tier, row);
    if (index < 0 || index >= static_cast<int>(offers->size())) return;
    auto  t    = typeOf((*offers)[static_cast<size_t>(index)]);
    auto& list = global ? gGlobal : gVillagers[villagerId(ctx)].favorites;
    auto  it   = std::find_if(list.begin(), list.end(), [&](TradeType const& f) { return matches(f, t); });
    if (it == list.end()) list.push_back(t);
    else list.erase(it);
    markDirty();
    gResendPending = true;
}

void rightClickRow(Ctx& ctx, int tier, int row) {
    auto model = modelOf(ctx.mgr);
    if (!model) return;
    queueTradeEverything(ctx, model->getTradeIndex(tier, row), tier, row);
}

void tradeAllFavorites(Ctx& ctx) {
    auto* offers = offersOf(ctx.screen);
    if (!offers) return;
    for (int index : favoritesFor(ctx, *offers).indices) queueTradeEverything(ctx, index);
}

// InventoryUtils.tryMoveItemsVillager
void scrollOverOutput(Ctx& ctx, bool moveToOther, bool modStack) {
    Slot out{inv::kTradeOut, 0};
    if (moveToOther) {
        if (auto const* o = inv::stackAt(ctx.mgr, out)) {
            inv::autoPlace(ctx, out, o->mCount); // one trade (shift-click / one set)
        } else if (modStack) {
            clearInputSlots(ctx);
        }
        return;
    }
    // tryMoveItemsToMerchantBuySlots
    auto  model  = modelOf(ctx.mgr);
    auto* offers = offersOf(ctx.screen);
    if (!model || !offers) return;
    int sel = model->mSelectedTrade;
    if (sel < 0 || sel >= static_cast<int>(offers->size())) return;
    auto const& r       = (*offers)[static_cast<size_t>(sel)];
    auto        players = inv::playerCollections(ctx.mgr);
    std::pair<char const*, ItemInstance const*> buys[] = {{inv::kTradeIn1, &r.mBuyA.get()}, {inv::kTradeIn2, &r.mBuyB.get()}};
    for (auto const& [name, buy] : buys) {
        Slot slot{name, 0};
        auto key = inv::keyOf(*buy);
        if (auto const* s = inv::stackAt(ctx.mgr, slot); s && (key.empty() || !inv::matches(*s, key))) {
            inv::autoPlace(ctx, slot, s->mCount);
        }
        if (key.empty()) continue;
        int want = modStack ? static_cast<int>(buy->getMaxStackSize()) - inv::countOf(ctx.mgr, slot) : 1;
        if (want > 0) inv::pullInto(ctx, slot, key, want, players, 64);
    }
}

namespace {
// TweakerMore autoVillagerTradeFavorites (MerchantAutoFavoritesTrader)
ContainerScreenController* gAutoScreen = nullptr;
enum class Auto { Idle, Waiting, Trading, Closing, Done } gAuto = Auto::Idle;
int gAutoTicks = 0;

// The screen tick runs every frame, so waits are measured in real time.
// Closing a screen within its first frames crashes the game's UI rendering.
constexpr long long kCloseAfterMs = 30; // since the screen opened
constexpr long long kSettleMs     = 10; // since the last trade request (they go out the same frame)
constexpr long long kGiveUpMs     = 5000;
long long           gAutoOpenedAt = 0;

long long autoElapsed() { return nowMs() - gAutoOpenedAt; }

int       gCloseTries = 0;
long long gClosedAt   = 0;

void autoClose(Ctx& ctx) {
    // let the last requests go out first
    if (autoElapsed() < kCloseAfterMs || nowMs() - gLastActionAt < kSettleMs) return;
    // Leave at once. A screen left during its opening transition can stay behind
    // (hidden), so it is left again every 150 ms until it is gone.
    if (gCloseTries > 0 && (nowMs() - gClosedAt < 150 || gCloseTries >= 12)) return;
    if (!tweaks::closeScreen(ctx, false)) return;
    ++gCloseTries;
    gClosedAt = nowMs();
    ItemScrollerMod::getInstance().getSelf().getLogger().info(
        "autoVillagerTradeFavorites: close #{} ({} ms after open, opening transition {})",
        gCloseTries,
        autoElapsed(),
        suppress::entered(&ctx.screen) ? "done" : "running"
    );
}

void autoTrade(Ctx& ctx) {
    if (gAutoScreen != &ctx.screen) {
        gAutoScreen = &ctx.screen;
        gAuto         = on(opt::autoVillagerTradeFavorites) ? Auto::Waiting : Auto::Done;
        gAutoTicks    = 0;
        gAutoOpenedAt = nowMs();
        gCloseTries   = 0;
    }
    ++gAutoTicks;
    switch (gAuto) {
    case Auto::Waiting: {
        // the list has to be laid out before trades can be selected
        auto* offers = offersOf(ctx.screen);
        // trade as soon as the list is laid out; leaving waits for the opening transition
        bool  ready  = offers && !offers->empty();
        if (!ready) {
            if (autoElapsed() < kGiveUpMs) return;
            ItemScrollerMod::getInstance().getSelf().getLogger().info("autoVillagerTradeFavorites: trade list not ready, giving up");
            suppress::reveal(&ctx.screen);
            gAuto = Auto::Done;
            return;
        }
        ItemScrollerMod::getInstance().getSelf().getLogger().info(
            "autoVillagerTradeFavorites: {} offers, {} tiers, {} ms after open",
            offers->size(),
            gRowsPerTier.size(),
            autoElapsed()
        );
        auto favs = offers ? favoritesFor(ctx, *offers) : Favorites{};
        if (favs.indices.empty()) {
            tweaks::actionbar(lang::tr("itemscroller.message.no_favorite", {traderName()}));
            gAuto = Auto::Closing;
            return;
        }
        tweaks::actionbar(lang::tr("itemscroller.message.trade_triggered", {traderName()}));
        tradeAllFavorites(ctx);
        gAuto = Auto::Trading;
        return;
    }
    case Auto::Trading:
        if (!gJobs.empty()) return;
        gAuto = Auto::Closing;
        return;
    case Auto::Closing:
        autoClose(ctx);
        return;
    default:
        return;
    }
}
} // namespace

// Feed the saved list through the game's handler again; the hook re-sorts it.
void resendOffers(Ctx& ctx) {
    gResendPending = false;
    if (!gSaved.net || !gSaved.data || !gSaved.source || gSaved.entity.rawID != villagerId(ctx)) return;
    try {
        gJobs.clear();
        if (!replayOffers()) return;
        // The screen sized its rows per tier when it opened; with favorites moved
        // between tiers the counts change, so update them and rebuild the rows.
        if (auto* offers = offersOf(ctx.screen)) {
            std::vector<int> counts;
            for (auto const& r : *offers) {
                int tier = std::max(0, static_cast<int>(r.mTier));
                if (tier >= static_cast<int>(counts.size())) counts.resize(static_cast<size_t>(tier) + 1, 0);
                ++counts[static_cast<size_t>(tier)];
            }
            auto& tiers = static_cast<Trade2ScreenController&>(ctx.screen).mNumberOfTradesByTier.get();
            if (counts.size() < tiers.size()) counts.resize(tiers.size(), 0);
            tiers     = std::move(counts);
            gRelayout = true;
        }
    } catch (...) {
        gResending = false;
    }
}

int tick(Ctx& ctx, int budget) {
    if (!isTradeScreen(ctx.mgr)) {
        cancel();
        return 0;
    }
    if (gResendPending) resendOffers(ctx);
    if (on(opt::enableVillagerTradeFeatures)) autoTrade(ctx);
    if (gJobs.empty() || budget <= 0) return 0;
    // one request per frame: the game predicts the result at once, so trades run
    // back to back (the screen tick runs every frame)
    while (!gJobs.empty()) {
        if (step(ctx)) {
            gLastActionAt = nowMs();
            return 1;
        }
    }
    return 0;
}

bool busy() { return !gJobs.empty(); }

void screenGone(ContainerScreenController const* screen) {
    if (screen && gAutoScreen == screen) gAutoScreen = nullptr;
}

bool takeRelayoutRequest() { return std::exchange(gRelayout, false); }

void setRowLayout(std::vector<int> rowsPerTier) {
    gLayoutStable = rowsPerTier == gRowsPerTier && !rowsPerTier.empty() ? gLayoutStable + 1 : 0;
    gRowsPerTier  = std::move(rowsPerTier);
}

void cancel() {
    gJobs.clear();
    gLastActionAt = 0;
    gRowsPerTier.clear();
    gLayoutStable = 0;
}

int favoriteMark(Ctx& ctx, int tier, int row) {
    auto  model  = modelOf(ctx.mgr);
    auto* offers = offersOf(ctx.screen);
    if (!model || !offers) return 0;
    int  index = model->getTradeIndex(tier, row);
    // asked for every row in every frame: looked up again only after a change
    static struct {
        long long               villager = 0;
        MerchantRecipe const*   first    = nullptr;
        size_t                  size     = 0;
        unsigned                version  = 0;
        bool                    global   = false;
        Favorites               favorites;
    } cache;
    auto villager = villagerId(ctx);
    bool global   = on(opt::villagerTradeUseGlobalFavorites);
    if (cache.villager != villager || cache.first != offers->data() || cache.size != offers->size() || cache.version != gFavoritesVersion
        || cache.global != global) {
        cache = {villager, offers->data(), offers->size(), gFavoritesVersion, global, favoritesFor(ctx, *offers)};
    }
    auto const& favs = cache.favorites;
    if (std::find(favs.indices.begin(), favs.indices.end(), index) == favs.indices.end()) return 0;
    return favs.global ? 2 : 1;
}

bool offerUses(Ctx& ctx, int tier, int row, int& uses, int& maxUses) {
    auto  model  = modelOf(ctx.mgr);
    auto* offers = offersOf(ctx.screen);
    if (!model || !offers) return false;
    int index = model->getTradeIndex(tier, row);
    if (index < 0 || index >= static_cast<int>(offers->size())) return false;
    auto const& r = (*offers)[static_cast<size_t>(index)];
    uses          = r.mUses;
    maxUses       = r.mMaxUses;
    return true;
}

bool installHooks() {
    if (!gOffersInstalled) gOffersInstalled = TradeOffersHook::hook(true) == 0;
    if (!gHookInstalled) gHookInstalled = TradeHoverHook::hook(true) == 0;
    if (!gOffersInstalled) {
        ItemScrollerMod::getInstance().getSelf().getLogger().warn("Hook failed: UpdateTradePacket (favorites are not sorted to the top)");
    }
    return gHookInstalled;
}

void uninstallHooks() {
    if (gOffersInstalled && TradeOffersHook::unhook(true)) gOffersInstalled = false;
    if (gHookInstalled && TradeHoverHook::unhook(true)) gHookInstalled = false;
}

} // namespace item_scroller::trading
