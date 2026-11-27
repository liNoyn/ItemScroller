#include "Movement.h"

#include <atomic>
#include <chrono>

#include <Windows.h>

#include "ll/api/memory/Hook.h"
#include "ll/api/service/TargetedBedrock.h"

#include "mc/client/entity/systems/ClientInputUpdateSystem.h"
#include "mc/client/game/ClientInstance.h"
#include "mc/client/input/ClientMoveInputHandler.h"
#include "mc/entity/components/MoveInputComponent.h"
#include "mc/entity/components/RawMoveInputComponent.h"
#include "mc/input/MoveInputState.h"

#include "Config.h"

namespace item_scroller::movement {

namespace {

// Java: Minecraft.setScreen(null) -> MouseHandler.grabMouse() -> KeyMapping.setAll()
// reads the physical key state again, so keys held through a screen that was
// opened and closed automatically keep working. Bedrock drops them; they are
// fed back here, in gameplay only, until released. Nothing else about the
// player's movement is touched.
struct Key {
    int                  vk;
    MoveInputState::Flag flag;
};

// Default keyboard layout.
constexpr Key kKeys[] = {
    {'W', MoveInputState::Flag::Up},
    {'S', MoveInputState::Flag::Down},
    {'A', MoveInputState::Flag::Left},
    {'D', MoveInputState::Flag::Right},
    {VK_SPACE, MoveInputState::Flag::JumpDown},
    {VK_LSHIFT, MoveInputState::Flag::SneakDown},
    {VK_LCONTROL, MoveInputState::Flag::SprintDown},
};
constexpr size_t kKeyCount = sizeof(kKeys) / sizeof(kKeys[0]);

std::atomic<unsigned>  gCarried{0}; // bit per kKeys entry
std::atomic<long long> gSince{0};

long long nowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

bool held(int vk) { return (GetAsyncKeyState(vk) & 0x8000) != 0; }

bool inGameplay(ClientInstance& client) {
    try {
        auto top = client.getTopScreenName();
        return top.starts_with("hud_screen") || top.starts_with("in_game_play_screen");
    } catch (...) {
        return false;
    }
}

LL_STATIC_HOOK(
    CarryMovementHook,
    ll::memory::HookPriority::Normal,
    &ClientInputUpdateSystem::extractRawHIDInput,
    void,
    MovementAbilitiesComponent const&       abilities,
    MoveInputComponent const&               input,
    ActorDataFlagComponent const&           flags,
    RawMoveInputComponent&                  raw,
    Optional<SneakingComponent const>       sneaking,
    Optional<WasInWaterFlagComponent const> water
) {
    unsigned carried = gCarried.load();
    // AmaTweaks tweakHoldForward / Back / Left / Right: the keys stay pressed
    unsigned hold = 0;
    if (on(opt::modMainToggle)) {
        if (on(opt::tweakHoldForward)) hold |= 1u << 0;
        if (on(opt::tweakHoldBack)) hold |= 1u << 1;
        if (on(opt::tweakHoldLeft)) hold |= 1u << 2;
        if (on(opt::tweakHoldRight)) hold |= 1u << 3;
    }
    if (carried || hold) {
        try {
            auto client = ll::service::getClientInstance();
            // drop keys that were released; give up after a minute
            unsigned still = 0;
            for (size_t i = 0; i < kKeyCount; ++i) {
                if ((carried & (1u << i)) && held(kKeys[i].vk)) still |= 1u << i;
            }
            if (nowMs() - gSince.load() > 60000) still = 0;
            if (still != carried) gCarried = still;
            still |= hold;
            if (still && client && inGameplay(*client) && ClientMoveInputHandler::getMoveInput(*client) == &input) {
                // a transient copy: the player's own stored input is never changed
                auto augmented = input;
                for (size_t i = 0; i < kKeyCount; ++i) {
                    if (still & (1u << i)) augmented.mRawInputState->mFlagValues->set(static_cast<size_t>(kKeys[i].flag));
                }
                origin(abilities, augmented, flags, raw, sneaking, water);
                return;
            }
        } catch (...) {}
    }
    origin(abilities, input, flags, raw, sneaking, water);
}

bool gInstalled = false;

} // namespace

void carry() {
    unsigned bits = 0;
    for (size_t i = 0; i < kKeyCount; ++i) {
        if (held(kKeys[i].vk)) bits |= 1u << i;
    }
    // keep keys already being carried (a second auto screen right after the first)
    gCarried = gCarried.load() | bits;
    gSince   = nowMs();
}

bool install() {
    if (!gInstalled) gInstalled = CarryMovementHook::hook(true) == 0;
    return gInstalled;
}

void uninstall() {
    if (gInstalled && CarryMovementHook::unhook(true)) gInstalled = false;
    gCarried = 0;
}

} // namespace item_scroller::movement
