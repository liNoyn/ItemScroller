#include "Lang.h"

#include "mod/ItemScrollerMod.h"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <unordered_map>

#include "nlohmann/json.hpp"

#include "mc/locale/I18n.h"
#include "mc/locale/Localization.h"

namespace item_scroller::lang {

namespace {

using Map = std::unordered_map<std::string, std::string>;
struct Tables {
    std::string code;
    Map         current;  // empty for en_US
    Map         fallback; // en_US
};

std::mutex                    gMutex;
std::shared_ptr<Tables const> gTables = std::make_shared<Tables>();

std::shared_ptr<Tables const> tables() {
    std::lock_guard lock(gMutex);
    return gTables;
}

std::string lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

Map readFile(std::string const& code) {
    Map out;
    try {
        std::ifstream in(ItemScrollerMod::getInstance().getSelf().getModDir() / "lang" / (code + ".json"), std::ios::binary);
        if (!in) {
            ItemScrollerMod::getInstance().getSelf().getLogger().warn("lang/{}.json not found", code);
            return out;
        }
        auto j = nlohmann::json::parse(in, nullptr, false);
        if (!j.is_object()) return out;
        for (auto const& [k, v] : j.items()) {
            if (v.is_string()) out.emplace(k, v.get<std::string>());
        }
    } catch (...) {}
    return out;
}

std::string resolve(std::string const& setting) {
    std::string s = lower(setting);
    for (auto const& l : languages()) {
        if (s != "auto" && s == lower(l.code)) return l.code;
    }
    std::string game;
    try {
        game = lower(getI18n().getCurrentLanguage()->mCode);
    } catch (...) {}
    if (game.starts_with("ja")) return "ja_JP";
    if (game.starts_with("ko")) return "ko_KR";
    if (game == "zh_tw" || game == "zh_hk" || game == "zh_mo" || game.starts_with("zh_hant")) return "zh_TW";
    if (game.starts_with("zh")) return "zh_CN";
    return "en_US";
}

} // namespace

std::vector<Language> const& languages() {
    static std::vector<Language> const v{
        {"auto", ""},
        {"en_US", "English"},
        {"ja_JP", "日本語"},
        {"zh_CN", "简体中文"},
        {"zh_TW", "繁體中文"},
        {"ko_KR", "한국어"},
    };
    return v;
}

void refresh(std::string const& setting) {
    auto const want = resolve(setting);
    auto const old  = tables();
    if (want == old->code) return;
    auto t      = std::make_shared<Tables>();
    t->code     = want;
    t->fallback = old->fallback.empty() ? readFile("en_US") : old->fallback;
    if (want != "en_US") t->current = readFile(want);
    std::lock_guard lock(gMutex);
    gTables = std::move(t);
}

std::string code() { return tables()->code; }

bool has(std::string_view key) {
    auto const        t = tables();
    std::string const k(key);
    return t->current.contains(k) || t->fallback.contains(k);
}

std::string tr(std::string_view key) {
    auto const  t = tables();
    std::string k(key);
    if (auto it = t->current.find(k); it != t->current.end()) return it->second;
    if (auto it = t->fallback.find(k); it != t->fallback.end()) return it->second;
    return k;
}

std::string tr(std::string_view key, std::vector<std::string> const& args) {
    std::string const s = tr(key);
    std::string       out;
    size_t            next = 0;
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '%' && i + 1 < s.size()) {
            if (s[i + 1] == 's') {
                if (next < args.size()) out += args[next];
                ++next;
                ++i;
                continue;
            }
            if (i + 3 < s.size() && s[i + 1] >= '1' && s[i + 1] <= '9' && s[i + 2] == '$' && s[i + 3] == 's') {
                if (size_t const n = static_cast<size_t>(s[i + 1] - '1'); n < args.size()) out += args[n];
                i += 3;
                continue;
            }
        }
        out += s[i];
    }
    return out;
}

} // namespace item_scroller::lang
