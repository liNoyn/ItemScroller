#pragma once

#include <string>
#include <string_view>
#include <vector>

namespace item_scroller::hotkey {

// malilib-style keybind: a set of Windows virtual-key codes (mouse buttons included:
// BUTTON_1 = VK_LBUTTON, BUTTON_2 = VK_RBUTTON, BUTTON_3 = VK_MBUTTON ...).
// Stored as "LEFT_CONTROL,C"; displayed as "LEFT_CONTROL + C".
struct Combo {
    std::vector<int> keys;
    [[nodiscard]] bool empty() const { return keys.empty(); }
    bool               operator==(Combo const&) const = default;
};

Combo       parse(std::string_view storage);
std::string toStorage(Combo const& combo);
std::string toDisplay(Combo const& combo);
std::string keyName(int vk);

bool isMouse(int vk);
// VK_CONTROL/VK_SHIFT/VK_MENU -> the left/right variant currently held
int  normalizeKey(int vk);
bool keyHeld(int vk);
// Key events the game received (down incl. auto-repeat / up). A key counts as held
// when Windows says so or when its events say so: with some global shortcuts
// (Ctrl+Alt+C ...) GetAsyncKeyState reports a held key as released.
void noteKeyEvent(int vk, bool down);

// Snapshot of every key / mouse button currently held (left/right modifiers distinguished).
std::vector<int> heldKeys();

// allowExtra = malilib "allow extra keys". `alsoHeld` is added to the held set
// (the key whose press event is being handled).
bool active(Combo const& combo, bool allowExtra, int alsoHeld = 0);
// True when pressing `vk` activates the combo.
bool pressedBy(Combo const& combo, int vk, bool allowExtra);

} // namespace item_scroller::hotkey
