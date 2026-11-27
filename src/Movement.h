#pragma once

namespace item_scroller::movement {

// Opening a screen makes the game drop held movement keys, and it does not pick
// them up again after the screen closes. For screens that are opened and closed
// automatically (TweakerMore auto trade / clean / fill), the movement keys held
// at that moment are fed back into the movement input until they are released.
void carry();

bool install();
void uninstall();

} // namespace item_scroller::movement
