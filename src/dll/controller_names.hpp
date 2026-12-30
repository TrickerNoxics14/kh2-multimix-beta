#pragma once
// The real names of the XInput controllers (such as Xbox or PlayStation), shown in the menus in place of pad 1 or
// pad 2.

#include <cstddef>

namespace kh2coop {

// XInput slot 0-3: the controller's own name (its HID product string, e.g. "Xbox Wireless Controller", else a vendor's
// "PlayStation Controller" / "Xbox Controller" / "Nintendo Controller", else "Controller"), followed by the slot
// number. False (and "Controller <n>") when no controller is in that slot. Refreshed at most every 2 s.
bool ControllerName(unsigned slot, char* out, std::size_t size);

}  // namespace kh2coop
