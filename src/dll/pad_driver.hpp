// The pad straight from its Windows driver, for when XInput says there is none although one is on.
#pragma once

struct _XINPUT_STATE;

namespace kh2coop {

// False: no Xbox pad on, or another program's window is in front (unless anyWindow, for tests).
bool PadDriverRead(_XINPUT_STATE* out, bool anyWindow = false);

}  // namespace kh2coop
