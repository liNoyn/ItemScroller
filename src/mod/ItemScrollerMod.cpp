#include "Ama.h"
#include "mod/ItemScrollerMod.h"

#include "Config.h"
#include "Crafting.h"
#include "HarnessLink.h"
#include "MenuLink.h"
#include "Scroller.h"
#include "Trading.h"

#include "ll/api/mod/RegisterHelper.h"

namespace item_scroller {

ItemScrollerMod& ItemScrollerMod::getInstance() {
    static ItemScrollerMod instance;
    return instance;
}

bool ItemScrollerMod::reloadConfig() {
    loadConfig();
    return true;
}

bool ItemScrollerMod::load() {
    getSelf().getLogger().setFlushLevel(ll::io::LogLevel::Info); // keep the log on disk if the game crashes
    reloadConfig();
    // until a world is joined the global files are used
    crafting::onWorldJoin("");
    trading::onWorldJoin("");
    // The game registers its input button handlers while starting up; the
    // AmaTweaks "use" button capture has to be in place before that.
    ama::install();
    getSelf().getLogger().info("Item Scroller loaded (config: {})", (getSelf().getConfigDir() / "itemscroller.json").string());
    return true;
}

bool ItemScrollerMod::enable() {
    if (!scroller::install()) {
        getSelf().getLogger().error("Failed to install hooks; Item Scroller is disabled");
        scroller::uninstall();
        return false;
    }
    harness_link::connect();
    getSelf().getLogger().info("Item Scroller enabled");
    return true;
}

bool ItemScrollerMod::disable() {
    harness_link::disconnect();
    menu_link::disconnect();
    scroller::uninstall();
    crafting::save();
    trading::save();
    saveConfig();
    return true;
}

} // namespace item_scroller

LL_REGISTER_MOD(item_scroller::ItemScrollerMod, item_scroller::ItemScrollerMod::getInstance());
