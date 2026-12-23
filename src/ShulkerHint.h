#pragma once

// TweakerMore shulkerBoxItemContentHint (Fallen-Breath), ported to Bedrock:
// a small icon of the content at the lower-left corner of a shulker box item,
// "*" / "..." for boxes with mixed items and a fill-level bar on the right.
namespace item_scroller::shulker_hint {

bool install();
void uninstall();
// The items of a world are gone with it: forget the remembered contents.
void clear();

} // namespace item_scroller::shulker_hint
