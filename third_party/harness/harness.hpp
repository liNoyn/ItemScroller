/* SPDX-License-Identifier: MIT
 * Header-only C++20 wrapper over the Harness C11 ABI.
 */
#pragma once

#include "conventions.h"
#include "harness.h"

#include <atomic>
#include <cstdint>
#include <cstring>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

namespace harness {

namespace detail {

struct CallbackState {
    uint32_t                           depth{0};
    std::vector<std::shared_ptr<void>> deferred;
};

inline CallbackState& threadCallbackState() {
    thread_local CallbackState state;
    return state;
}

/* Keeps removed std::function closures alive until the outermost wrapper
 * callback on the current thread returns, preventing UAF on self-removal. */
struct CallbackScope {
    CallbackScope() noexcept { ++threadCallbackState().depth; }
    ~CallbackScope() {
        auto& st = threadCallbackState();
        if (--st.depth == 0 && !st.deferred.empty()) {
            std::vector<std::shared_ptr<void>> toDrop;
            toDrop.swap(st.deferred);
        }
    }
    CallbackScope(CallbackScope const&)            = delete;
    CallbackScope& operator=(CallbackScope const&) = delete;
};

inline void releaseStorage(std::shared_ptr<void>&& storage) {
    if (!storage) return;
    auto& st = threadCallbackState();
    if (st.depth > 0) {
        st.deferred.push_back(std::move(storage));
    }
}

} // namespace detail

/* ---- Snapshots ---------------------------------------------------------- */

struct ModSnapshot {
    std::string name;
    std::string version;
    std::string nameSpace;
};

struct ResourceSnapshot {
    std::string name;
    std::string type;
    uint64_t    size{};
    uint64_t    revision{};
};

struct ServiceSnapshot {
    std::string name;
    std::string owner;
    uint32_t    version{};
};

struct HudLineSnapshot {
    std::string name;
    std::string group;
    std::string text;
    uint32_t    color{};
    int32_t     order{};
};

struct KeySnapshot {
    std::string name;
    std::string label;
    std::string keys;
    uint32_t    conflicts{};
    uint32_t    contexts{};
};

struct SettingSnapshot {
    std::string              name;
    std::string              tab;
    std::string              label;
    std::string              tooltip;
    uint32_t                 type{};
    uint32_t                 flags{};
    double                   min{};
    double                   max{};
    double                   step{};
    std::vector<std::string> choices;
};

/* ---- RAII handles ------------------------------------------------------- */

class Resource {
public:
    Resource() = default;
    Resource(HarnessApi const* api, HarnessResource res) noexcept : mApi(api), mRes(res) {}
    ~Resource() { reset(); }

    Resource(Resource const&)            = delete;
    Resource& operator=(Resource const&) = delete;

    Resource(Resource&& other) noexcept : mApi(other.mApi), mRes(other.mRes) {
        other.mApi        = nullptr;
        other.mRes.handle = nullptr;
    }
    Resource& operator=(Resource&& other) noexcept {
        if (this != &other) {
            reset();
            mApi              = other.mApi;
            mRes              = other.mRes;
            other.mApi        = nullptr;
            other.mRes.handle = nullptr;
        }
        return *this;
    }

    explicit operator bool() const noexcept { return mApi != nullptr && mRes.handle != nullptr; }

    void const*                data() const noexcept { return mRes.data; }
    uint64_t                   size() const noexcept { return mRes.size; }
    std::span<std::byte const> bytes() const noexcept {
        return {static_cast<std::byte const*>(mRes.data), static_cast<size_t>(mRes.size)};
    }
    std::string_view asStringView() const noexcept {
        if (!mRes.data || mRes.size == 0) return {};
        return {static_cast<char const*>(mRes.data), static_cast<size_t>(mRes.size)};
    }
    template <typename T>
        requires std::is_trivially_copyable_v<T>
    std::optional<T> asPod() const noexcept {
        if (!mRes.data || mRes.size != sizeof(T)) return std::nullopt;
        T out{};
        std::memcpy(&out, mRes.data, sizeof(T));
        return out;
    }
    std::string_view type() const noexcept { return mRes.type ? mRes.type : ""; }
    uint64_t         revision() const noexcept { return mRes.revision; }

    void reset() noexcept {
        if (mApi && mRes.handle) {
            mApi->releaseResource(&mRes);
        }
        mApi        = nullptr;
        mRes.handle = nullptr;
    }

private:
    HarnessApi const* mApi{};
    HarnessResource   mRes{};
};

class DispatchResult {
public:
    DispatchResult() = default;
    DispatchResult(HarnessApi const* api, HarnessDispatchResult res, HarnessStatus status = HARNESS_OK) noexcept
        : mApi(api), mRes(res), mStatus(status) {}
    ~DispatchResult() { reset(); }

    DispatchResult(DispatchResult const&)            = delete;
    DispatchResult& operator=(DispatchResult const&) = delete;

    DispatchResult(DispatchResult&& other) noexcept : mApi(other.mApi), mRes(other.mRes), mStatus(other.mStatus) {
        other.mApi        = nullptr;
        other.mRes.handle = nullptr;
    }
    DispatchResult& operator=(DispatchResult&& other) noexcept {
        if (this != &other) {
            reset();
            mApi              = other.mApi;
            mRes              = other.mRes;
            mStatus           = other.mStatus;
            other.mApi        = nullptr;
            other.mRes.handle = nullptr;
        }
        return *this;
    }

    /* HARNESS_OK, HARNESS_E_CANCELLED, or why the event was not sent at all. */
    HarnessStatus status() const noexcept { return mStatus; }
    bool        cancelled() const noexcept { return mRes.cancelled != 0; }
    bool        modified() const noexcept { return mRes.modified != 0; }
    void const* data() const noexcept { return mRes.data; }
    uint32_t    size() const noexcept { return mRes.size; }

