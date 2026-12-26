/* SPDX-License-Identifier: MIT
 * Harness C API, version 1: a bidirectional shared hub between LeviLamina client mods.
 *
 *     Mod A  <==>  Harness.dll  <==>  Mod B
 *
 * Plain C11 ABI, discovered at run time. Mods never link against Harness.lib
 * and keep working when Harness is not installed:
 *
 *     HarnessApi const* api = Harness_Find(1);
 *     HarnessMod me = 0;
 *     if (api && api->open("MyMod", "1.0.0", &me) == HARNESS_OK) { ... }
 *     ...
 *     api->close(me);   // in disable(), before your DLL can be unloaded
 *
 * Rules:
 *  - Every registered name is "<namespace>:<path>", e.g. "mymod:pack.changed".
 *    The namespace is the mod name given to open(), lower-cased, with any
 *    character outside [a-z0-9_.-] replaced by '_' ("My Mod" ->
 *    "my_mod"). Paths use [a-z0-9_.-/].
 *  - A mod may register/publish/mutate under its own namespace only; any mod
 *    may read, subscribe, hook, acquire resources, borrow services, trigger or
 *    rebind keys, and read/write settings.
 *  - Strings are UTF-8. Inputs are copied unless documented otherwise (service
 *    function tables are borrowed and must stay valid until remove()/close()).
 *  - All functions are thread-safe and reentrant. Callbacks run with no hub
 *    lock held.
 *  - remove() and close() wait until any in-flight removed callback or active
 *    service lease on another thread finishes, so the owning DLL can safely
 *    unload afterwards. Do not hold a lock taken by your own callback when
 *    calling remove() or close().
 *  - A lease counts for the thread that acquired it. remove() and close() do
 *    not wait for leases of the calling thread: the removal is complete, but
 *    they return HARNESS_E_BUSY, and the service table must stay valid until
 *    those leases are released.
 *  - The function table stays valid until the process exits, even when the
 *    Harness mod is unloaded.
 *  - Pointers passed into callbacks are valid only for the duration of the call.
 *  - Versioned structs begin with structSize; initialize it to sizeof(*s).
 *    Fields that this Harness does not know are ignored; check api->version
 *    before relying on a newer one.
 *  - Future ABI versions only append functions, struct fields, and enum values.
 */
#ifndef HARNESS_H
#define HARNESS_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define HARNESS_API_VERSION 1u

typedef uint64_t HarnessMod; /* opened mod handle; 0 is never valid */
typedef uint64_t HarnessId;  /* registration handle; 0 is never valid */

typedef int32_t HarnessStatus;
enum {
    HARNESS_OK          = 0,
    HARNESS_E_ARGUMENT  = 1, /* NULL, malformed name, bad structSize or type */
    HARNESS_E_MOD       = 2, /* mod handle is not open */
    HARNESS_E_OWNER     = 3, /* name or id belongs to another mod */
    HARNESS_E_EXISTS    = 4, /* already registered */
    HARNESS_E_NOT_FOUND = 5, /* target not found */
    HARNESS_E_REJECTED  = 6, /* out of range, read-only, or owner callback refused / threw */
    HARNESS_E_FULL      = 7, /* main-thread queue is full, host disabled, or events nested 16 deep */
    HARNESS_E_CANCELLED = 8, /* event was cancelled by a hook */
    HARNESS_E_INTERNAL  = 9,
    HARNESS_E_BUSY      = 10 /* removed, but the calling thread still holds a lease on the service */
};

enum {
    HARNESS_LOG_ERROR = 1,
    HARNESS_LOG_WARN  = 2,
    HARNESS_LOG_INFO  = 3,
    HARNESS_LOG_DEBUG = 4
};

typedef void (*HarnessTaskFn)(void* user);

typedef struct HarnessModInfo {
    uint32_t    structSize;
    uint32_t    reserved;
    char const* name;
    char const* version;
    char const* nameSpace;
} HarnessModInfo;
typedef void (*HarnessReadModFn)(void* user, HarnessModInfo const* mod);

typedef struct HarnessStats {
    uint32_t structSize;
    uint32_t modCount;
    uint32_t subscriptionCount;
    uint32_t resourceCount;
    uint32_t providerCount;
    uint32_t serviceCount;
    uint32_t hudLineCount;
    uint32_t keyCount;
    uint32_t settingCount;
    uint32_t reserved;
    uint64_t eventsDispatched;
    uint64_t hudRevision;
} HarnessStats;

