// Hide screens that are processed automatically (TweakerMore auto clean / fill /
// villager trade) so they don't flash before closing.
//
// The screen keeps running but renders into a context that draws nothing, so
// neither the screen nor its opening animation is ever visible.

#include "Suppress.h"

#include "Config.h"
#include "Crafting.h"
#include "Inv.h"
#include "Movement.h"
#include "Trading.h"
#include "mod/ItemScrollerMod.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <memory>

#include <Windows.h>

#include "ll/api/event/EventBus.h"
#include "ll/api/event/ListenerBase.h"
#include "ll/api/memory/Hook.h"
#include "ll/api/service/TargetedBedrock.h"
#include "mc/client/game/ClientInstance.h"

#include "Overlay.h" // UIRenderEvent.h (no include guard of its own)

#include "mc/client/gui/UITextureInfoPtr.h"
#include "mc/client/gui/VisibilityFlag.h"
#include "mc/client/gui/controls/UIRenderContext.h"
#include "mc/deps/input/RectangleArea.h"
#include "mc/deps/minecraft_renderer/renderer/TexturePtr.h"
#include "mc/client/gui/controls/UIControl.h"
#include "mc/client/gui/controls/VisualTree.h"
#include "mc/client/gui/screens/ScreenView.h"
#include "mc/client/gui/screens/controllers/ContainerScreenController.h"
#include "mc/world/containers/managers/controllers/ContainerManagerController.h"

