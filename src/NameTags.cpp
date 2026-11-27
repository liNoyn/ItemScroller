// Player name tags:
//  - AmaTweaks tweakMonoTeamColor (MixinTeam.getColor -> RESET): Bedrock has no
//    team colors, servers color names with section-sign codes, so those codes are
//    left out of a player's name tag.
//  - tweakShowOwnNameTag (this port): while the level renderer collects the actors
//    that get a name tag it skips the local player with one conditional jump
//    ("cmp rbx, [local player]; je skip"). In third person that jump is replaced by
//    a two-byte no-op, and put back otherwise.

#include "NameTags.h"

#include "Config.h"
#include "mod/ItemScrollerMod.h"

#include <Windows.h>

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "ll/api/event/EventBus.h"
#include "ll/api/event/ListenerBase.h"
#include "ll/api/memory/Hook.h"
#include "ll/api/service/TargetedBedrock.h"

#include "Overlay.h" // UIRenderEvent.h (no include guard of its own)

#include "mc/client/game/ClientInstance.h"
#include "mc/client/gui/Font.h"
#include "mc/client/options/IOptionRegistry.h"
#include "mc/client/player/LocalPlayer.h"
#include "mc/client/renderer/actor/ActorRenderDispatcher.h"
#include "mc/deps/core/math/Color.h"
#include "mc/deps/core/math/Vec3.h"
#include "mc/deps/minecraft_renderer/objects/NameTagRenderObject.h"
#include "mc/world/actor/Actor.h"