/* ---- events ------------------------------------------------------------- */

/* Built-in lifecycle events. Payload is the relevant name, NUL-terminated
 * (size includes the NUL byte), except hub.shutting_down which has size 0. */
#define HARNESS_EVENT_MOD_OPENED        "harness:mod.opened"
#define HARNESS_EVENT_MOD_CLOSED        "harness:mod.closed"
#define HARNESS_EVENT_RESOURCE_CHANGED  "harness:resource.changed"
#define HARNESS_EVENT_RESOURCE_REMOVED  "harness:resource.removed"
#define HARNESS_EVENT_SERVICE_ADDED     "harness:service.added"
#define HARNESS_EVENT_SERVICE_REMOVED   "harness:service.removed"
#define HARNESS_EVENT_HUD_CHANGED       "harness:hud.changed"
#define HARNESS_EVENT_KEY_ADDED         "harness:key.added"
#define HARNESS_EVENT_KEY_CHANGED       "harness:key.changed"
#define HARNESS_EVENT_KEY_REMOVED       "harness:key.removed"
#define HARNESS_EVENT_SETTING_ADDED     "harness:setting.added"
#define HARNESS_EVENT_SETTING_CHANGED   "harness:setting.changed"
#define HARNESS_EVENT_SETTING_REMOVED   "harness:setting.removed"
#define HARNESS_EVENT_HUB_SHUTTING_DOWN "harness:hub.shutting_down"

/* Event dispatch flags. */
#define HARNESS_EVENT_CANCELLABLE 1u /* synchronous hooks may cancel the event */
#define HARNESS_EVENT_MUTABLE     2u /* synchronous hooks may rewrite event data */

/* Subscription flags. */
#define HARNESS_SUB_ON_MAIN_THREAD    1u /* deliver asynchronously on client thread */
#define HARNESS_SUB_RECEIVE_CANCELLED 2u /* invoke even after an earlier hook cancelled */

typedef struct HarnessEvent {
    uint32_t    structSize;
    uint32_t    flags;
    char const* name;
    char const* sender;    /* publishing mod name */
    void const* data;      /* 16-byte aligned; NULL when size == 0 */
    uint32_t    size;      /* byte length of data */
    int32_t     cancelled; /* nonzero if cancelled */
} HarnessEvent;

/* Opaque context passed to synchronous event hooks (NULL for async main-thread
 * deliveries). Valid only until the callback returns. */
typedef struct HarnessEventCtx HarnessEventCtx;

typedef void (*HarnessEventFn)(void* user, HarnessEvent const* event, HarnessEventCtx* ctx);

typedef struct HarnessSubscribeDesc {
    uint32_t       structSize;
    uint32_t       flags;
    int32_t        priority; /* higher runs first; default 0 */
    uint32_t       reserved;
    char const*    pattern;  /* exact name, prefix ending with '*', or "*" */
    HarnessEventFn callback;
    void*          user;
} HarnessSubscribeDesc;

typedef struct HarnessDispatchReq {
    uint32_t    structSize;
    uint32_t    flags; /* HARNESS_EVENT_CANCELLABLE | HARNESS_EVENT_MUTABLE */
    char const* name;
    void const* data;
    uint32_t    size;
    uint32_t    reserved;
} HarnessDispatchReq;

/* Result of dispatchEvent(). If handle != NULL, release with
 * releaseDispatchResult(). */
typedef struct HarnessDispatchResult {
    uint32_t    structSize;
    int32_t     cancelled; /* nonzero if cancelled by a hook */
    int32_t     modified;  /* nonzero if rewritten by a hook */
    uint32_t    size;      /* byte length of final data (valid when modified != 0) */
    void const* data;      /* 16-byte aligned final data (valid when modified != 0) */
    void*       handle;    /* private */
} HarnessDispatchResult;

/* ---- resources ---------------------------------------------------------- */

/* Immutable, ref-counted block of bytes (texture, language table, shader state,
 * etc.). Stays valid until releaseResource(), even if replaced or cleared. */
