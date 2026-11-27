#pragma once

#include "ll/api/mod/NativeMod.h"

namespace item_scroller {

class ItemScrollerMod {
public:
    static ItemScrollerMod& getInstance();

    ItemScrollerMod() : mSelf(*ll::mod::NativeMod::current()) {}

    [[nodiscard]] ll::mod::NativeMod& getSelf() const { return mSelf; }

    bool load();
    bool enable();
    bool disable();

    bool reloadConfig();

private:
    ll::mod::NativeMod& mSelf;
};

} // namespace item_scroller