    std::span<std::byte const> bytes() const noexcept {
        return {static_cast<std::byte const*>(mRes.data), static_cast<size_t>(mRes.size)};
    }
    std::string_view asStringView() const noexcept {
        if (!mRes.data || mRes.size == 0) return {};
        return {static_cast<char const*>(mRes.data), static_cast<size_t>(mRes.size)};
    }
    template <typename T>
        requires std::is_trivially_copyable_v<T>
    std::optional<T> asPod() const noexcept {
        if (!mRes.data || mRes.size != sizeof(T)) return std::nullopt;
        T out{};
        std::memcpy(&out, mRes.data, sizeof(T));
        return out;
    }

    void reset() noexcept {
        if (mApi && mRes.handle) {
            mApi->releaseDispatchResult(&mRes);
        }
        mApi        = nullptr;
        mRes.handle = nullptr;
    }

private:
    HarnessApi const*     mApi{};
    HarnessDispatchResult mRes{};
    HarnessStatus         mStatus{HARNESS_E_MOD};
};

template <typename T>
class ServiceLease {
public:
    ServiceLease() = default;
    ServiceLease(HarnessApi const* api, HarnessServiceLease lease) noexcept : mApi(api), mLease(lease) {}
    ~ServiceLease() { reset(); }

    ServiceLease(ServiceLease const&)            = delete;
    ServiceLease& operator=(ServiceLease const&) = delete;

    ServiceLease(ServiceLease&& other) noexcept : mApi(other.mApi), mLease(other.mLease) {
        other.mApi          = nullptr;
        other.mLease.handle = nullptr;
        other.mLease.table  = nullptr;
    }
    ServiceLease& operator=(ServiceLease&& other) noexcept {
        if (this != &other) {
            reset();
            mApi                = other.mApi;
            mLease              = other.mLease;
            other.mApi          = nullptr;
            other.mLease.handle = nullptr;
            other.mLease.table  = nullptr;
        }
        return *this;
    }

    explicit operator bool() const noexcept {
        return mApi != nullptr && mLease.handle != nullptr && mLease.table != nullptr;
    }
    T const* get() const noexcept { return static_cast<T const*>(mLease.table); }
    T const* operator->() const noexcept { return get(); }
    uint32_t version() const noexcept { return mLease.version; }

    void reset() noexcept {
        if (mApi && mLease.handle) {
            mApi->releaseService(&mLease);
        }
        mApi           = nullptr;
        mLease.handle  = nullptr;
        mLease.table   = nullptr;
        mLease.version = 0;
    }

private:
    HarnessApi const*   mApi{};
    HarnessServiceLease mLease{};
};

class EventContext {
public:
    EventContext(HarnessApi const* api, HarnessEventCtx* ctx) noexcept : mApi(api), mCtx(ctx) {}

    explicit operator bool() const noexcept { return mApi != nullptr && mCtx != nullptr; }
    HarnessEventCtx* raw() const noexcept { return mCtx; }

    HarnessStatus cancel() const noexcept {
        return (mApi && mCtx) ? mApi->cancelEvent(mCtx) : HARNESS_E_ARGUMENT;
    }

    HarnessStatus rewrite(void const* data, uint32_t size) const noexcept {
        return (mApi && mCtx) ? mApi->rewriteEvent(mCtx, data, size) : HARNESS_E_ARGUMENT;
    }

    HarnessStatus rewrite(std::string_view text) const noexcept {
        return rewrite(text.data(), static_cast<uint32_t>(text.size()));
    }

    template <typename T>
        requires std::is_trivially_copyable_v<T>
    HarnessStatus rewritePod(T const& value) const noexcept {
        return rewrite(&value, static_cast<uint32_t>(sizeof(T)));
    }

private:
    HarnessApi const* mApi{};
    HarnessEventCtx*  mCtx{};
};

/* ---- Client ------------------------------------------------------------- */

class Client;

class ScopedRegistration {
public:
    ScopedRegistration() = default;
    ScopedRegistration(Client* client, HarnessId id) noexcept : mClient(client), mId(id) {}
    ~ScopedRegistration();

    ScopedRegistration(ScopedRegistration const&)            = delete;
    ScopedRegistration& operator=(ScopedRegistration const&) = delete;

    ScopedRegistration(ScopedRegistration&& other) noexcept : mClient(other.mClient), mId(other.mId) {
        other.mClient = nullptr;
        other.mId     = 0;
    }
    ScopedRegistration& operator=(ScopedRegistration&& other) noexcept;

    explicit operator bool() const noexcept { return mClient != nullptr && mId != 0; }
    HarnessId id() const noexcept { return mId; }
    void      reset();
    HarnessId release() noexcept {
        HarnessId out = mId;
        mClient       = nullptr;
        mId           = 0;
        return out;
    }

private:
    Client*   mClient{};
    HarnessId mId{};
};

class Client {
public:
    Client() = default;
    ~Client() { (void)close(); }

    Client(Client const&)            = delete;
    Client& operator=(Client const&) = delete;

    bool connect(char const* name, char const* version, uint32_t minVersion = 1u) {
        return connectWith(Harness_Find(minVersion), name, version);
    }

    bool connectWith(HarnessApi const* api, char const* name, char const* version) {
        (void)close();
        if (!api) return false;
        HarnessMod handle = 0;
        if (api->open(name, version, &handle) != HARNESS_OK) return false;
        mApi = api;
        mMod = handle;
        return true;
    }

    HarnessStatus close() {
        HarnessStatus status = HARNESS_OK;
        if (mApi && mMod) {
            status = mApi->close(mMod);
        }
        mApi = nullptr;
        mMod = 0;

        std::unordered_map<HarnessId, std::shared_ptr<void>> owned;
        std::shared_ptr<void>                                onSave;
        std::unordered_map<uint64_t, std::shared_ptr<void>>  tasks;
        {
            std::lock_guard lock(mOwnedMutex);
            owned.swap(mOwnedById);
            onSave.swap(mOwnedOnSave);
            tasks.swap(mPendingTasks);
        }
        for (auto& [id, ptr] : owned) detail::releaseStorage(std::move(ptr));
        detail::releaseStorage(std::move(onSave));
        for (auto& [tok, ptr] : tasks) detail::releaseStorage(std::move(ptr));
        return status;
    }