namespace item_scroller::suppress {

namespace {

std::atomic<ScreenController const*> gHidden{nullptr};
std::atomic<ScreenController const*> gLeft{nullptr};
std::atomic<bool>                    gGameplayTop{true}; // HUD on top (mouse grabbed)
std::atomic<long long>               gDeadline{0};

// root control we made invisible, and its previous visibility
std::weak_ptr<UIControl> gRoot;
ui::VisibilityFlag       gRootWas = ui::VisibilityFlag::None;

// Never hide a screen for longer than this, whatever happens.
constexpr long long kMaxHiddenMs = 3000;

ll::event::ListenerPtr gBeforeRender;

std::atomic<ScreenController const*> gEntered{nullptr};

long long nowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

bool isStorage(std::string const& n) {
    for (auto const* part : {"container", "barrel", "shulker", "hopper", "dispenser", "dropper", "chest"}) {
        if (n.find(part) != std::string::npos) return true;
    }
    return false;
}

// tweakAutoRestockInventory has work only with a non-full inventory stack of a listed item.
bool restockNeeded(ContainerManagerController& mgr) {
    std::vector<std::string> list;
    std::string              part;
    for (char c : option(opt::inventoryRestockList).keys + ",") {
        if (c == ',') {
            auto b = part.find_first_not_of(' '), e = part.find_last_not_of(' ');
            if (b != std::string::npos) {
                auto id = part.substr(b, e - b + 1);
                if (id.find(':') == std::string::npos) id = "minecraft:" + id;
                list.push_back(id);
            }
            part.clear();
        } else part += c;
    }
    for (auto const& c : inv::playerCollections(mgr)) {
        int size = mgr.getContainerSize(c);
        for (int i = 0; i < size; ++i) {
            auto const* st = inv::stackAt(mgr, {c, i});
            if (st && st->mCount < st->getMaxStackSize() && std::find(list.begin(), list.end(), st->getTypeName()) != list.end())
                return true;
        }
    }
    return false;
}

// Will one of the TweakerMore processors take over this screen?
bool willProcess(ContainerScreenController& screen) {
    if (!on(opt::modMainToggle)) return false;
    auto mgr = screen.mContainerManagerController;
    if (!mgr || mgr->mContainersClosed) return false;
    if (trading::isTradeScreen(*mgr)) return on(opt::enableVillagerTradeFeatures) && on(opt::autoVillagerTradeFavorites);
    // tweakAutoRestockInventory works without a screen (SilentRestock.cpp): a screen
    // that opens is one the player gets to use, so restocking never hides it.
    bool restock = false;
    (void)restockNeeded;
    if (!on(opt::autoCleanContainer) && !on(opt::autoFillContainer) && !on(opt::autoPutBackExistedItem) && !restock) return false;
    if (crafting::isCraftingScreen(*mgr)) return false;
    for (auto const& c : inv::outsideGroup(*mgr, "player")) {
        if (isStorage(c)) return true;
    }
    return false;
}

void restoreRoot() {
    if (auto root = gRoot.lock()) root->mVisible = gRootWas;
    gRoot.reset();
}

std::atomic<ScreenController const*> gRevealed{nullptr}; // decided: shown, never hidden again

void stop(ScreenController const* screen) {
    gRevealed                        = screen;
    ScreenController const* expected = screen;
    if (gHidden.compare_exchange_strong(expected, nullptr)) restoreRoot();
}

HWND    gWnd     = nullptr;
WNDPROC gOldProc = nullptr;

bool hiding();

HCURSOR gSavedCursor = nullptr;
bool    gNulled      = false;

// ---- config window cursor, as Praxis's StandaloneGuiHost does it ----
// Everything happens on the game window's thread (ShowCursor is per thread):
// opening releases the mouse and raises the display counter once; while open
// WM_SETCURSOR answers the arrow and the game may not grab the mouse again;
// closing returns exactly those counter steps, centers the cursor and gives the
// mouse back to the game. Losing focus closes the window.
constexpr UINT kConfigMessage = WM_APP + 0x4953; // "IS"
int            gShowCalls     = 0;
bool           gCursorOut     = false; // our counter steps are outstanding
bool           gForeground    = true;

void releaseCursorNow() {
    if (gCursorOut) return;
    if (auto client = ll::service::getClientInstance()) client->releaseMouse();
    ClipCursor(nullptr);
    gShowCalls = 0;
    int count  = -1;
    do {
        count = ShowCursor(TRUE);
        ++gShowCalls;
    } while (count < 0 && gShowCalls < 16);
    gCursorOut = true;
    SetCursor(LoadCursorW(nullptr, IDC_ARROW));
}

void restoreCursorNow(HWND wnd) {
    if (!gCursorOut) return;
    gCursorOut = false;
    while (gShowCalls > 0) {
        ShowCursor(FALSE);
        --gShowCalls;
    }
    if (!gForeground || GetForegroundWindow() != wnd) return;
    auto client = ll::service::getClientInstance();
    if (!client) return;
    std::string top;
    try {
        top = client->getTopScreenName();
    } catch (...) {}
    if (top.starts_with("hud_screen") || top.starts_with("in_game_play_screen")) {
        // the hidden cursor must not stay at a screen edge (auto-hidden taskbar)
        RECT rc{};
        if (IsWindow(wnd) && !IsIconic(wnd) && GetClientRect(wnd, &rc) && rc.right > rc.left && rc.bottom > rc.top) {
            POINT c{rc.left + (rc.right - rc.left) / 2, rc.top + (rc.bottom - rc.top) / 2};
            if (ClientToScreen(wnd, &c)) SetCursorPos(c.x, c.y);
        }
        SetCursor(nullptr);
        gNulled = true; // the next screen that shows the cursor gets the arrow back
        client->grabMouse();
    }
}

// ---- safety net: a screen that wants the cursor must show it ----
// Whatever left it hidden (a null cursor, or the display counter below zero),
// it is put back while a non-gameplay screen is on top and undone when gameplay
// takes the mouse again, so the game's own counter stays as it was.
constexpr WPARAM kRepair   = 2;
constexpr WPARAM kUnrepair = 3;
int              gRepairCalls = 0;

void repairCursorNow() {
    CURSORINFO ci{sizeof(ci)};
    bool       showing = GetCursorInfo(&ci) && (ci.flags & CURSOR_SHOWING);
    bool       none    = GetCursor() == nullptr;
    if (showing && !none) return;
    static int logs = 0;
    if (logs < 20) {
        ++logs;
        ItemScrollerMod::getInstance().getSelf().getLogger().info(
            "cursor: repaired a hidden cursor on a screen (showing {}, cursor null {}, nulled {}, hiding {}, config {}, our show calls {})",
            showing,
            none,
            gNulled,
            hiding(),
            overlay::gConfigOpen.load(),
            gShowCalls
        );
    }
    if (!showing) {
        int count = -1;
        do {
            count = ShowCursor(TRUE);
            ++gRepairCalls;
        } while (count < 0 && gRepairCalls < 16);
    }
    SetCursor(gSavedCursor ? gSavedCursor : LoadCursorW(nullptr, IDC_ARROW));
}

void unrepairCursorNow() {
    while (gRepairCalls > 0) {
        ShowCursor(FALSE);
        --gRepairCalls;
    }
}

LRESULT CALLBACK cursorProc(HWND wnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == kConfigMessage) {
        if (wp == kRepair) repairCursorNow();
        else if (wp == kUnrepair) unrepairCursorNow();
        else if (wp) releaseCursorNow();
        else restoreCursorNow(wnd);
        return 0;
    }
    if (msg == WM_KILLFOCUS || (msg == WM_ACTIVATEAPP && !wp)) {
        gForeground = false;
        if (overlay::gConfigOpen.load()) overlay::gConfigCloseRequest = true; // as Praxis: focus lost closes it
        restoreCursorNow(wnd);
    } else if (msg == WM_SETFOCUS || (msg == WM_ACTIVATEAPP && wp)) {
        gForeground = true;
    }
    if (overlay::gConfigOpen.load() && gCursorOut) {
        if (msg == WM_SETCURSOR && LOWORD(lp) == HTCLIENT) {
            SetCursor(LoadCursorW(nullptr, IDC_ARROW));
            return TRUE;
        }
        return CallWindowProcW(gOldProc, wnd, msg, wp, lp);
    }
    if (hiding()) {
        if (HCURSOR c = GetCursor()) gSavedCursor = c;
        gNulled = true;
        SetCursor(nullptr);
        if (msg == WM_SETCURSOR) return TRUE;
        return CallWindowProcW(gOldProc, wnd, msg, wp, lp);
    }
    LRESULT r = CallWindowProcW(gOldProc, wnd, msg, wp, lp);
    // The game sets its cursor only when it releases the mouse; give back the
    // one taken away while a screen was hidden when another screen shows it.
    if (!gGameplayTop.load() && GetCursor() == nullptr) {
        SetCursor(gSavedCursor ? gSavedCursor : LoadCursorW(nullptr, IDC_ARROW));
    }
    return r;
}

// While the config window is open the game may not take the mouse back
// (it grabs it again when the window is activated).
LL_TYPE_INSTANCE_HOOK(ConfigGrabMouseHook, ll::memory::HookPriority::Highest, ClientInstance, &ClientInstance::$grabMouse, void) {
    if (overlay::gConfigOpen.load()) return;
    origin();
}
bool gGrabHook = false;

void subclassWindow();
void subclassWindow() {
    if (gWnd) return;
    HWND  wnd = GetForegroundWindow();
    DWORD pid = 0;
    if (!wnd || !GetWindowThreadProcessId(wnd, &pid) || pid != GetCurrentProcessId()) return;
    wchar_t cls[64]{};
    GetClassNameW(wnd, cls, 64);
    if (std::wstring(cls) == L"ConsoleWindowClass") return;
    auto old = reinterpret_cast<WNDPROC>(SetWindowLongPtrW(wnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&cursorProc)));
    if (!old) return;
    gOldProc = old;
    gWnd     = wnd;
}

