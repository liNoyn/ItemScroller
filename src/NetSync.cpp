#include "NetSync.h"

#include <atomic>
#include <chrono>
#include <mutex>
#include <unordered_map>

#include "ll/api/memory/Hook.h"
#include "ll/api/mod/NativeMod.h"

#include "mod/ItemScrollerMod.h"

#include "mc/client/network/ClientNetworkHandler.h"
#include "mc/network/LoopbackPacketSender.h"
#include "mc/network/MinecraftPacketIds.h"
#include "mc/network/NetworkIdentifier.h"
#include "mc/network/Packet.h"
#include "mc/network/packet/ItemStackRequestPacket.h"
#include "mc/network/packet/ItemStackResponseContainerInfo.h"
#include "mc/network/packet/ItemStackResponseInfo.h"
#include "mc/network/packet/ItemStackResponseSlotInfo.h"
#include "mc/network/packet/ItemStackResponsePacket.h"
#include "mc/network/packet/item_stack_request_packet_data/RequestData.h"

namespace item_scroller::netsync {

namespace {

std::mutex                          gMutex;
std::unordered_map<int, long long>  gOutstanding; // request id -> sent at
std::atomic<long long>              gLastSent{0};
std::atomic<long long>              gSentRequests{0};
std::atomic<int>                    gLargestPacket{0};

constexpr long long kForgetAfterMs = 1500; // a request never answered must not block forever

LL_TYPE_INSTANCE_HOOK(RequestSentHook, ll::memory::HookPriority::Normal, LoopbackPacketSender, &LoopbackPacketSender::$sendToServer, void, Packet& packet) {
    try {
        if (packet.getId() == MinecraftPacketIds::ItemStackRequest) {
            auto& req = static_cast<ItemStackRequestPacket&>(packet);
            auto  now = nowMs();
            std::lock_guard lock(gMutex);
            for (auto const& entry : *req.mRequests) gOutstanding[entry.mClientRequestId->mRawId] = now;
            gLastSent = now;
            int n = static_cast<int>(req.mRequests->size());
            gSentRequests += n;
            if (n > gLargestPacket.load()) {
                gLargestPacket = n;
                ItemScrollerMod::getInstance().getSelf().getLogger().info("netsync: {} item requests in one packet (largest so far)", n);
            }
        }
    } catch (...) {}
    origin(packet);
}

LL_TYPE_INSTANCE_HOOK(ResponseHook, ll::memory::HookPriority::Normal, ClientNetworkHandler, &ClientNetworkHandler::$handle, void, NetworkIdentifier const& source, ItemStackResponsePacket const& packet) {
    origin(source, packet);
    try {
        std::lock_guard lock(gMutex);
        for (auto const& resp : *packet.mResponses) gOutstanding.erase(resp.mClientRequestId->mRawId);
    } catch (...) {}
}

bool gInstalled = false;

} // namespace

long long nowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

long long sentRequests() { return gSentRequests.load(); }
int       largestPacket() { return gLargestPacket.load(); }

bool settled(long long actionAtMs) {
    auto now = nowMs();
    {
        std::lock_guard lock(gMutex);
        std::erase_if(gOutstanding, [&](auto const& e) { return now - e.second > kForgetAfterMs; });
        if (!gOutstanding.empty()) return false;
    }
    // the actions' requests leave with the next client tick
    return gLastSent.load() >= actionAtMs || now - actionAtMs > 120;
}

bool install() {
    if (gInstalled) return true;
    bool ok    = RequestSentHook::hook(true) == 0;
    ok         = (ResponseHook::hook(true) == 0) && ok;
    gInstalled = true;
    return ok;
}

void uninstall() {
    if (!gInstalled) return;
    RequestSentHook::unhook(true);
    ResponseHook::unhook(true);
    gInstalled = false;
}

} // namespace item_scroller::netsync