namespace item_scroller::name_tags {

namespace {

auto& logger() { return ItemScrollerMod::getInstance().getSelf().getLogger(); }

long long nowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

// "\xC2\xA7" + one code character, as the game's own formatting
std::string stripFormatting(std::string const& s) {
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        if (static_cast<unsigned char>(s[i]) == 0xC2 && i + 1 < s.size() && static_cast<unsigned char>(s[i + 1]) == 0xA7) {
            i += 2; // the sign and the code after it
            continue;
        }
        out += s[i];
    }
    return out;
}

bool thirdPerson() {
    try {
        auto client = ll::service::getClientInstance();
        return client && client->getOptions().getPlayerViewPerspective() != 0;
    } catch (...) {
        return false;
    }
}

// ---- tweakMonoTeamColor ----

LL_TYPE_INSTANCE_HOOK(
    NameTagExtractHook,
    ll::memory::HookPriority::Normal,
    ActorRenderDispatcher,
    &ActorRenderDispatcher::extractRenderTextObjects,
    std::vector<NameTagRenderObject>,
    Font&              font,
    Tessellator&       tessellator,
    Actor&             actor,
    std::string const& str,
    Vec3               camTargetPos,
    float              a,
    mce::Color         color
) {
    static bool logged = false;
    if (!logged) {
        logged = true;
        logger().info("name tags: the first name tag is built ('{}')", str);
    }
    if (on(opt::modMainToggle) && on(opt::tweakMonoTeamColor)) {
        bool isPlayer = false;
        try {
            isPlayer = actor.isPlayer();
        } catch (...) {}
        if (isPlayer) return origin(font, tessellator, actor, stripFormatting(str), camTargetPos, a, color);
    }
    return origin(font, tessellator, actor, str, camTargetPos, a, color);
}

// ---- tweakShowOwnNameTag: the local player skip ----

// mov rbx,[rsi]; cmp rbx,[rbp+B8h]; je short skip; mov rax,[rbx]; mov rax,[rax+F8h];
// mov rcx,rbx; call [...]; nop; test al,al; jnz ...; mov rcx,[rbx+10h]; mov eax,[rbx+18h]; mov rdx,[rcx+48h]
constexpr char const* kSelfSkipPattern =
    "48 8B 1E 48 3B 9D B8 00 00 00 74 ? 48 8B 03 48 8B 80 F8 00 00 00 48 89 "
    "D9 FF 15 ? ? ? ? 90 84 C0 75 ? 48 8B 4B 10 8B 43 18 48 8B 51 48";
constexpr size_t kJumpOffset = 0xA;

std::vector<int> parsePattern(char const* text) {
    std::vector<int> out;
    for (char const* p = text; *p;) {
        if (*p == ' ') {
            ++p;
        } else if (*p == '?') {
            out.push_back(-1);
            ++p;
        } else {
            out.push_back(static_cast<int>(std::strtol(p, nullptr, 16)));
            p += 2;
        }
    }
    return out;
}

// every match of the pattern in the executable sections of the game
std::vector<unsigned char*> scan(char const* text) {
    std::vector<unsigned char*> found;
    auto const  pattern = parsePattern(text);
    auto* const base    = reinterpret_cast<unsigned char*>(GetModuleHandleW(nullptr));
    if (!base || pattern.empty()) return found;
    auto const* dos = reinterpret_cast<IMAGE_DOS_HEADER const*>(base);
    auto const* nt  = reinterpret_cast<IMAGE_NT_HEADERS const*>(base + dos->e_lfanew);
    auto const* sec = IMAGE_FIRST_SECTION(nt);
    for (unsigned i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++sec) {
        if (!(sec->Characteristics & IMAGE_SCN_MEM_EXECUTE)) continue;
        unsigned char* begin = base + sec->VirtualAddress;
        size_t         size  = sec->Misc.VirtualSize;
        if (size < pattern.size()) continue;
        for (size_t at = 0; at + pattern.size() <= size; ++at) {
            if (begin[at] != pattern[0]) continue;
            bool ok = true;
            for (size_t k = 1; k < pattern.size(); ++k) {
                if (pattern[k] >= 0 && begin[at + k] != pattern[k]) {
                    ok = false;
                    break;
                }
            }
            if (ok) found.push_back(begin + at);
        }
    }
    return found;
}

unsigned char* gJump = nullptr;     // the "je" of the skip
unsigned char  gOriginal[2]{};      // its bytes
bool           gPatched  = false;
bool           gScanned  = false;

bool writeCode(unsigned char* at, unsigned char const* bytes) {
    DWORD old = 0;
    if (!VirtualProtect(at, 2, PAGE_EXECUTE_READWRITE, &old)) return false;
    if ((reinterpret_cast<uintptr_t>(at) & 1) == 0) {
        // one aligned 16-bit store: a thread running here sees either version
        InterlockedExchange16(reinterpret_cast<SHORT volatile*>(at), *reinterpret_cast<SHORT const*>(bytes));
    } else {
        at[0] = bytes[0];
        at[1] = bytes[1];
    }
    VirtualProtect(at, 2, old, &old);
    FlushInstructionCache(GetCurrentProcess(), at, 2);
    return true;
}

void findSelfSkip() {
    gScanned   = true;
    auto found = scan(kSelfSkipPattern);
    if (found.size() != 1) {
        logger().warn("tweakShowOwnNameTag: the local player check was found {} times; the feature is off", found.size());
        return;
    }
    unsigned char* at = found[0] + kJumpOffset;
    if (at[0] != 0x74) {
        logger().warn("tweakShowOwnNameTag: unexpected code at the local player check ({:02X}); the feature is off", at[0]);
        return;
    }
    gJump        = at;
    gOriginal[0] = at[0];
    gOriginal[1] = at[1];
    logger().info("tweakShowOwnNameTag: local player check found at +0x{:X}", static_cast<size_t>(at - reinterpret_cast<unsigned char*>(GetModuleHandleW(nullptr))));
}

void setSelfPatch(bool want) {
    if (want == gPatched || !gJump) return;
    static unsigned char const nop2[2] = {0x66, 0x90};
    if (writeCode(gJump, want ? nop2 : gOriginal)) gPatched = want;
}

void beforeRender(ll::event::BeforeUIRenderEvent&) {
    static long long last = 0;
    long long        now  = nowMs();
    if (now - last < 100) return;
    last      = now;
    bool want = on(opt::modMainToggle) && on(opt::tweakShowOwnNameTag);
    if (want && !gScanned) findSelfSkip();
    setSelfPatch(want && thirdPerson());
}

bool                   gHook = false;
ll::event::ListenerPtr gListener;

} // namespace

bool install() {
    if (!gHook) gHook = NameTagExtractHook::hook(true) == 0;
    if (!gListener) gListener = ll::event::EventBus::getInstance().emplaceListener<ll::event::BeforeUIRenderEvent>(beforeRender);
    return gHook;
}

void uninstall() {
    setSelfPatch(false);
    if (gListener) {
        ll::event::EventBus::getInstance().removeListener(gListener);
        gListener = nullptr;
    }
    if (gHook && NameTagExtractHook::unhook(true)) gHook = false;
}

} // namespace item_scroller::name_tags
