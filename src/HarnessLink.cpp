#include "HarnessLink.h"

#include "Config.h"
#include "Lang.h"
#include "Scroller.h"
#include "mod/ItemScrollerMod.h"

#include "harness/harness.hpp"
#include "harness/keys.h"

#include <algorithm>
#include <cctype>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace item_scroller::harness_link {

namespace {

harness::Client          gClient;
std::string              gLang;
std::vector<std::string> gTold; // per opt::Id: the keys Harness knows
int                      gPressIn = 0; // frames until MiniHUD is asked, 0: not

constexpr char kMiniHud[] = "minihud:hotkeys/openconfiggui";

std::string nameOf(Option const& o) {
    std::string out = "itemscroller:";
    for (char const* c = o.name; *c; ++c) out += static_cast<char>(std::tolower(static_cast<unsigned char>(*c)));
    return out;
}

std::string labelOf(Option const& o) { return lang::tr(std::string("itemscroller.config.name.") + o.name); }

std::string tabOf(Tab tab) {
    char const* key = tab == Tab::Generic ? "generic" : tab == Tab::Toggles ? "toggles" : nullptr;
    if (key) return lang::tr(std::string("itemscroller.gui.tab.") + key);
    return tab == Tab::TweakerMore ? "TweakerMore" : "AmaTweaks";
}

std::string keyText(std::string const& storage) {
    std::string out;
    for (int vk : hotkey::parse(storage).keys) {
        char name[16];
        if (!Harness_KeyNameOf(vk, name, sizeof(name))) continue;
        if (!out.empty()) out += ",";
        out += name;
    }
    return out;
}

// In the spelling of itemscroller.json; nullopt when it holds a key that file cannot.
std::optional<std::string> storageOf(std::string_view text) {
    hotkey::Combo combo;
    while (!text.empty()) {
        auto const  end = std::min(text.find_first_of(",+"), text.size());
        std::string name;
        for (char c : text.substr(0, end)) {
            if (c != ' ') name += static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        }
        text.remove_prefix(std::min(end + 1, text.size()));
        if (name.empty()) continue;
        if (name == "CONTROL" || name == "SHIFT" || name == "ALT") name.insert(0, "LEFT_");
        int const vk = Harness_KeyCodeOf(name.c_str(), name.size());
        if (vk == 0 || hotkey::parse(hotkey::keyName(vk)).keys != std::vector<int>{vk}) return std::nullopt;
        if (std::find(combo.keys.begin(), combo.keys.end(), vk) == combo.keys.end()) combo.keys.push_back(vk);
    }
    return hotkey::toStorage(combo);
}

// The options that are texts, as others may read them from any thread.
std::mutex               gTextMutex;
std::vector<std::string> gTexts;

void keepTexts() {
    std::lock_guard lock(gTextMutex);
    gTexts.clear();
    for (auto const& o : options()) gTexts.push_back(o.keys);
}
std::string textOf(opt::Id id) {
    std::lock_guard lock(gTextMutex);
    return gTexts[id];
}

// Options belong to the UI thread: a change waits for the next frame.
template <class F>
bool change(F&& f) {
    return gClient.runOnMainThread([f = std::forward<F>(f)] {
        f();
        saveConfig();
    }) == HARNESS_OK;
}

void share(opt::Id id) {
    Option& o     = option(id);
    auto    name  = nameOf(o);
    auto    label = labelOf(o);
    if (o.kind == Kind::Hotkey) {
        std::function<void()> press;
        if (scroller::canPress(id)) press = [id] { scroller::press(id); };
        bool const     anywhere = id != opt::openConfigGui && scroller::canPress(id);
        uint32_t const contexts = o.inGame ? HARNESS_KEY_IN_GAME : anywhere ? 0 : HARNESS_KEY_IN_SCREEN;
        gTold[id]               = o.keys;
        gClient.addKey(name.c_str(), ("Item Scroller: " + label).c_str(), keyText(o.keys).c_str(), std::move(press), [&o](char const* text) {
            auto keys = storageOf(text);
            return keys && change([&o, keys = *keys] { o.keys = keys; });
        }, contexts);
        return;
    }
    auto const key = std::string("itemscroller.config.comment.") + o.name;
    auto const tip = lang::has(key) ? lang::tr(key) : std::string(o.comment);
    auto const tab = tabOf(o.tab);
    if (o.kind == Kind::Bool)
        gClient.addToggle(
            name.c_str(), label.c_str(), [&o] { return o.b; }, [&o](bool v) { return change([&o, v] { o.b = v; }); }, tab.c_str(), tip.c_str()
        );
    if (o.kind == Kind::List)
        gClient.addString(
            name.c_str(), label.c_str(), [id] { return textOf(id); },
            [&o](char const* v) { return change([&o, v = std::string(v)] { o.keys = v; }); }, tab.c_str(), tip.c_str()
        );
    if (o.kind == Kind::Language) {
        std::vector<std::string> codes, names;
        for (auto const& l : lang::languages()) codes.push_back(l.code), names.push_back(*l.name ? l.name : lang::tr("itemscroller.gui.label.language_auto"));
        gClient.addEnum(
            name.c_str(), label.c_str(), names,
            [id, codes] {
                auto const it = std::find(codes.begin(), codes.end(), textOf(id));
                return it == codes.end() ? int64_t{0} : static_cast<int64_t>(it - codes.begin());
            },
            [&o, codes](int64_t v) { return change([&o, code = codes[static_cast<size_t>(v)]] { o.keys = code; }); }, tab.c_str(), tip.c_str()
        );
    }
    if (o.kind == Kind::Int)
        gClient.addInt(
            name.c_str(), label.c_str(), o.min, o.max, [&o] { return int64_t{o.i}; },
            [&o](int64_t v) { return change([&o, v] { o.i = static_cast<int>(v); }); }, tab.c_str(), tip.c_str()
        );
}

} // namespace

void connect() {
    gLang = lang::code();
    if (!gClient.connect("ItemScroller", ITEMSCROLLER_VERSION)) return;
    gTold.assign(opt::COUNT, {});
    keepTexts();
    for (int i = 0; i < opt::COUNT; ++i) {
        if (!noEffect(static_cast<opt::Id>(i))) share(static_cast<opt::Id>(i));
    }
    ItemScrollerMod::getInstance().getSelf().getLogger().info("Connected to Harness");
}

void disconnect() { (void)gClient.close(); }

bool hasMiniHud() {
    if (!gClient) return false;
    auto const keys = gClient.readKeys();
    return std::any_of(keys.begin(), keys.end(), [](auto const& key) { return key.name == kMiniHud; });
}

void pressMiniHud() { gPressIn = 20; }

void onFrame() {
    if (gClient && gPressIn > 0 && --gPressIn == 0) (void)gClient.pressKey(kMiniHud);
    if (!gClient || lang::code() == gLang) return;
    disconnect(); // the labels change
    connect();
}

void onConfigSaved() {
    if (!gClient) return;
    keepTexts();
    for (int i = 0; i < opt::COUNT; ++i) {
        auto const& o = option(static_cast<opt::Id>(i));
        if (o.kind != Kind::Hotkey || o.keys == gTold[i]) continue;
        gTold[i] = o.keys;
        (void)gClient.updateKey(nameOf(o).c_str(), keyText(o.keys).c_str());
    }
}

} // namespace item_scroller::harness_link