    explicit operator bool() const noexcept { return mApi != nullptr && mMod != 0; }
    HarnessApi const* api() const noexcept { return mApi; }
    HarnessMod        handle() const noexcept { return mMod; }

    HarnessStatus remove(HarnessId id) {
        if (!*this) return HARNESS_E_MOD;
        HarnessStatus st = mApi->remove(mMod, id);
        if (st == HARNESS_OK || st == HARNESS_E_BUSY) {
            std::shared_ptr<void> removed;
            {
                std::lock_guard lock(mOwnedMutex);
                auto            it = mOwnedById.find(id);
                if (it != mOwnedById.end()) {
                    removed = std::move(it->second);
                    mOwnedById.erase(it);
                }
            }
            detail::releaseStorage(std::move(removed));
        }
        return st;
    }

    /* ---- Logging & Introspection ---------------------------------------- */

    HarnessStatus log(int32_t level, char const* text) const {
        return *this ? mApi->log(mMod, level, text) : HARNESS_E_MOD;
    }
    HarnessStatus logError(char const* text) const { return log(HARNESS_LOG_ERROR, text); }
    HarnessStatus logWarn(char const* text) const { return log(HARNESS_LOG_WARN, text); }
    HarnessStatus logInfo(char const* text) const { return log(HARNESS_LOG_INFO, text); }
    HarnessStatus logDebug(char const* text) const { return log(HARNESS_LOG_DEBUG, text); }

    std::vector<ModSnapshot> readMods() const {
        std::vector<ModSnapshot> out;
        if (!*this) return out;
        mApi->readMods(
            [](void* u, HarnessModInfo const* info) {
                static_cast<std::vector<ModSnapshot>*>(u)->push_back({
                    info->name ? info->name : "",
                    info->version ? info->version : "",
                    info->nameSpace ? info->nameSpace : "",
                });
            },
            &out
        );
        return out;
    }

    std::optional<ModSnapshot> getModInfo(char const* nameOrNamespace) const {
        if (!*this) return std::nullopt;
        std::optional<ModSnapshot> out;
        if (mApi->getModInfo(
                nameOrNamespace,
                [](void* u, HarnessModInfo const* info) {
                    *static_cast<std::optional<ModSnapshot>*>(u) = ModSnapshot{
                        info->name ? info->name : "",
                        info->version ? info->version : "",
                        info->nameSpace ? info->nameSpace : "",
                    };
                },
                &out
            ) != HARNESS_OK) {
            return std::nullopt;
        }
        return out;
    }

    std::optional<HarnessStats> getStats() const {
        if (!*this) return std::nullopt;
        HarnessStats stats = HARNESS_ZERO_INIT(HarnessStats);
        if (mApi->getStats(&stats) != HARNESS_OK) return std::nullopt;
        return stats;
    }

    bool isMainThread() const { return *this && mApi->isMainThread() != 0; }

    HarnessStatus runOnMainThread(std::function<void()> fn) {
        if (!*this) return HARNESS_E_MOD;
        if (!fn) return HARNESS_E_ARGUMENT;
        struct TaskBox {
            Client*               owner;
            uint64_t              token;
            std::function<void()> fn;
        };
        uint64_t token = 0;
        TaskBox* raw   = nullptr;
        {
            std::lock_guard lock(mOwnedMutex);
            token    = ++mNextTaskToken;
            auto box = std::make_shared<TaskBox>(TaskBox{this, token, std::move(fn)});
            raw      = box.get();
            mPendingTasks.emplace(token, std::move(box));
        }
        HarnessStatus st = mApi->runOnMainThread(
            mMod,
            [](void* user) {
                detail::CallbackScope scope;
                auto*                 box = static_cast<TaskBox*>(user);
                std::shared_ptr<void> keepAlive;
                {
                    std::lock_guard lock(box->owner->mOwnedMutex);
                    auto            it = box->owner->mPendingTasks.find(box->token);
                    if (it != box->owner->mPendingTasks.end()) {
                        keepAlive = std::move(it->second);
                        box->owner->mPendingTasks.erase(it);
                    }
                }
                if (box->fn) box->fn();
            },
            raw
        );
        if (st != HARNESS_OK) {
            std::lock_guard lock(mOwnedMutex);
            mPendingTasks.erase(token);
        }
        return st;
    }

    /* ---- Events --------------------------------------------------------- */

    HarnessId on(
        char const*                                                pattern,
        std::function<void(HarnessEvent const&, HarnessEventCtx*)> fn,
        int32_t                                                    priority = 0,
        uint32_t                                                   flags    = 0
    ) {
        if (!*this || !fn) return 0;
        using FnType = std::function<void(HarnessEvent const&, HarnessEventCtx*)>;
        auto holder  = std::make_shared<FnType>(std::move(fn));

        HarnessSubscribeDesc desc = HARNESS_ZERO_INIT(HarnessSubscribeDesc);
        desc.flags                = flags;
        desc.priority             = priority;
        desc.pattern              = pattern;
        desc.callback             = [](void* user, HarnessEvent const* ev, HarnessEventCtx* ctx) {
            detail::CallbackScope scope;
            (*static_cast<FnType*>(user))(*ev, ctx);
        };
        desc.user = holder.get();

        HarnessId id = 0;
        if (mApi->subscribe(mMod, &desc, &id) != HARNESS_OK) return 0;
        trackById(id, std::move(holder));
        return id;
    }

    ScopedRegistration onScoped(
        char const*                                                pattern,
        std::function<void(HarnessEvent const&, HarnessEventCtx*)> fn,
        int32_t                                                    priority = 0,
        uint32_t                                                   flags    = 0
    ) {
        return ScopedRegistration(this, on(pattern, std::move(fn), priority, flags));
    }

    HarnessStatus publish(char const* event, void const* data = nullptr, uint32_t size = 0) const {
        if (!*this) return HARNESS_E_MOD;
        return mApi->publish(mMod, event, data, size);
    }