void unsubclassWindow() {
    if (!gWnd) return;
    if (reinterpret_cast<WNDPROC>(GetWindowLongPtrW(gWnd, GWLP_WNDPROC)) == &cursorProc) {
        SetWindowLongPtrW(gWnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(gOldProc));
        gWnd = nullptr;
    }
}

void beforeRender(ll::event::BeforeUIRenderEvent& event) {
    subclassWindow();
    try {
        if (auto client = ll::service::getClientInstance()) {
            auto top = client->getTopScreenName();
            bool gameplay = top.starts_with("hud_screen") || top.starts_with("in_game_play_screen");
            gGameplayTop  = gameplay;
            // A screen on top must show the cursor. Only a cursor still hidden on the
            // same screen at the next check is repaired: one frame after a screen
            // opens or while it closes, the game itself has not caught up yet, and a
            // screen opened for an automatic action (restock) is hidden a moment later.
            static long long   lastCheck   = 0;
            static bool        wasGameplay = true;
            static std::string suspectTop;
            long long          now = nowMs();
            if (gWnd && gameplay != wasGameplay) {
                wasGameplay = gameplay;
                suspectTop.clear();
                lastCheck = now;
                if (gameplay && gRepairCalls > 0) PostMessageW(gWnd, kConfigMessage, kUnrepair, 0);
            } else if (gWnd && now - lastCheck > 300) {
                lastCheck = now;
                bool hidden = false;
                if (gameplay) {
                    if (gRepairCalls > 0) PostMessageW(gWnd, kConfigMessage, kUnrepair, 0);
                } else if (!hiding() && !overlay::gConfigOpen.load() && GetForegroundWindow() == gWnd) {
                    CURSORINFO ci{sizeof(ci)};
                    hidden = GetCursorInfo(&ci) && (!(ci.flags & CURSOR_SHOWING) || ci.hCursor == nullptr);
                }
                if (!hidden) suspectTop.clear();
                else if (suspectTop != top) suspectTop = top; // seen once: wait for the next check
                else PostMessageW(gWnd, kConfigMessage, kRepair, 0);
            }
        }
    } catch (...) {}
    auto& view = event.screenView();
    if (auto const* controller = view.mController.get()) {
        bool done = view.mHasFocus && !view.mIsEntering && !view.mIsExiting;
        if (done) gEntered = controller;
        else if (gEntered.load() == controller) gEntered = nullptr;
    }
    auto const* hidden = gHidden.load();
    if (hidden && view.mController.get() == hidden && nowMs() >= gDeadline.load()) stop(hidden);
}

