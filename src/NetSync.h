#pragma once

// Inventory requests in flight. Item moves are predicted on the client and sent
// to the server as ItemStackRequests; acting again before the server answered
// builds on predictions the server may still refuse, and once one is refused
// every later request referring to it is refused too. Fast repeated actions
// (mass craft) wait here until the server has answered what they sent.
namespace item_scroller::netsync {

bool install();
void uninstall();

// True when every request sent so far was answered and the actions made at
// `actionAtMs` have gone out (or nothing was sent for them within a moment).
bool settled(long long actionAtMs);

long long nowMs();

// Inventory requests sent so far, and the most put into one packet.
long long sentRequests();
int       largestPacket();

} // namespace item_scroller::netsync