    HarnessStatus publish(char const* event, std::string_view text) const {
        return publish(event, text.data(), static_cast<uint32_t>(text.size()));
    }

    template <typename T>
        requires std::is_trivially_copyable_v<T>
    HarnessStatus publishPod(char const* event, T const& value) const {
        return publish(event, &value, static_cast<uint32_t>(sizeof(T)));
    }

    DispatchResult dispatch(
        char const* event,
        void const* data  = nullptr,
        uint32_t    size  = 0,
        uint32_t    flags = HARNESS_EVENT_CANCELLABLE | HARNESS_EVENT_MUTABLE
    ) const {
        if (!*this) return {};
        HarnessDispatchReq req = HARNESS_ZERO_INIT(HarnessDispatchReq);
        req.flags              = flags;
        req.name               = event;
        req.data               = data;
        req.size               = size;

        HarnessDispatchResult res = HARNESS_ZERO_INIT(HarnessDispatchResult);
        HarnessStatus status = mApi->dispatchEvent(mMod, &req, &res);
        return DispatchResult(mApi, res, status);
    }

    template <typename T>
        requires std::is_trivially_copyable_v<T>
    DispatchResult dispatchPod(
        char const* event,
        T const&    value,
        uint32_t    flags = HARNESS_EVENT_CANCELLABLE | HARNESS_EVENT_MUTABLE
    ) const {
        return dispatch(event, &value, static_cast<uint32_t>(sizeof(T)), flags);
    }

    /* ---- Resources ------------------------------------------------------ */

    HarnessStatus setResource(char const* name, char const* type, void const* data, uint64_t size) const {
        if (!*this) return HARNESS_E_MOD;
        return mApi->setResource(mMod, name, type, data, size);
    }

    HarnessStatus setResource(char const* name, char const* type, std::string_view text) const {
        return setResource(name, type, text.data(), text.size());
    }

    template <typename T>
        requires std::is_trivially_copyable_v<T>
    HarnessStatus setResourcePod(char const* name, char const* type, T const& value) const {
        return setResource(name, type, &value, sizeof(T));
    }

    HarnessStatus clearResource(char const* name) const {
        if (!*this) return HARNESS_E_MOD;
        return mApi->clearResource(mMod, name);
    }

    HarnessId provideResources(char const* prefix, std::function<void(char const*, HarnessReply*)> fn) {
        if (!*this || !fn) return 0;
        using FnType = std::function<void(char const*, HarnessReply*)>;
        auto      holder = std::make_shared<FnType>(std::move(fn));
        HarnessId id     = 0;
        auto      st     = mApi->provideResources(
            mMod,
            prefix,
            [](void* user, char const* name, HarnessReply* reply) {
                detail::CallbackScope scope;
                (*static_cast<FnType*>(user))(name, reply);
            },
            holder.get(),
            &id
        );
        if (st != HARNESS_OK) return 0;
        trackById(id, std::move(holder));
        return id;
    }

    Resource acquireResource(char const* name) const {
        if (!*this) return {};
        HarnessResource res = HARNESS_ZERO_INIT(HarnessResource);
        if (mApi->acquireResource(name, &res) != HARNESS_OK) return {};
        return Resource(mApi, res);
    }

    uint64_t resourceRevision(char const* name) const {
        return *this ? mApi->resourceRevision(name) : 0;
    }

    std::vector<ResourceSnapshot> readResources(char const* prefix = nullptr) const {
        std::vector<ResourceSnapshot> out;
        if (!*this) return out;
        mApi->readResources(
            prefix,
            [](void* u, HarnessResourceInfo const* info) {
                static_cast<std::vector<ResourceSnapshot>*>(u)->push_back({
                    info->name ? info->name : "",
                    info->type ? info->type : "",
                    info->size,
                    info->revision,
                });
            },
            &out
        );
        return out;
    }

    /* ---- Typed Services ------------------------------------------------- */

    template <typename T>
    HarnessId addService(char const* name, uint32_t version, T const* table) {
        if (!*this) return 0;
        HarnessId id = 0;
        return mApi->addService(mMod, name, version, table, &id) == HARNESS_OK ? id : 0;
    }

    template <typename T>
    T const* getService(char const* name, uint32_t minVersion = 1, uint32_t* outVersion = nullptr) const {
        if (!*this) return nullptr;
        void const* table = nullptr;
        if (mApi->getService(name, minVersion, &table, outVersion) != HARNESS_OK) return nullptr;
        return static_cast<T const*>(table);
    }

    template <typename T>
    ServiceLease<T> acquireService(char const* name, uint32_t minVersion = 1) const {
        if (!*this) return {};
        HarnessServiceLease lease = HARNESS_ZERO_INIT(HarnessServiceLease);
        if (mApi->acquireService(name, minVersion, &lease) != HARNESS_OK) return {};
        return ServiceLease<T>(mApi, lease);
    }

    std::vector<ServiceSnapshot> readServices(char const* prefix = nullptr) const {
        std::vector<ServiceSnapshot> out;
        if (!*this) return out;
        mApi->readServices(
            prefix,
            [](void* u, HarnessServiceInfo const* info) {
                static_cast<std::vector<ServiceSnapshot>*>(u)->push_back({
                    info->name ? info->name : "",
                    info->owner ? info->owner : "",
                    info->version,
                });
            },
            &out
        );
        return out;
    }

    /* ---- HUD ------------------------------------------------------------ */

    HarnessStatus setHudLine(
        char const* name,
        char const* text,
        int32_t     order = 0,
        uint32_t    color = 0,
        char const* group = nullptr
    ) const {
        if (!*this) return HARNESS_E_MOD;
        HarnessHudLine line = HARNESS_ZERO_INIT(HarnessHudLine);
        line.color          = color;
        line.order          = order;
        line.name           = name;
        line.group          = group;
        line.text           = text;
        return mApi->setHudLine(mMod, &line);
    }

    HarnessStatus clearHudLine(char const* name) const {
        return *this ? mApi->clearHudLine(mMod, name) : HARNESS_E_MOD;
    }