// A render context that draws nothing (as LHolo does for its material grabber):
// ScreenView::render still runs in full - bindings, controller updates and the
// opening transition keep going - only the output is discarded. Hides the whole
// screen including the background dimming.
class NullRenderContext final : public ::UIRenderContext {
public:
    explicit NullRenderContext(::UIRenderContext& real) : mReal(real), mTextAlpha(real.getTextAlpha()) {}

    int getLineLength(::Font& font, ::std::string const& text, float size, bool color) const override {
        return mReal.getLineLength(font, text, size, color);
    }
    float  getTextAlpha() const override { return mTextAlpha; }
    void   setTextAlpha(float alpha) override { mTextAlpha = alpha; }
    void   drawDebugText(::RectangleArea const&, ::std::string&&, ::mce::Color const&, float, ::ui::TextAlignment, ::TextMeasureData const&, ::CaretMeasureData const&) override {}
    void   drawText(::Font&, ::RectangleArea const&, ::std::string&&, ::mce::Color const&, float, ::ui::TextAlignment, ::TextMeasureData const&, ::CaretMeasureData const&) override {}
    void   drawText(::Font&, ::RectangleArea const&, ::std::string_view, ::mce::Color const&, float, ::ui::TextAlignment, ::TextMeasureData const&, ::CaretMeasureData const&) override {}
    void   flushText(float, ::std::optional<float>) override {}
    void   drawImage(::mce::ClientTexture const&, ::glm::vec2 const&, ::glm::vec2 const&, ::glm::vec2 const&, ::glm::vec2 const&, bool) override {}
    void   drawNineslice(::mce::ClientTexture const&, ::NinesliceInfo const&) override {}
    void   flushImages(::mce::Color const&, float, ::HashedString const&) override {}
    void   beginSharedMeshBatch(::ComponentRenderBatch&) override {}
    void   endSharedMeshBatch(::ComponentRenderBatch&) override {}
    void   reserveSharedMeshBatch(uint64) override {}
    uint64 getSharedMeshBatchVertexCount() const override { return 0; }
    void   drawRectangle(::RectangleArea const&, ::mce::Color const&, float, int) override {}
    void   fillRectangle(::RectangleArea const&, ::mce::Color const&, float) override {}
    void   increaseStencilRef() override {}
    void   decreaseStencilRef() override {}
    void   resetStencilRef() override {}
    void   fillRectangleStencil(::RectangleArea const&) override {}
    void   enableScissorTest(::RectangleArea const&) override {}
    void   disableScissorTest() override {}
    void   setClippingRectangle(::RectangleArea const&) override {}
    void   setFullClippingRectangle() override {}
    void   saveCurrentClippingRectangle() override {}
    void   restoreSavedClippingRectangle() override {}
    ::RectangleArea getFullClippingRectangle() const override { return mReal.getFullClippingRectangle(); }
    bool updateCustom(::gsl::not_null<::CustomRenderComponent*> component) override { return mReal.updateCustom(component); }
    void renderCustom(::gsl::not_null<::CustomRenderComponent*>, int) override {}
    void cleanup() override {}
    void removePersistentMeshes() override {}
    ::mce::TexturePtr getTexture(::ResourceLocation const& location, bool forceReload) const override {
        return mReal.getTexture(location, forceReload);
    }
    ::mce::TexturePtr getZippedTexture(::Core::Path const& folder, ::ResourceLocation const& location, bool forceReload) const override {
        return mReal.getZippedTexture(folder, location, forceReload);
    }
    bool unloadTexture(::ResourceLocation const& location) override { return mReal.unloadTexture(location); }
    ::UITextureInfoPtr getUITextureInfo(::ResourceLocation const& location, bool forceReload) const override {
        return mReal.getUITextureInfo(location, forceReload);
    }
    void touchTexture(::ResourceLocation const& location) override { mReal.touchTexture(location); }
    ::UIMeasureStrategy& getMeasureStrategy() override { return mReal.getMeasureStrategy(); }
    void snapImageSizeToGrid(::glm::vec2& size) const override { mReal.snapImageSizeToGrid(size); }
    void snapImagePositionToGrid(::glm::vec2& position) const override { mReal.snapImagePositionToGrid(position); }
    void notifyImageEstimate(uint64) override {}

private:
    ::UIRenderContext& mReal;
    float              mTextAlpha;
};

