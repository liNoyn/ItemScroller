#pragma once

class ScreenController;

namespace item_scroller::suppress {

// Screens processed automatically (TweakerMore auto clean / fill / trade) are
// kept running but never drawn, so they don't flash before closing.
bool install();
void uninstall();

// Stop hiding a screen that turned out not to be processed (it stays open).
void reveal(ScreenController const* screen);
bool hidden(ScreenController const* screen);

// The hidden screen is still being worked on: hide it for longer.
void keepHidden(ScreenController const* screen);

// True while a hidden screen is open: from its first frame until it is left.
bool active();

// Config window opened / closed: cursor and mouse handed over on the window thread.
void configVisibility(bool open);

// The screen left the screen stack (onLeave).
void left(ScreenController const* screen);

// True once the screen is on top and done with its opening transition: leaving a
// screen before that leaves it half closed.
bool entered(ScreenController const* screen);

// The screen is destroyed: forget everything about it, as a new screen may be
// made at the same address.
void forget(ScreenController const* screen);

} // namespace item_scroller::suppress