    uint64_t hudRevision() const { return *this ? mApi->hudRevision() : 0; }

    std::vector<HudLineSnapshot> readHud() const {
        std::vector<HudLineSnapshot> out;
        if (!*this) return out;
        mApi->readHud(
            [](void* u, HarnessHudLine const* l) {
                static_cast<std::vector<HudLineSnapshot>*>(u)->push_back({
                    l->name ? l->name : "",
                    l->group ? l->group : "",
                    l->text ? l->text : "",
                    l->color,
                    l->order,
                });
            },
            &out
        );
        return out;
    }

    /* ---- Keys ----------------------------------------------------------- */

    HarnessId addKey(
        char const*                      name,
        char const*                      label,
        char const*                      keys,
        std::function<void()>            onPress = nullptr,
        std::function<bool(char const*)> onBind  = nullptr,
        uint32_t                         contexts = 0
    ) {
        if (!*this) return 0;
        struct KeyCb {
            std::function<void()>            press;
            std::function<bool(char const*)> bind;
        };
        auto       holder = std::make_shared<KeyCb>(KeyCb{std::move(onPress), std::move(onBind)});
        HarnessKey key    = HARNESS_ZERO_INIT(HarnessKey);
        key.name          = name;
        key.label         = label;
        key.keys          = keys;
        key.user          = holder.get();
        key.contexts      = contexts;
        if (holder->press) {
            key.onPress = [](void* u) {
                detail::CallbackScope scope;
                static_cast<KeyCb*>(u)->press();
            };
        }
        if (holder->bind) {
            key.onBind = [](void* u, char const* k) -> int {
                detail::CallbackScope scope;
                return static_cast<KeyCb*>(u)->bind(k) ? 1 : 0;
            };
        }
        HarnessId id = 0;
        if (mApi->addKey(mMod, &key, &id) != HARNESS_OK) return 0;
        trackById(id, std::move(holder));
        return id;
    }

    HarnessStatus updateKey(char const* name, char const* keys) const {
        return *this ? mApi->updateKey(mMod, name, keys) : HARNESS_E_MOD;
    }
    HarnessStatus bindKey(char const* name, char const* keys) const {
        return *this ? mApi->bindKey(name, keys) : HARNESS_E_MOD;
    }
    HarnessStatus pressKey(char const* name) const {
        return *this ? mApi->pressKey(name) : HARNESS_E_MOD;
    }

    std::vector<KeySnapshot> readKeys() const {
        std::vector<KeySnapshot> out;
        if (*this) mApi->readKeys(collectKey, &out);
        return out;
    }
    /* The keys of other mods that clash with this one. */
    std::vector<KeySnapshot> readKeyConflicts(char const* name) const {
        std::vector<KeySnapshot> out;
        if (*this && HARNESS_API_HAS(mApi, readKeyConflicts)) mApi->readKeyConflicts(name, collectKey, &out);
        return out;
    }

    /* ---- Settings ------------------------------------------------------- */

    HarnessId addToggle(
        char const*               name,
        char const*               label,
        std::function<bool()>     get,
        std::function<bool(bool)> set     = nullptr,
        char const*               tab     = nullptr,
        char const*               tooltip = nullptr,
        uint32_t                  flags   = 0
    ) {
        if (!*this || !get) return 0;
        struct BoolCb {
            std::function<bool()>     get;
            std::function<bool(bool)> set;
        };
        auto           holder = std::make_shared<BoolCb>(BoolCb{std::move(get), std::move(set)});
        HarnessSetting s      = HARNESS_ZERO_INIT(HarnessSetting);
        s.type                = HARNESS_VAL_BOOL;
        s.flags               = flags;
        s.name                = name;
        s.tab                 = tab;
        s.label               = label;
        s.tooltip             = tooltip;
        s.user                = holder.get();
        s.get                 = [](void* u, HarnessValue* out) {
            detail::CallbackScope scope;
            out->i = static_cast<BoolCb*>(u)->get() ? 1 : 0;
        };
        if (holder->set) {
            s.set = [](void* u, HarnessValue const* v) -> int {
                detail::CallbackScope scope;
                return static_cast<BoolCb*>(u)->set(v->i != 0) ? 1 : 0;
            };
        }
        HarnessId id = 0;
        if (mApi->addSetting(mMod, &s, &id) != HARNESS_OK) return 0;
        trackById(id, std::move(holder));
        return id;
    }

    HarnessId addInt(
        char const*                  name,
        char const*                  label,
        int64_t                      minVal,
        int64_t                      maxVal,
        std::function<int64_t()>     get,
        std::function<bool(int64_t)> set     = nullptr,
        char const*                  tab     = nullptr,
        char const*                  tooltip = nullptr,
        uint32_t                     flags   = 0
    ) {
        if (!*this || !get) return 0;
        struct IntCb {
            std::function<int64_t()>     get;
            std::function<bool(int64_t)> set;
        };
        auto           holder = std::make_shared<IntCb>(IntCb{std::move(get), std::move(set)});
        HarnessSetting s      = HARNESS_ZERO_INIT(HarnessSetting);
        s.type                = HARNESS_VAL_INT;
        s.flags               = flags;
        s.name                = name;
        s.tab                 = tab;
        s.label               = label;
        s.tooltip             = tooltip;
        s.min                 = static_cast<double>(minVal);
        s.max                 = static_cast<double>(maxVal);
        s.user                = holder.get();
        s.get                 = [](void* u, HarnessValue* out) {
            detail::CallbackScope scope;
            out->i = static_cast<IntCb*>(u)->get();
        };
        if (holder->set) {
            s.set = [](void* u, HarnessValue const* v) -> int {
                detail::CallbackScope scope;
                return static_cast<IntCb*>(u)->set(v->i) ? 1 : 0;
            };
        }
        HarnessId id = 0;
        if (mApi->addSetting(mMod, &s, &id) != HARNESS_OK) return 0;
        trackById(id, std::move(holder));
        return id;
    }

