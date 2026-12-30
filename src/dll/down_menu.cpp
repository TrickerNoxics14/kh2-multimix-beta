// The command menu while our player is down: nothing on it can be used then, and the game still offers reaction
// commands. It fades out on the way down and comes back with the game's own opening move in the frame the controls
// come back. The health bars and the name bar stay. Only this player's own screen: nothing goes over the link.

#include "down_menu.hpp"

#include <algorithm>
#include <cstdint>

#include "common.hpp"
#include "downed.hpp"

namespace kh2coop {
namespace {

// The whole menu's opacity, dk::COMMAND_DRAW+0x3BC. The game writes it in most frames, but not in all (in Luxord's
// fight it stops), so ours is a factor that is written every frame here.
constexpr std::uintptr_t kFnMenuOpacity = 0x15DDA0;
constexpr std::uintptr_t kOpacity = 0x3BC;         // float in the drawer
constexpr std::uint8_t kSigMenuOpacity[] = {0x48, 0x8B, 0x05, 0x61, 0xE7, 0x95, 0x00, 0xF3, 0x0F, 0x11, 0x80, 0xBC, 0x03, 0x00, 0x00, 0xC3};
constexpr std::uintptr_t kFnMenuReset = 0x15CBE0;  // (): its rows go, the next frame opens it anew, as after a change of its style
constexpr std::uint8_t kSigMenuReset[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x6C, 0x24, 0x10, 0x48, 0x89, 0x74, 0x24, 0x18};
constexpr std::uintptr_t kMenuDrawer = 0xABC508;   // dk::COMMAND_DRAW*
constexpr std::uintptr_t kMenuWanted = 0xABC510;   // u8: 1 = open it; the reset clears it
constexpr float kFadeStep = 1.0f / 15.0f;          // a quarter of a second at 60 frames

using OpacityFn = void(__fastcall*)(float);
OpacityFn g_setOpacity = nullptr;
float g_shown = 1.0f;
float g_wanted = 1.0f;  // the game's own opacity, without our factor

volatile float* Opacity() {
    const std::uintptr_t drawer = *reinterpret_cast<const std::uintptr_t*>(GameBase() + kMenuDrawer);
    return drawer ? reinterpret_cast<volatile float*>(drawer + kOpacity) : nullptr;
}

void Show(float part) {
    g_shown = part;
    if (volatile float* opacity = Opacity()) *opacity = g_wanted * part;
}

void OpenAnew() {
    if (!*reinterpret_cast<const std::uintptr_t*>(GameBase() + kMenuDrawer)) return;
    if (*reinterpret_cast<const std::uint8_t*>(GameBase() + kMenuWanted) != 1) return;  // the game wants none here
    if (!ExeCodeIs(kFnMenuReset, kSigMenuReset, sizeof(kSigMenuReset))) return;
    reinterpret_cast<void(__fastcall*)()>(GameBase() + kFnMenuReset)();
    *reinterpret_cast<std::uint8_t*>(GameBase() + kMenuWanted) = 1;
}

void __fastcall OnMenuOpacity(float opacity) {
    g_wanted = opacity;
    g_setOpacity(opacity * g_shown);
}

}  // namespace

void DownMenuInit() {
    InstallHook(kFnMenuOpacity, kSigMenuOpacity, sizeof(kSigMenuOpacity), reinterpret_cast<void*>(&OnMenuOpacity),
        reinterpret_cast<void**>(&g_setOpacity), "command menu opacity (gone while we are down)");
}

void DownMenuFrame() {
    if (!g_setOpacity) return;
    if (KnockDownHidesCommandMenu()) {
        if (g_shown == 1.0f) {
            LogLine("down menu: the command menu goes");
            if (const volatile float* opacity = Opacity()) g_wanted = *opacity;
        }
        Show((std::max)(0.0f, g_shown - kFadeStep));
    } else if (g_shown < 1.0f) {
        LogLine("down menu: the command menu is back");
        Show(1.0f);
        OpenAnew();
    }
}

}  // namespace kh2coop