typedef struct HarnessResource {
    uint32_t    structSize;
    uint32_t    reserved;
    void const* data;     /* 16-byte aligned */
    uint64_t    size;
    char const* type;     /* agreed media/schema type, e.g. "image/png" */
    uint64_t    revision; /* monotonically increases on every update */
    void*       handle;   /* private */
} HarnessResource;

typedef struct HarnessResourceInfo {
    uint32_t    structSize;
    uint32_t    reserved;
    char const* name;
    char const* type;
    uint64_t    size;
    uint64_t    revision;
} HarnessResourceInfo;
typedef void (*HarnessReadResourceFn)(void* user, HarnessResourceInfo const* info);

typedef struct HarnessReply HarnessReply;
/* Produces a resource on demand: call api->replyResource() (revision = 0,
 * unversioned) or api->replyResourceVersioned() (provider-owned revision)
 * once, or skip both if no such resource exists (allowing broader providers
 * to fall back). Runs on the requesting thread. */
typedef void (*HarnessProvideFn)(void* user, char const* name, HarnessReply* reply);

/* ---- typed services ----------------------------------------------------- */

typedef struct HarnessServiceInfo {
    uint32_t    structSize;
    uint32_t    version;
    char const* name;
    char const* owner;
} HarnessServiceInfo;
typedef void (*HarnessReadServiceFn)(void* user, HarnessServiceInfo const* info);

/* Scoped borrow of a typed service table. While held, the owning mod's
 * remove()/close() waits for releaseService(), guaranteeing unload safety even
 * across threads. Pair every successful acquireService() with releaseService(). */
typedef struct HarnessServiceLease {
    uint32_t    structSize;
    uint32_t    version;
    void const* table;
    void*       handle; /* private */
} HarnessServiceLease;

/* ---- HUD ---------------------------------------------------------------- */

/* A line of HUD text. Harness does not draw; HUD mods read and render lines. */
typedef struct HarnessHudLine {
    uint32_t    structSize;
    uint32_t    color; /* 0xAARRGGBB; 0 = HUD mod's default */
    int32_t     order; /* lower first; ties sorted by name */
    uint32_t    reserved;
    char const* name;
    char const* group; /* optional category/group; may be NULL */
    char const* text;
} HarnessHudLine;
typedef void (*HarnessReadHudFn)(void* user, HarnessHudLine const* line);

/* ---- keys --------------------------------------------------------------- */

/* Where a key works. Keys used inside a screen do not disturb a key
 * that only works while playing. */
#define HARNESS_KEY_IN_GAME   1u /* while playing, no screen open */
#define HARNESS_KEY_IN_SCREEN 2u /* while a screen is open */

/* A keybind action. The owning mod detects its own input; Harness tracks all
 * actions, detects conflicts (using canonical chord comparison), and lets
 * other mods rebind or trigger them. */
typedef struct HarnessKey {
    uint32_t    structSize;
    uint32_t    conflicts; /* out: how many keys of other mods clash with this one */
    char const* name;
    char const* label;
    char const* keys; /* e.g. "LEFT_CONTROL,C"; "" when unbound */
    void (*onPress)(void* user);                 /* may be NULL */
    int (*onBind)(void* user, char const* keys); /* nonzero accepts; NULL = read-only */
    void* user;
    uint32_t contexts; /* HARNESS_KEY_IN_GAME | HARNESS_KEY_IN_SCREEN; 0 = both */
    uint32_t reserved;
} HarnessKey;
/* Callback and user fields are NULL during enumeration. */
typedef void (*HarnessReadKeyFn)(void* user, HarnessKey const* key);

/* ---- settings ----------------------------------------------------------- */

enum {
    HARNESS_VAL_BOOL   = 1,
    HARNESS_VAL_INT    = 2,
    HARNESS_VAL_FLOAT  = 3,
    HARNESS_VAL_ENUM   = 4,
    HARNESS_VAL_STRING = 5
};

typedef struct HarnessValue {
    uint32_t structSize;
    uint32_t type;
    int64_t  i; /* BOOL (0/1), INT, ENUM (0-based index) */
    double   f; /* FLOAT */
    /* STRING: on get, caller provides buffer and byte capacity (truncated and
     * NUL-terminated). On set, NUL-terminated input string; capacity ignored. */
    char*    text;
    uint32_t capacity;
    uint32_t reserved;
} HarnessValue;