    HarnessId addFloat(
        char const*                 name,
        char const*                 label,
        double                      minVal,
        double                      maxVal,
        double                      step,
        std::function<double()>     get,
        std::function<bool(double)> set     = nullptr,
        char const*                 tab     = nullptr,
        char const*                 tooltip = nullptr,
        uint32_t                    flags   = 0
    ) {
        if (!*this || !get) return 0;
        struct FloatCb {
            std::function<double()>     get;
            std::function<bool(double)> set;
        };
        auto           holder = std::make_shared<FloatCb>(FloatCb{std::move(get), std::move(set)});
        HarnessSetting s      = HARNESS_ZERO_INIT(HarnessSetting);
        s.type                = HARNESS_VAL_FLOAT;
        s.flags               = flags;
        s.name                = name;
        s.tab                 = tab;
        s.label               = label;
        s.tooltip             = tooltip;
        s.min                 = minVal;
        s.max                 = maxVal;
        s.step                = step;
        s.user                = holder.get();
        s.get                 = [](void* u, HarnessValue* out) {
            detail::CallbackScope scope;
            out->f = static_cast<FloatCb*>(u)->get();
        };
        if (holder->set) {
            s.set = [](void* u, HarnessValue const* v) -> int {
                detail::CallbackScope scope;
                return static_cast<FloatCb*>(u)->set(v->f) ? 1 : 0;
            };
        }
        HarnessId id = 0;
        if (mApi->addSetting(mMod, &s, &id) != HARNESS_OK) return 0;
        trackById(id, std::move(holder));
        return id;
    }

    HarnessId addEnum(
        char const*                     name,
        char const*                     label,
        std::vector<std::string> const& choices,
        std::function<int64_t()>        get,
        std::function<bool(int64_t)>    set     = nullptr,
        char const*                     tab     = nullptr,
        char const*                     tooltip = nullptr,
        uint32_t                        flags   = 0
    ) {
        if (!*this || !get || choices.empty()) return 0;
        struct EnumCb {
            std::function<int64_t()>     get;
            std::function<bool(int64_t)> set;
        };
        std::vector<char> packed;
        for (auto const& c : choices) {
            if (c.empty() || c.find('\0') != c.npos) return 0; /* would end the list early */
            packed.insert(packed.end(), c.begin(), c.end());
            packed.push_back('\0');
        }
        packed.push_back('\0');

        auto           holder = std::make_shared<EnumCb>(EnumCb{std::move(get), std::move(set)});
        HarnessSetting s      = HARNESS_ZERO_INIT(HarnessSetting);
        s.type                = HARNESS_VAL_ENUM;
        s.flags               = flags;
        s.name                = name;
        s.tab                 = tab;
        s.label               = label;
        s.tooltip             = tooltip;
        s.choices             = packed.data();
        s.user                = holder.get();
        s.get                 = [](void* u, HarnessValue* out) {
            detail::CallbackScope scope;
            out->i = static_cast<EnumCb*>(u)->get();
        };
        if (holder->set) {
            s.set = [](void* u, HarnessValue const* v) -> int {
                detail::CallbackScope scope;
                return static_cast<EnumCb*>(u)->set(v->i) ? 1 : 0;
            };
        }
        HarnessId id = 0;
        if (mApi->addSetting(mMod, &s, &id) != HARNESS_OK) return 0;
        trackById(id, std::move(holder));
        return id;
    }

    HarnessId addString(
        char const*                      name,
        char const*                      label,
        std::function<std::string()>     get,
        std::function<bool(char const*)> set     = nullptr,
        char const*                      tab     = nullptr,
        char const*                      tooltip = nullptr,
        uint32_t                         flags   = 0
    ) {
        if (!*this || !get) return 0;
        struct StrCb {
            std::function<std::string()>     get;
            std::function<bool(char const*)> set;
        };
        auto           holder = std::make_shared<StrCb>(StrCb{std::move(get), std::move(set)});
        HarnessSetting s      = HARNESS_ZERO_INIT(HarnessSetting);
        s.type                = HARNESS_VAL_STRING;
        s.flags               = flags;
        s.name                = name;
        s.tab                 = tab;
        s.label               = label;
        s.tooltip             = tooltip;
        s.user                = holder.get();
        s.get                 = [](void* u, HarnessValue* out) {
            detail::CallbackScope scope;
            std::string           val = static_cast<StrCb*>(u)->get();
            Harness_WriteStringValue(out->text, out->capacity, val.c_str());
        };
        if (holder->set) {
            s.set = [](void* u, HarnessValue const* v) -> int {
                detail::CallbackScope scope;
                return static_cast<StrCb*>(u)->set(v->text ? v->text : "") ? 1 : 0;
            };
        }
        HarnessId id = 0;
        if (mApi->addSetting(mMod, &s, &id) != HARNESS_OK) return 0;
        trackById(id, std::move(holder));
        return id;
    }

    HarnessStatus setOnSave(std::function<void()> fn) {
        if (!*this) return HARNESS_E_MOD;
        if (!fn) {
            HarnessStatus st = mApi->setOnSave(mMod, nullptr, nullptr);
            if (st == HARNESS_OK) {
                std::shared_ptr<void> old;
                {
                    std::lock_guard lock(mOwnedMutex);
                    old.swap(mOwnedOnSave);
                }
                detail::releaseStorage(std::move(old));
            }
            return st;
        }
        auto          holder = std::make_shared<std::function<void()>>(std::move(fn));
        HarnessStatus st     = mApi->setOnSave(
            mMod,
            [](void* u) {
                detail::CallbackScope scope;
                (*static_cast<std::function<void()>*>(u))();
            },
            holder.get()
        );
        if (st == HARNESS_OK) {
            std::shared_ptr<void> old;
            {
                std::lock_guard lock(mOwnedMutex);
                old          = std::move(mOwnedOnSave);
                mOwnedOnSave = std::move(holder);
            }
            detail::releaseStorage(std::move(old));
        }
        return st;
    }

