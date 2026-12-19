#pragma once

#include <cstdint>
#include <filesystem>
#include <vector>

// The images of Java's screen, packed into one RGBA8 atlas:
//  - malilib's icons (gui/malilib_widgets.png next to the DLL, LGPL-3.0)
//  - Java's button, read at run time from a Java Edition jar installed on
//    this PC (Mojang's images are not shipped with the mod)
namespace item_scroller::sprites {

constexpr int kWidth = 256, kHeight = 320;
constexpr int kButtonW = 200, kButtonH = 20;
constexpr int kButtonV = 256, kHoverV = 276, kDisabledV = 296; // rows of the three buttons

struct Atlas {
    std::vector<uint32_t> pixels; // empty: nothing could be loaded
    bool                  icons   = false;
    bool                  buttons = false; // a Java jar was found
};
Atlas load(std::filesystem::path const& modDir);

} // namespace item_scroller::sprites
