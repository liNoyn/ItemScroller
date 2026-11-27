#include "Hotkey.h"

#include <chrono>

#include <atomic>

#include <algorithm>
#include <cctype>

#include <Windows.h>

namespace item_scroller::hotkey {

namespace {

struct Named {
    char const* name;
    int         vk;
};

// GLFW-style names as used by malilib.
constexpr Named kNames[] = {
    {"BUTTON_1", VK_LBUTTON},
    {"BUTTON_2", VK_RBUTTON},
    {"BUTTON_3", VK_MBUTTON},
    {"BUTTON_4", VK_XBUTTON1},
    {"BUTTON_5", VK_XBUTTON2},
    {"LEFT_CONTROL", VK_LCONTROL},
    {"RIGHT_CONTROL", VK_RCONTROL},
    {"LEFT_SHIFT", VK_LSHIFT},
    {"RIGHT_SHIFT", VK_RSHIFT},
    {"LEFT_ALT", VK_LMENU},
    {"RIGHT_ALT", VK_RMENU},
    {"SPACE", VK_SPACE},
    {"TAB", VK_TAB},
    {"ENTER", VK_RETURN},
    {"BACKSPACE", VK_BACK},
    {"ESCAPE", VK_ESCAPE},
    {"INSERT", VK_INSERT},
    {"DELETE", VK_DELETE},
    {"HOME", VK_HOME},
    {"END", VK_END},
    {"PAGE_UP", VK_PRIOR},
    {"PAGE_DOWN", VK_NEXT},
    {"UP", VK_UP},
    {"DOWN", VK_DOWN},
    {"LEFT", VK_LEFT},
    {"RIGHT", VK_RIGHT},
    {"CAPS_LOCK", VK_CAPITAL},
    {"KP_0", VK_NUMPAD0},
    {"KP_1", VK_NUMPAD1},
    {"KP_2", VK_NUMPAD2},
    {"KP_3", VK_NUMPAD3},
    {"KP_4", VK_NUMPAD4},
    {"KP_5", VK_NUMPAD5},
    {"KP_6", VK_NUMPAD6},
    {"KP_7", VK_NUMPAD7},
    {"KP_8", VK_NUMPAD8},
    {"KP_9", VK_NUMPAD9},
    {"MINUS", VK_OEM_MINUS},
    {"EQUAL", VK_OEM_PLUS},
    {"LEFT_BRACKET", VK_OEM_4},
    {"RIGHT_BRACKET", VK_OEM_6},
    {"SEMICOLON", VK_OEM_1},
    {"APOSTROPHE", VK_OEM_7},
    {"COMMA", VK_OEM_COMMA},
    {"PERIOD", VK_OEM_PERIOD},
    {"SLASH", VK_OEM_2},
    {"GRAVE_ACCENT", VK_OEM_3},
    {"BACKSLASH", VK_OEM_5},
};

} // namespace

// Generic modifier codes are never reported; we use the left/right variants.
int normalizeKey(int vk) {
    switch (vk) {
    case VK_CONTROL:
        return GetAsyncKeyState(VK_RCONTROL) & 0x8000 ? VK_RCONTROL : VK_LCONTROL;
    case VK_SHIFT:
        return GetAsyncKeyState(VK_RSHIFT) & 0x8000 ? VK_RSHIFT : VK_LSHIFT;
    case VK_MENU:
        return GetAsyncKeyState(VK_RMENU) & 0x8000 ? VK_RMENU : VK_LMENU;
    default:
        return vk;
    }
}

namespace {

int lookup(std::string const& token) {
    if (token.size() == 1 && std::isalnum(static_cast<unsigned char>(token[0]))) {
        return std::toupper(static_cast<unsigned char>(token[0]));
    }
    if (token.size() >= 2 && token[0] == 'F' && std::all_of(token.begin() + 1, token.end(), ::isdigit)) {
        int n = std::stoi(token.substr(1));
        if (n >= 1 && n <= 24) return VK_F1 + n - 1;
    }
    for (auto const& n : kNames) {
        if (token == n.name) return n.vk;
    }
    // tolerate the older short names
    if (token == "CTRL") return VK_LCONTROL;
    if (token == "SHIFT") return VK_LSHIFT;
    if (token == "ALT") return VK_LMENU;
    return 0;
}

} // namespace

bool isMouse(int vk) {
    return vk == VK_LBUTTON || vk == VK_RBUTTON || vk == VK_MBUTTON || vk == VK_XBUTTON1 || vk == VK_XBUTTON2;
}

Combo parse(std::string_view text) {
    Combo       combo;
    std::string token;
    auto        flush = [&] {
        std::string t;
        for (char c : token) {
            if (c != ' ') t.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(c))));
        }
        if (!t.empty()) {
            if (int vk = lookup(t); vk && std::find(combo.keys.begin(), combo.keys.end(), vk) == combo.keys.end()) {
                combo.keys.push_back(vk);
            }
        }
        token.clear();
    };
    for (char c : text) {
        if (c == ',' || c == '+') flush();
        else token.push_back(c);
    }
    flush();
    return combo;
}