    HarnessStatus notifySettingsSaved(char const* modNameOrNull = nullptr) const {
        return *this ? mApi->notifySettingsSaved(modNameOrNull) : HARNESS_E_MOD;
    }

    std::optional<bool> getBool(char const* name) const {
        if (!*this) return std::nullopt;
        HarnessValue v = HARNESS_ZERO_INIT(HarnessValue);
        if (mApi->getSetting(name, &v) != HARNESS_OK || v.type != HARNESS_VAL_BOOL) return std::nullopt;
        return v.i != 0;
    }

    std::optional<int64_t> getInt(char const* name) const {
        if (!*this) return std::nullopt;
        HarnessValue v = HARNESS_ZERO_INIT(HarnessValue);
        if (mApi->getSetting(name, &v) != HARNESS_OK || (v.type != HARNESS_VAL_INT && v.type != HARNESS_VAL_ENUM)) {
            return std::nullopt;
        }
        return v.i;
    }

    std::optional<double> getFloat(char const* name) const {
        if (!*this) return std::nullopt;
        HarnessValue v = HARNESS_ZERO_INIT(HarnessValue);
        if (mApi->getSetting(name, &v) != HARNESS_OK || v.type != HARNESS_VAL_FLOAT) return std::nullopt;
        return v.f;
    }

    std::optional<std::string> getString(char const* name, uint32_t maxBytes = 1024) const {
        if (!*this || maxBytes == 0) return std::nullopt;
        std::string  buf(maxBytes, '\0');
        HarnessValue v = HARNESS_ZERO_INIT(HarnessValue);
        v.text         = buf.data();
        v.capacity     = maxBytes;
        if (mApi->getSetting(name, &v) != HARNESS_OK || v.type != HARNESS_VAL_STRING) return std::nullopt;
        buf.resize(std::strlen(buf.c_str()));
        return buf;
    }

    HarnessStatus setBool(char const* name, bool val) const {
        if (!*this) return HARNESS_E_MOD;
        HarnessValue v = HARNESS_ZERO_INIT(HarnessValue);
        v.type         = HARNESS_VAL_BOOL;
        v.i            = val ? 1 : 0;
        return mApi->setSetting(name, &v);
    }

    HarnessStatus setInt(char const* name, int64_t val) const {
        if (!*this) return HARNESS_E_MOD;
        HarnessValue v = HARNESS_ZERO_INIT(HarnessValue);
        v.type         = HARNESS_VAL_INT;
        v.i            = val;
        return mApi->setSetting(name, &v);
    }

    HarnessStatus setFloat(char const* name, double val) const {
        if (!*this) return HARNESS_E_MOD;
        HarnessValue v = HARNESS_ZERO_INIT(HarnessValue);
        v.type         = HARNESS_VAL_FLOAT;
        v.f            = val;
        return mApi->setSetting(name, &v);
    }

    HarnessStatus setEnum(char const* name, int64_t index) const {
        if (!*this) return HARNESS_E_MOD;
        HarnessValue v = HARNESS_ZERO_INIT(HarnessValue);
        v.type         = HARNESS_VAL_ENUM;
        v.i            = index;
        return mApi->setSetting(name, &v);
    }

    HarnessStatus setString(char const* name, char const* val) const {
        if (!*this) return HARNESS_E_MOD;
        HarnessValue v = HARNESS_ZERO_INIT(HarnessValue);
        v.type         = HARNESS_VAL_STRING;
        v.text         = const_cast<char*>(val);
        return mApi->setSetting(name, &v);
    }

    std::vector<SettingSnapshot> readSettings(char const* prefix = nullptr) const {
        std::vector<SettingSnapshot> out;
        if (!*this) return out;
        mApi->readSettings(
            prefix,
            [](void* u, HarnessSetting const* s) {
                SettingSnapshot snap{};
                snap.name    = s->name ? s->name : "";
                snap.tab     = s->tab ? s->tab : "";
                snap.label   = s->label ? s->label : "";
                snap.tooltip = s->tooltip ? s->tooltip : "";
                snap.type    = s->type;
                snap.flags   = s->flags;
                snap.min     = s->min;
                snap.max     = s->max;
                snap.step    = s->step;
                if (s->choices) {
                    char const* p = s->choices;
                    while (*p != '\0') {
                        snap.choices.emplace_back(p);
                        p += std::strlen(p) + 1;
                    }
                }
                static_cast<std::vector<SettingSnapshot>*>(u)->push_back(std::move(snap));
            },
            &out
        );
        return out;
    }

private:
    static void collectKey(void* user, HarnessKey const* k) {
        static_cast<std::vector<KeySnapshot>*>(user)->push_back(
            {k->name ? k->name : "", k->label ? k->label : "", k->keys ? k->keys : "", k->conflicts, k->contexts}
        );
    }

    void trackById(HarnessId id, std::shared_ptr<void>&& storage) {
        std::lock_guard lock(mOwnedMutex);
        mOwnedById.emplace(id, std::move(storage));
    }

    HarnessApi const*                                    mApi{};
    HarnessMod                                           mMod{};
    std::mutex                                           mOwnedMutex;
    std::unordered_map<HarnessId, std::shared_ptr<void>> mOwnedById;
    std::shared_ptr<void>                                mOwnedOnSave;
    uint64_t                                             mNextTaskToken{0};
    std::unordered_map<uint64_t, std::shared_ptr<void>>  mPendingTasks;
};

inline ScopedRegistration::~ScopedRegistration() { reset(); }

inline ScopedRegistration& ScopedRegistration::operator=(ScopedRegistration&& other) noexcept {
    if (this != &other) {
        reset();
        mClient       = other.mClient;
        mId           = other.mId;
        other.mClient = nullptr;
        other.mId     = 0;
    }
    return *this;
}

inline void ScopedRegistration::reset() {
    if (mClient && mId) {
        (void)mClient->remove(mId);
    }
    mClient = nullptr;
    mId     = 0;
}

/* ---- Load-order-independent helpers ------------------------------------- */

/* Tracks a typed service regardless of whether the provider loads before or
 * after the consumer, deduplicates availability transitions, and handles
 * runtime reload/unload safely. */
template <typename T>
class ServiceTracker {
public:
    ServiceTracker() = default;
    ~ServiceTracker() { stop(); }

