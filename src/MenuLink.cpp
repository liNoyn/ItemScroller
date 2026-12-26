#include "MenuLink.h"

#include <array>
#include <atomic>
#include <chrono>
#include <string>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include "ll/api/service/TargetedBedrock.h"
#include "mc/client/game/ClientInstance.h"
#include "mc/client/gui/screens/interfaces/ISceneStack.h"
#include "mc/client/player/LocalPlayer.h"

#include "modmenu/ModMenuApi.h" // third_party/modmenu (MIT): a plain C table, looked up at run time

namespace item_scroller::menu_link {

namespace {

using Clock = std::chrono::steady_clock;

constexpr char    kName[] = "ItemScroller"; // "name" in manifest.json
std::atomic<bool> gWanted{false};
bool              gOffered = false;
Clock::time_point gGiveUp{};

// ModMenu and ModMenuBE share the table. Either may be installed, or both; they are loaded before the mods of LeviLamina.
std::array<ModMenuApi const*, 2> const& menus() {
    static auto const apis = [] {
        auto const find = [](wchar_t const* name) -> ModMenuApi const* {
            HMODULE const dll = GetModuleHandleW(name);
            auto const    get = dll ? reinterpret_cast<ModMenu_GetApiFn>(reinterpret_cast<void*>(GetProcAddress(dll, "ModMenu_GetApi"))) : nullptr;
            return get ? get(1) : nullptr;
        };
        return std::array{find(L"ModMenu.dll"), find(L"ModMenuBE.dll")};
    }();
    return apis;
}

bool anyMenu() { return menus()[0] || menus()[1]; }

// Render thread, once ModMenu has closed.
void open(void*) { gWanted = true; }

void offer(bool possible) {
    if (possible == gOffered) return;
    gOffered = possible;
    for (auto const* menu : menus()) {
        if (!menu) continue;
        // ModMenuBE refuses a null function, so the entry is removed there instead.
        if (!menu->setExternalScreen(kName, possible ? &open : nullptr, nullptr) && !possible) menu->unregister(kName);
    }
}

} // namespace

bool onFrame() {
    if (!anyMenu()) return false;
    auto ci = ll::service::getClientInstance();
    bool const inWorld = ci && ci->getLocalPlayer() != nullptr;
    offer(ci && (inWorld || ci->getTopScreenName() == "start_screen")); // the title screen too
    if (!gWanted) {
        gGiveUp = {};
        return false;
    }
    auto const now = Clock::now();
    if (gGiveUp == Clock::time_point{}) gGiveUp = now + std::chrono::seconds(3);
    if (!gOffered || now > gGiveUp) {
        gWanted = false;
        return false;
    }
    std::string const top = ci->getTopScreenName();
    if (top == (inWorld ? "hud_screen" : "start_screen")) {
        gWanted = false;
        return true;
    }
    auto stack = ci->getClientSceneStack();
    if (top == "pause_screen" && stack->getScheduledPopCount() == 0) stack->schedulePopScreenWithExpectedNames({"pause_screen"});
    return false;
}

void disconnect() {
    offer(false);
    gWanted = false;
}

} // namespace item_scroller::menu_link