std::string keyName(int vk) {
    if ((vk >= 'A' && vk <= 'Z') || (vk >= '0' && vk <= '9')) return std::string(1, static_cast<char>(vk));
    if (vk >= VK_F1 && vk <= VK_F24) return "F" + std::to_string(vk - VK_F1 + 1);
    for (auto const& n : kNames) {
        if (n.vk == vk) return n.name;
    }
    return "KEY_" + std::to_string(vk);
}

std::string toStorage(Combo const& combo) {
    std::string out;
    for (int vk : combo.keys) {
        if (!out.empty()) out += ",";
        out += keyName(vk);
    }
    return out;
}

std::string toDisplay(Combo const& combo) {
    if (combo.empty()) return "NONE";
    std::string out;
    for (int vk : combo.keys) {
        if (!out.empty()) out += " + ";
        out += keyName(vk);
    }
    return out;
}

namespace {
std::atomic<long long> gDownAt[256]; // last down / repeat event, ms; 0 = released

long long nowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
} // namespace

void noteKeyEvent(int vk, bool down) {
    if (vk <= 0 || vk >= 256) return;
    gDownAt[vk] = down ? nowMs() : 0;
    // the generic modifier codes stand for their left / right keys as well
    if (vk == VK_CONTROL) gDownAt[VK_LCONTROL] = gDownAt[vk].load();
    if (vk == VK_MENU) gDownAt[VK_LMENU] = gDownAt[vk].load();
    if (vk == VK_SHIFT) gDownAt[VK_LSHIFT] = gDownAt[vk].load();
}

bool keyHeld(int vk) {
    if (vk == 0) return false;
    if (GetAsyncKeyState(vk) & 0x8000) return true;
    if (vk < 0 || vk >= 256) return false;
    // held by its events: the repeat events come every ~30 ms while it is held
    long long at = gDownAt[vk].load();
    return at != 0 && nowMs() - at < 700;
}

// Only keys that can be part of a keybind are considered. Scanning every code
// misreports IME / OEM keys on Japanese keyboards (VK_DBE_*, VK_KANA ...) as
// held, which made every exact ("no extra keys") combo fail.
bool bindable(int vk) {
    if ((vk >= 'A' && vk <= 'Z') || (vk >= '0' && vk <= '9') || (vk >= VK_F1 && vk <= VK_F24)) return true;
    for (auto const& n : kNames) {
        if (n.vk == vk) return true;
    }
    return false;
}

std::vector<int> heldKeys() {
    std::vector<int> out;
    for (int vk = 1; vk < 255; ++vk) {
        if (bindable(vk) && keyHeld(vk)) out.push_back(vk);
    }
    return out;
}

bool active(Combo const& combo, bool allowExtra, int alsoHeld) {
    if (combo.empty()) return false;
    auto held = heldKeys();
    if (alsoHeld) {
        alsoHeld = normalizeKey(alsoHeld);
        if (std::find(held.begin(), held.end(), alsoHeld) == held.end()) held.push_back(alsoHeld);
    }
    for (int k : combo.keys) {
        if (std::find(held.begin(), held.end(), k) == held.end()) return false;
    }
    if (allowExtra) return true;
    for (int k : held) {
        if (std::find(combo.keys.begin(), combo.keys.end(), k) == combo.keys.end()) return false;
    }
    return true;
}

bool pressedBy(Combo const& combo, int vk, bool allowExtra) {
    vk = normalizeKey(vk);
    if (std::find(combo.keys.begin(), combo.keys.end(), vk) == combo.keys.end()) return false;
    return active(combo, allowExtra, vk);
}

} // namespace item_scroller::hotkey