// Screens already checked, so the decision is made once per screen.
std::atomic<ScreenController const*> gChecked{nullptr};

LL_TYPE_INSTANCE_HOOK(HideRenderHook, ll::memory::HookPriority::Low, ScreenView, &ScreenView::render, void, ::UIRenderContext& context) {
    // The first frames of a screen are drawn before ContainerScreenController::onOpen,
    // so the decision is also made here, on the screen's first render.
    if (auto* controller = mController.get(); controller && gChecked.load() != controller) {
        try {
            if (!controller->_isContainerScreen()) {
                gChecked = controller;
            } else if (auto* screen = static_cast<ContainerScreenController*>(controller); screen->mContainerManagerController) {
                gChecked = controller; // decided once the container data exists
                gRevealed = nullptr; // a new screen: nothing decided yet
                if (willProcess(*screen)) {
                    gHidden   = controller;
                    gDeadline = nowMs() + kMaxHiddenMs;
                    movement::carry();
                }
            } else {
                // container data not there yet: hide this frame anyway if any auto feature is on
                if (on(opt::modMainToggle) && (on(opt::autoVillagerTradeFavorites) || on(opt::autoCleanContainer) || on(opt::autoFillContainer)
                                               || on(opt::autoPutBackExistedItem))) {
                    NullRenderContext sink(context);
                    origin(sink);
                    return;
                }
            }
        } catch (...) {
            gChecked = controller;
        }
    }
    auto const* hidden = gHidden.load();
    if (hidden && mController.get() == hidden && nowMs() < gDeadline.load()) {
        NullRenderContext sink(context);
        origin(sink);
        return;
    }
    origin(context);
}


