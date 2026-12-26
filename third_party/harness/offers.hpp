/* SPDX-License-Identifier: MIT
 * C++20 helper for harness/offers.h.
 *
 * Provider:
 *     client.setResource("mymod:tex/textures/blocks/stone.png", HARNESS_TYPE_PNG, png);
 *     harness::publishOffer(client, "mymod:offer/block-textures", HARNESS_CONTRACT_BLOCK_TEXTURES,
 *                           "mymod:tex/", {"textures/blocks/stone.png"});
 *
 * Consumer:
 *     harness::OfferFinder finder;
 *     finder.start(client, HARNESS_CONTRACT_BLOCK_TEXTURES, [&] {
 *         for (auto const& [item, resource] : finder.resolve())
 *             if (auto png = client.acquireResource(resource.c_str())) use(item, png.asStringView());
 *     });
 */
#pragma once

#include "harness.hpp"
#include "offers.h"

#include <charconv>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace harness {

struct Offer {
    std::string              name;
    std::string              prefix;
    int32_t                  priority{};
    std::vector<std::string> items;
    uint64_t                 revision{};
};

/* Reads the text of an offer; nullopt when it breaks the rules. */
inline std::optional<Offer> parseOffer(std::string_view name, std::string_view text) {
    Offer              offer;
    HarnessOfferReader reader{text.data(), text.data() + text.size()};
    HarnessOfferLine   line{};
    offer.name = name;
    while (Harness_NextOfferLine(&reader, &line)) {
        std::string_view value(line.value, line.valueSize);
        if (Harness_OfferKeyIs(&line, "prefix")) {
            if (!offer.prefix.empty()) return std::nullopt;
            offer.prefix = value;
        } else if (Harness_OfferKeyIs(&line, "priority")) {
            auto [end, error] = std::from_chars(value.data(), value.data() + value.size(), offer.priority);
            if (error != std::errc{} || end != value.data() + value.size()) return std::nullopt;
        } else if (Harness_OfferKeyIs(&line, "item")) {
            offer.items.emplace_back(value);
        }
    }
    /* Both names start with "<namespace>:". */
    auto colon = name.find(':');
    if (colon == name.npos || !std::string_view(offer.prefix).starts_with(name.substr(0, colon + 1))) return std::nullopt;
    return offer;
}

/* Creates or replaces an offer. The items must already be available. */
inline HarnessStatus publishOffer(
    Client const&                   client,
    char const*                     name,
    char const*                     contract,
    std::string_view                prefix,
    std::vector<std::string> const& items,
    int32_t                         priority = 0
) {
    std::string text = "prefix " + std::string(prefix) + "\npriority " + std::to_string(priority) + "\n";
    for (auto const& item : items) {
        if (item.empty() || item.find_first_of("\r\n") != item.npos) return HARNESS_E_ARGUMENT;
        text += "item " + item + "\n";
    }
    if (!parseOffer(name ? name : "", text)) return HARNESS_E_ARGUMENT;
    return client.setResource(name, contract, text);
}

/* Follows every offer of one contract, whichever mod it comes from and whether
 * it was there before start() or not. */
class OfferFinder {
public:
    OfferFinder() = default;
    ~OfferFinder() { stop(); }
    OfferFinder(OfferFinder const&)            = delete;
    OfferFinder& operator=(OfferFinder const&) = delete;

    /* onChanged runs after every change, and once from start() when there are
     * offers already. It runs on the thread that made the change, or on the
     * game's main thread with onMainThread; then call stop() on the main
     * thread too. The client must outlive this. */
    void start(Client& client, std::string contract, std::function<void()> onChanged, bool onMainThread = false) {
        stop();
        mClient        = &client;
        mStarted       = std::make_shared<int>();
        mContract      = std::move(contract);
        mOnChanged     = std::move(onChanged);
        uint32_t flags = onMainThread ? HARNESS_SUB_ON_MAIN_THREAD : 0;
        auto     check = [this](HarnessEvent const& event, HarnessEventCtx*) {
            if (event.data && refresh(static_cast<char const*>(event.data)) && mOnChanged) mOnChanged();
        };
        /* Listen first, then look, so that nothing falls in between. */
        mChanged = client.onScoped(HARNESS_EVENT_RESOURCE_CHANGED, check, 0, flags);
        mRemoved = client.onScoped(HARNESS_EVENT_RESOURCE_REMOVED, check, 0, flags);
        bool any = false;
        for (auto const& resource : client.readResources())
            if (resource.type == mContract) any |= refresh(resource.name);
        if (!any || !mOnChanged) return;
        if (!onMainThread || client.isMainThread()) mOnChanged();
        else client.runOnMainThread([started = std::weak_ptr(mStarted), call = mOnChanged] {
            if (started.lock()) call(); /* not after stop() */
        });
    }
    void stop() {
        mChanged.reset();
        mRemoved.reset();
        std::lock_guard lock(mMutex);
        mOffers.clear();
        mStarted.reset();
        mClient = nullptr;
    }

    /* The offers, sorted by name. */
    std::vector<Offer> offers() const {
        std::lock_guard    lock(mMutex);
        std::vector<Offer> out;
        for (auto const& [name, offer] : mOffers) out.push_back(offer);
        return out;
    }
    /* Item -> full resource name of the offer that wins it. */
    std::map<std::string, std::string> resolve() const {
        std::lock_guard                      lock(mMutex);
        std::map<std::string, Offer const*> winners;
        for (auto const& [name, offer] : mOffers)
            for (auto const& item : offer.items) {
                auto& winner = winners[item];
                if (!winner || offer.priority > winner->priority) winner = &offer; /* a tie keeps the first name */
            }
        std::map<std::string, std::string> out;
        for (auto const& [item, offer] : winners) out.emplace(item, offer->prefix + item);
        return out;
    }

private:
    /* Brings one name up to date; true when the offers changed. Locked as a
     * whole, so that two threads cannot store an older state over a newer. */
    bool refresh(std::string const& name) {
        std::lock_guard lock(mMutex);
        if (!mClient) return false;
        /* Offers are never made on demand, so do not ask the providers. */
        Resource resource;
        if (mClient->resourceRevision(name.c_str()) != 0) resource = mClient->acquireResource(name.c_str());
        auto known = mOffers.find(name);
        if (resource && resource.type() == mContract) {
            if (known != mOffers.end() && known->second.revision == resource.revision()) return false;
            if (auto offer = parseOffer(name, resource.asStringView())) {
                offer->revision = resource.revision();
                mOffers.insert_or_assign(name, std::move(*offer));
                return true;
            }
            mClient->logWarn(("Ignored a malformed offer: " + name).c_str());
        }
        if (known == mOffers.end()) return false;
        mOffers.erase(known);
        return true;
    }

    Client*                      mClient{};
    std::shared_ptr<int>         mStarted; /* gone after stop() */
    std::string                  mContract;
    std::function<void()>        mOnChanged;
    mutable std::recursive_mutex mMutex;
    std::map<std::string, Offer> mOffers;
    ScopedRegistration           mChanged;
    ScopedRegistration           mRemoved;
};

} // namespace harness
