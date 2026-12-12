#pragma once

#include <string>
#include <string_view>
#include <vector>

// The texts of the mod (lang/<code>.json next to the DLL), after MiniHUD for
// LeviLamina (src/util/Lang.cpp, LGPL-3.0, the same author). A key missing in
// a language falls back to en_US, then to the key itself.
namespace item_scroller::lang {

struct Language {
    char const* code; // "auto" follows the game
    char const* name; // in its own language ("" for auto)
};
// The languages to choose from, the same as in MiniHUD.
std::vector<Language> const& languages();

// setting: "auto" or a language code. Call often: it also follows a change of
// the game language. Does nothing when nothing changed.
void refresh(std::string const& setting);
std::string code();

bool        has(std::string_view key);
std::string tr(std::string_view key);
// Replaces %s (in order) or %1$s, %2$s ... with the arguments.
std::string tr(std::string_view key, std::vector<std::string> const& args);

} // namespace item_scroller::lang