#define HARNESS_SETTING_HIDDEN    1u /* hide from settings UI */
#define HARNESS_SETTING_READ_ONLY 2u /* cannot be modified via setSetting() */

typedef struct HarnessSetting {
    uint32_t    structSize;
    uint32_t    type;
    uint32_t    flags;
    uint32_t    reserved;
    char const* name;
    char const* tab;     /* NULL -> "General" */
    char const* label;   /* NULL -> path portion of name */
    char const* tooltip; /* may be NULL */
    double      min;     /* INT/FLOAT; min == max means unbounded */
    double      max;
    double      step;    /* FLOAT; <= 0 means continuous */
    char const* choices; /* ENUM: double-NUL terminated ("Low\0High\0") */
    void (*get)(void* user, HarnessValue* out);        /* copy strings into out->text */
    int (*set)(void* user, HarnessValue const* value); /* nonzero accepts; may be NULL */
    void* user;
} HarnessSetting;
/* get, set, and user are NULL during enumeration. */
typedef void (*HarnessReadSettingFn)(void* user, HarnessSetting const* setting);

/* ---- the function table ------------------------------------------------- */

typedef struct HarnessApi {
    uint32_t version;
    uint32_t structSize;

    /* Lifecycle & host */
    HarnessStatus (*open)(char const* name, char const* version, HarnessMod* out);
    HarnessStatus (*close)(HarnessMod mod);
    HarnessStatus (*remove)(HarnessMod mod, HarnessId id);
    HarnessStatus (*log)(HarnessMod mod, int32_t level, char const* text);
    HarnessStatus (*readMods)(HarnessReadModFn read, void* user);
    HarnessStatus (*getModInfo)(char const* nameOrNamespace, HarnessReadModFn read, void* user);
    HarnessStatus (*getStats)(HarnessStats* out);
    HarnessStatus (*runOnMainThread)(HarnessMod mod, HarnessTaskFn fn, void* user);
    int32_t (*isMainThread)(void);

    /* Event bus */
    HarnessStatus (*subscribe)(HarnessMod mod, HarnessSubscribeDesc const* desc, HarnessId* out);
    HarnessStatus (*publish)(HarnessMod mod, char const* event, void const* data, uint32_t size);
    HarnessStatus (*dispatchEvent)(HarnessMod mod, HarnessDispatchReq const* req, HarnessDispatchResult* result);
    void (*releaseDispatchResult)(HarnessDispatchResult* result);
    HarnessStatus (*cancelEvent)(HarnessEventCtx* ctx);
    HarnessStatus (*rewriteEvent)(HarnessEventCtx* ctx, void const* data, uint32_t size);

    /* Shared resources */
    HarnessStatus (*setResource)(HarnessMod mod, char const* name, char const* type, void const* data, uint64_t size);
    HarnessStatus (*clearResource)(HarnessMod mod, char const* name);
    HarnessStatus (*provideResources)(HarnessMod mod, char const* prefix, HarnessProvideFn fn, void* user,
                                      HarnessId* out);
    HarnessStatus (*replyResource)(HarnessReply* reply, char const* type, void const* data, uint64_t size);
    HarnessStatus (*replyResourceVersioned)(HarnessReply* reply, char const* type, void const* data, uint64_t size,
                                            uint64_t revision);
    HarnessStatus (*acquireResource)(char const* name, HarnessResource* out);
    void (*releaseResource)(HarnessResource* resource);
    HarnessStatus (*readResources)(char const* prefix, HarnessReadResourceFn read, void* user);
    uint64_t (*resourceRevision)(char const* name);

    /* Typed services */
    HarnessStatus (*addService)(HarnessMod mod, char const* name, uint32_t version, void const* table, HarnessId* out);
    HarnessStatus (*getService)(char const* name, uint32_t minVersion, void const** table, uint32_t* outVersion);
    HarnessStatus (*acquireService)(char const* name, uint32_t minVersion, HarnessServiceLease* out);
    void (*releaseService)(HarnessServiceLease* lease);
    HarnessStatus (*readServices)(char const* prefix, HarnessReadServiceFn read, void* user);

    /* HUD hub */
    HarnessStatus (*setHudLine)(HarnessMod mod, HarnessHudLine const* line);
    HarnessStatus (*clearHudLine)(HarnessMod mod, char const* name);
    HarnessStatus (*readHud)(HarnessReadHudFn read, void* user);
    uint64_t (*hudRevision)(void);

    /* Keybind hub */
    HarnessStatus (*addKey)(HarnessMod mod, HarnessKey const* key, HarnessId* out);
    HarnessStatus (*updateKey)(HarnessMod mod, char const* name, char const* keys);
    HarnessStatus (*bindKey)(char const* name, char const* keys);
    HarnessStatus (*pressKey)(char const* name);
    HarnessStatus (*readKeys)(HarnessReadKeyFn read, void* user);

    /* Settings hub */
    HarnessStatus (*addSetting)(HarnessMod mod, HarnessSetting const* setting, HarnessId* out);
    HarnessStatus (*setOnSave)(HarnessMod mod, HarnessTaskFn fn, void* user);
    HarnessStatus (*notifySettingsSaved)(char const* modNameOrNull);
    HarnessStatus (*getSetting)(char const* name, HarnessValue* value);
    HarnessStatus (*setSetting)(char const* name, HarnessValue const* value);
    HarnessStatus (*readSettings)(char const* prefix, HarnessReadSettingFn read, void* user);

    /* The keys of other mods that clash with this one: the same chord in the
     * same context. CONTROL, SHIFT and ALT without a side match both sides. */
    HarnessStatus (*readKeyConflicts)(char const* name, HarnessReadKeyFn read, void* user);
} HarnessApi;

