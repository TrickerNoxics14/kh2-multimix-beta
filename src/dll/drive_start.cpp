// A friend's Drive start, as the driver sees it.
//
// A copy that asks for the new look's files only when the driver's body has already changed stands in its old look for a
// moment, then the new one pops in without its appear motion, and its burst of light comes late. The form byte says the
// form 0.7 s earlier, so form_look.cpp asks for the files then and puts the look on when the body changes.
//
// The driver's game also darkens the room: its Drive task (exe+0x40D000) takes the room's light to a dark grey in 12
// frames and gives it back over 15 when the start motion has ended. The same light, made and let go by the same
// functions, runs here while a friend's start plays. A Limit darkens it the same way, each in a color of its own: that one
// comes with the Limit's packets (limit_sync.cpp). Never two at once (they multiply): our own Drive, a Limit of ours or a
// script that darkens the room goes first.
#include "drive_start.hpp"

#include <windows.h>

#include <cstdint>

#include "avatar_link.hpp"
#include "common.hpp"
#include "drive_start_rules.hpp"
#include "form_look.hpp"
#include "limit_sync.hpp"
#include "offsets.hpp"
#include "party_link.hpp"
#include "puppet.hpp"
#include "summon_sync.hpp"

namespace kh2coop {
namespace {

using Addr = std::uintptr_t;

constexpr Addr kMake = ::kh2coop::offsets::kRoomLightMake;    // (kind) -> light; takes the first of 32 without a check
constexpr Addr kTo = ::kh2coop::offsets::kRoomLightTo;        // (light, r, g, b, frames, a): full strength after `frames`
constexpr Addr kBack = ::kh2coop::offsets::kRoomLightBack;    // (light, frames): fades out, then the game frees it
constexpr Addr kFirst = ::kh2coop::offsets::kRoomLightFirst;  // the first light in use
constexpr Addr kFree = ::kh2coop::offsets::kRoomLightsFree;   // how many of the 32 are free
constexpr Addr kDecode = ::kh2coop::offsets::kDecodeHandle;
constexpr Addr kLightKind = 0, kLightNext = 4, kLightFlags = 0x10, kLightColor = 0x14;
constexpr std::uint32_t kLightsAll = 2;            // the flag the Drive task sets: the whole picture, not only the room's colours
constexpr std::uint32_t kGreyColor = 0x80303030;
constexpr int kInFrames = 12;
constexpr float kOutFrames = 15.0f;  // the Drive task's own numbers
constexpr int kKeepFree = 8;                       // lights left for the game

bool g_on = false;
drive_start::Start g_start[kPartyPlayerCount];
int g_form[kPartyPlayerCount] = {};
Addr g_light = 0;  // the one we made, 0 none
std::uint32_t g_color = 0;  // and its color

template <typename T>
T Get(Addr at) { return *reinterpret_cast<const T*>(at); }

// Is `light` in use, and does another one darken the whole picture?
void LookAtLights(Addr light, bool& ours, bool& another) {
    ours = another = false;
    Addr at = Get<Addr>(GameBase() + kFirst);
    for (int k = 0; at && k < 32; ++k) {
        const bool dark = Get<std::uint32_t>(at + kLightKind) == 0 && (Get<std::uint32_t>(at + kLightFlags) & kLightsAll) != 0;
        if (at == light && dark && Get<std::uint32_t>(at + kLightColor) == g_color) ours = true;
        else if (dark) another = true;
        at = reinterpret_cast<Addr(__fastcall*)(std::uint32_t)>(GameBase() + kDecode)(Get<std::uint32_t>(at + kLightNext));
    }
}

void Darken(bool wanted, std::uint32_t color, int frames) {
    if (!wanted && !g_light) return;
    bool ours = false, another = false;
    LookAtLights(g_light, ours, another);
    if (g_light && !ours) g_light = 0;  // a room change freed it
    if (g_light && (!wanted || another || color != g_color)) {
        reinterpret_cast<void(__fastcall*)(Addr, float)>(GameBase() + kBack)(g_light, kOutFrames);
        g_light = 0;
        return;
    }
    if (!wanted || g_light || another || Get<std::int32_t>(GameBase() + kFree) <= kKeepFree) return;
    g_light = reinterpret_cast<Addr(__fastcall*)(int)>(GameBase() + kMake)(0);
    if (!g_light) return;
    g_color = color;
    *reinterpret_cast<std::uint32_t*>(g_light + kLightFlags) |= kLightsAll;
    reinterpret_cast<void(__fastcall*)(Addr, std::uint8_t, std::uint8_t, std::uint8_t, float, std::uint8_t)>(GameBase() + kTo)(
        g_light, static_cast<std::uint8_t>(color), static_cast<std::uint8_t>(color >> 8), static_cast<std::uint8_t>(color >> 16),
        static_cast<float>(frames < 1 ? 1 : frames), static_cast<std::uint8_t>(color >> 24));
}

}  // namespace

void DriveStartInit() {
    g_on = SettingInt("KH2COOP_DRIVE_START", 1) != 0;
    if (!g_on) LogLine("drive start: off (KH2COOP_DRIVE_START=0): a friend's new form shows a moment late and the room stays bright");
}

void DriveStartOff() {
    if (!g_light) return;
    __try {
        for (int& form : g_form) form = 0;
        for (drive_start::Start& start : g_start) start = {};
        Darken(false, kGreyColor, kInFrames);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        g_light = 0;
    }
}

std::uintptr_t DriveStartLight() { return g_light; }

int DriveStartForm(unsigned player) { return player < kPartyPlayerCount ? g_form[player] : 0; }

void DriveStartFrame(bool roomTransition) {
    if (!g_on || !GameBase()) return;
    const std::uint64_t now = GetTickCount64();
    bool any = false;
    __try {
        const std::uint8_t* const place = reinterpret_cast<const std::uint8_t*>(GameBase() + ::kh2coop::offsets::kNow);
        for (unsigned p = 0; p < kPartyPlayerCount; ++p) {
            PeerPose pose{};
            // Once it runs their copy may be missing for some frames: asking for the files sets it aside while files move.
            const bool seen = !roomTransition && p != NetLinkPlayerId() && NetLinkPlayerNow(p, pose) && pose.hasActor && !pose.captured &&
                              pose.world == place[0] && pose.room == place[1] &&
                              (g_form[p] != 0 || SummonSyncCopyOfPlayer(p) != 0);
            const int before = g_form[p];
            g_form[p] = drive_start::Step(g_start[p], seen, pose.form, FormLookFormOf(pose.body) == 0, now);
            if (g_form[p]) any = true;
            static unsigned logged = 0;
            if (g_form[p] != before && logged++ < 60)
                LogLine("drive start: player %u's form %d %s", p + 1, g_form[p] ? g_form[p] : before,
                    g_form[p] ? "starts: its files are asked for and the room goes dark" : "is on (or was broken off)");
        }
        std::uint32_t color = kGreyColor;
        int frames = kInFrames;
        const bool limit = !any && LimitSharePeerShade(&color, &frames);
        static bool dark = false;
        if (limit != dark && limit) {
            static unsigned told = 0;
            if (told++ < 20) LogLine("drive start: a friend's Limit darkens the room (%08X in %d frames)", color, frames);
        }
        dark = limit;
        Darken((any || limit) && !roomTransition, color, frames);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        static unsigned faults = 0;
        if (faults++ < 4) LogLine("drive start: a frame faulted (%u): the room's light is left alone", faults);
        g_light = 0;
        for (int& form : g_form) form = 0;
        if (faults > 8) g_on = false;
    }
}

}  // namespace kh2coop
