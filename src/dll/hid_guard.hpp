#pragma once
// HID name requests that a device never answers are cut short.
//
// The game's DirectInput device list goes through Steam's overlay (gameoverlayrenderer64.dll hooks DINPUT8), which asks
// every HID device for its name (HID.DLL HidD_GetProductString -> DeviceIoControl). Some devices (the control parts of a
// USB headset) answer no name request: Windows' HID driver gives up after 5 s each, even on an overlapped handle, and the
// list is asked for twice, so a game start can wait 40 s before its first frame. Every other device answers in well under
// a millisecond.
// HidGuardInit puts a time limit on HID.DLL's name requests (product, manufacturer, serial number, indexed string): a
// device that has not answered within half a second is reported as nameless, as Windows itself does after 5 s, and is
// remembered, so its later requests return at once. KH2COOP_HID_GUARD=0 turns it off.

namespace kh2coop {

// Called once from OnInit, before the game's input starts.
void HidGuardInit();

}  // namespace kh2coop