    ServiceTracker(ServiceTracker const&)            = delete;
    ServiceTracker& operator=(ServiceTracker const&) = delete;

    void start(
        Client&                       client,
        std::string                   serviceName,
        uint32_t                      minVersion  = 1,
        std::function<void(uint32_t)> onAvailable = nullptr,
        std::function<void()>         onRemoved   = nullptr
    ) {
        stop();
        mClient      = &client;
        mName        = std::move(serviceName);
        mMinVersion  = minVersion;
        mOnAvailable = std::move(onAvailable);
        mOnRemoved   = std::move(onRemoved);
        mAvailable.store(false, std::memory_order_release);

        mAddedSub = client.onScoped(
            HARNESS_EVENT_SERVICE_ADDED,
            [this](HarnessEvent const& ev, HarnessEventCtx*) {
                if (ev.data && mName == static_cast<char const*>(ev.data)) {
                    uint32_t ver = 0;
                    if (mClient->getService<T>(mName.c_str(), mMinVersion, &ver)) {
                        if (!mAvailable.exchange(true, std::memory_order_acq_rel) && mOnAvailable) {
                            mOnAvailable(ver);
                        }
                    }
                }
            }
        );

        mRemovedSub = client.onScoped(
            HARNESS_EVENT_SERVICE_REMOVED,
            [this](HarnessEvent const& ev, HarnessEventCtx*) {
                if (ev.data && mName == static_cast<char const*>(ev.data)) {
                    if (mAvailable.exchange(false, std::memory_order_acq_rel) && mOnRemoved) {
                        mOnRemoved();
                    }
                }
            }
        );

        /* Check if already registered before we connected */
        uint32_t ver = 0;
        if (client.getService<T>(mName.c_str(), mMinVersion, &ver)) {
            if (!mAvailable.exchange(true, std::memory_order_acq_rel) && mOnAvailable) {
                mOnAvailable(ver);
            }
            /* Another thread may have removed it before mAvailable was set. */
            if (!available() && mAvailable.exchange(false, std::memory_order_acq_rel) && mOnRemoved) mOnRemoved();
        }
    }

    void stop() {
        mAddedSub.reset();
        mRemovedSub.reset();
        mAvailable.store(false, std::memory_order_release);
        mClient = nullptr;
    }

    ServiceLease<T> borrow() const {
        if (!mClient || mName.empty()) return {};
        return mClient->acquireService<T>(mName.c_str(), mMinVersion);
    }

    bool available() const {
        if (!mClient || mName.empty()) return false;
        return mClient->getService<T>(mName.c_str(), mMinVersion) != nullptr;
    }

private:
    Client*                       mClient{};
    std::string                   mName;
    uint32_t                      mMinVersion{1};
    std::function<void(uint32_t)> mOnAvailable;
    std::function<void()>         mOnRemoved;
    std::atomic<bool>             mAvailable{false};
    ScopedRegistration            mAddedSub;
    ScopedRegistration            mRemovedSub;
};

/* Watches a named resource regardless of load order, deduplicates identical
 * revisions, and notifies on every change or removal. */
class ResourceWatcher {
public:
    ResourceWatcher() = default;
    ~ResourceWatcher() { stop(); }

    ResourceWatcher(ResourceWatcher const&)            = delete;
    ResourceWatcher& operator=(ResourceWatcher const&) = delete;

    void start(
        Client&                         client,
        std::string                     resourceName,
        std::function<void(Resource&&)> onChanged,
        std::function<void()>           onRemoved = nullptr
    ) {
        stop();
        mClient    = &client;
        mName      = std::move(resourceName);
        mOnChanged = std::move(onChanged);
        mOnRemoved = std::move(onRemoved);
        mLastRevision.store(0, std::memory_order_release);

        mChangedSub = client.onScoped(
            HARNESS_EVENT_RESOURCE_CHANGED,
            [this](HarnessEvent const& ev, HarnessEventCtx*) {
                if (ev.data && mName == static_cast<char const*>(ev.data)) {
                    if (auto res = mClient->acquireResource(mName.c_str())) {
                        deliverIfNewer(std::move(res));
                    }
                }
            }
        );

        mRemovedSub = client.onScoped(
            HARNESS_EVENT_RESOURCE_REMOVED,
            [this](HarnessEvent const& ev, HarnessEventCtx*) {
                if (ev.data && mName == static_cast<char const*>(ev.data)) {
                    /* Another thread may have set it again before this news arrived. */
                    if (mClient->resourceRevision(mName.c_str()) != 0) return;
                    mLastRevision.store(0, std::memory_order_release);
                    if (mOnRemoved) mOnRemoved();
                }
            }
        );

        if (auto initial = client.acquireResource(mName.c_str())) {
            deliverIfNewer(std::move(initial));
        }
    }

    void stop() {
        mChangedSub.reset();
        mRemovedSub.reset();
        mLastRevision.store(0, std::memory_order_release);
        mClient = nullptr;
    }

private:
    void deliverIfNewer(Resource&& res) {
        uint64_t rev = res.revision();
        if (rev == 0) {
            /* Unversioned on-demand resource: cannot deduplicate by revision. */
            if (mOnChanged) mOnChanged(std::move(res));
            return;
        }
        uint64_t prev = mLastRevision.load(std::memory_order_acquire);
        while (rev > prev) {
            if (mLastRevision.compare_exchange_weak(prev, rev, std::memory_order_acq_rel)) {
                if (mOnChanged) mOnChanged(std::move(res));
                return;
            }
        }
    }

    Client*                         mClient{};
    std::string                     mName;
    std::function<void(Resource&&)> mOnChanged;
    std::function<void()>           mOnRemoved;
    std::atomic<uint64_t>           mLastRevision{0};
    ScopedRegistration              mChangedSub;
    ScopedRegistration              mRemovedSub;
};

} // namespace harness