LL_TYPE_INSTANCE_HOOK(HideOpenHook, ll::memory::HookPriority::Low, ContainerScreenController, &ContainerScreenController::$onOpen, void) {
    origin();
    try {
        if (gRevealed.load() == static_cast<ScreenController const*>(this)) return; // already shown
        if (willProcess(*this)) {
            restoreRoot();
            gHidden   = static_cast<ScreenController const*>(this);
            gDeadline = nowMs() + kMaxHiddenMs;
                    movement::carry();
        } else {
            stop(this);
        }
    } catch (...) {}
}

bool gOpenHook = false;
bool gRenderHook = false;

} // namespace

void reveal(ScreenController const* screen) { stop(screen); }

bool entered(ScreenController const* screen) { return screen && gEntered.load() == screen; }

bool hidden(ScreenController const* screen) { return screen && gHidden.load() == screen && nowMs() < gDeadline.load(); }

void keepHidden(ScreenController const* screen) {
    if (hidden(screen)) gDeadline = nowMs() + kMaxHiddenMs;
}

void configVisibility(bool open) {
    subclassWindow();
    HWND wnd = gWnd;
    if (!wnd || !IsWindow(wnd)) return;
    if (GetWindowThreadProcessId(wnd, nullptr) == GetCurrentThreadId()) {
        if (open) releaseCursorNow();
        else restoreCursorNow(wnd);
        return;
    }
    DWORD_PTR result = 0;
    SendMessageTimeoutW(wnd, kConfigMessage, open ? 1 : 0, 0, SMTO_ABORTIFHUNG, 500, &result);
}

bool active() {
    auto const* h = gHidden.load();
    return h != nullptr && h != gLeft.load() && nowMs() < gDeadline.load();
}

void left(ScreenController const* screen) {
    if (screen && gHidden.load() == screen) gLeft = screen;
}

namespace {
bool hiding() { return active(); }
} // namespace

void forget(ScreenController const* screen) {
    if (!screen) return;
    ScreenController const* expected = screen;
    if (gHidden.compare_exchange_strong(expected, nullptr)) restoreRoot();
    for (auto* a : {&gChecked, &gRevealed, &gLeft, &gEntered}) {
        expected = screen;
        a->compare_exchange_strong(expected, nullptr);
    }
}

bool install() {
    gGrabHook     = ConfigGrabMouseHook::hook(true) == 0;
    gOpenHook     = HideOpenHook::hook(true) == 0;
    gRenderHook   = HideRenderHook::hook(true) == 0;
    gBeforeRender = ll::event::EventBus::getInstance().emplaceListener<ll::event::BeforeUIRenderEvent>(beforeRender);
    return gOpenHook && gRenderHook;
}

void uninstall() {
    if (gBeforeRender) ll::event::EventBus::getInstance().removeListener(gBeforeRender);
    gBeforeRender.reset();
    if (gRenderHook && HideRenderHook::unhook(true)) gRenderHook = false;
    if (gOpenHook && HideOpenHook::unhook(true)) gOpenHook = false;
    if (gGrabHook && ConfigGrabMouseHook::unhook(true)) gGrabHook = false;
    if (gHidden.exchange(nullptr)) restoreRoot();
    unsubclassWindow();
}

} // namespace item_scroller::suppress