/* Exported by Harness.dll. Returns NULL if Harness is older than minVersion. */
typedef HarnessApi const* (*Harness_GetApiFn)(uint32_t minVersion);

/* Zero-initializes a versioned Harness struct and sets its structSize:
 *     HarnessHudLine line = HARNESS_ZERO_INIT(HarnessHudLine);
 * Works identically in C11 and C++20. */
#define HARNESS_ZERO_INIT(Type) { (uint32_t)sizeof(Type) }

/* ABI probing helpers for forward/backward compatibility across versions. */
#define HARNESS_API_HAS(api, field)                                                                                    \
    ((api) != NULL && (api)->structSize >= (uint32_t)(offsetof(HarnessApi, field) + sizeof((api)->field)) &&           \
     (api)->field != NULL)

#define HARNESS_STRUCT_HAS(ptr, Type, field)                                                                           \
    ((ptr) != NULL && (ptr)->structSize >= (uint32_t)(offsetof(Type, field) + sizeof(((Type const*)0)->field)))

/* Human-readable name for any HarnessStatus value (for logging/diagnostics). */
static inline char const* Harness_StatusString(HarnessStatus status) {
    switch (status) {
    case HARNESS_OK:          return "HARNESS_OK";
    case HARNESS_E_ARGUMENT:  return "HARNESS_E_ARGUMENT";
    case HARNESS_E_MOD:       return "HARNESS_E_MOD";
    case HARNESS_E_OWNER:     return "HARNESS_E_OWNER";
    case HARNESS_E_EXISTS:    return "HARNESS_E_EXISTS";
    case HARNESS_E_NOT_FOUND: return "HARNESS_E_NOT_FOUND";
    case HARNESS_E_REJECTED:  return "HARNESS_E_REJECTED";
    case HARNESS_E_FULL:      return "HARNESS_E_FULL";
    case HARNESS_E_CANCELLED: return "HARNESS_E_CANCELLED";
    case HARNESS_E_INTERNAL:  return "HARNESS_E_INTERNAL";
    case HARNESS_E_BUSY:      return "HARNESS_E_BUSY";
    default:                  return "HARNESS_E_UNKNOWN";
    }
}

#ifdef __cplusplus
}
#endif

/* Runtime discovery helper; returns NULL when Harness.dll is not loaded. */
#if defined(_WIN32) && !defined(HARNESS_NO_FIND)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
static inline HarnessApi const* Harness_Find(uint32_t minVersion) {
    HMODULE          dll = GetModuleHandleW(L"Harness.dll");
    Harness_GetApiFn get = dll ? (Harness_GetApiFn)(void*)GetProcAddress(dll, "Harness_GetApi") : NULL;
    return get ? get(minVersion) : NULL;
}
#endif

#endif /* HARNESS_H */
