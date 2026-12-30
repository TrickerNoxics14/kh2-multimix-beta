// Title screen: adds a co-op row, "LOAD (CO-OP)", to the title menu.
//
// The game ships a four-row title layout for the Theater entry. This module answers "yes" when the
// game asks whether the Theater exists, so the four-row layout gets built, and treats the extra row
// as ours. Confirming that row sends the game down its ordinary LOAD path with the cursor parked on
// LOAD, so the save list on screen is the game's own. Only two things differ: which save file the
// list reads (Steam's for NEW GAME / LOAD, the co-op file for LOAD (CO-OP)) and whether co-op gets
// switched on once a save has been chosen.
//
// Choosing the file is the job of CoopFileSelect. Here we only decide which kind to request, and a
// co-op request never falls back to the Steam save.

#include <windows.h>

#include <cstdint>
#include <string_view>

#include "avatar_link.hpp"
#include "common.hpp"
#include "coop_save.hpp"
#include "diag_hud.hpp"
#include "native_config.hpp"
#include "own_character.hpp"
#include "party_save.hpp"
#include "prologue_skip.hpp"
#include "reach_rules.hpp"
#include "title_button.hpp"
#include "title_menu.hpp"

namespace kh2coop {
namespace {

// Hooked functions (offsets from the exe base) and the bytes expected at their entry.
constexpr std::uintptr_t kRvaTheaterQuery = 0x2B73F0;  // uint8 __fastcall(void)
constexpr std::uintptr_t kRvaMenuFrame = 0x2B35A0;     // bool __fastcall(void* task), once per frame

constexpr std::uint8_t kSigTheaterQuery[10] = {0x0F, 0xB6, 0x05, 0x81, 0x63, 0x86, 0x00, 0x24, 0x01, 0xC3};
constexpr std::uint8_t kSigMenuFrame[18] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x74, 0x24,
                                            0x10, 0x57, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x8B, 0xF1};

// Title state in the exe's data.
constexpr std::uintptr_t kDataLayoutPtr = 0xB1D5D8;       // 64-bit, zero until the rows exist
constexpr std::uintptr_t kDataPending = 0xB1D5E0;         // int32: 1 load, 5 busy, -1 nothing
constexpr std::uintptr_t kDataSelected = 0xB1D5E4;        // int32, row under the cursor
constexpr std::uintptr_t kDataNumRows = 0xB1D5F0;         // int32: 3 normally, 4 with Theater
constexpr std::uintptr_t kDataAttractClock = 0xB1D5F4;    // float, counts toward the demo movie
constexpr std::uintptr_t kDataTheaterByte = 0xB0D54D;     // uint8
constexpr std::uintptr_t kDataTitleFlags = 0x749804;      // uint32, bit 25 set on the two-row title
constexpr std::uintptr_t kDataInputLock = 0x9006B0;       // uint8, nonzero means input is ignored
constexpr std::uintptr_t kDataButtonsNew = 0xBF31A0 + 8;  // 64-bit mask of buttons pressed this frame
constexpr std::uintptr_t kDataSaveChosen = 0xBEDF60;      // uint8, set once the list returns a save

constexpr std::uint64_t kButtonConfirm = 0x4;
constexpr std::uint32_t kTwoRowBit = 1u << 25;

constexpr int kRowNewGame = 0;
constexpr int kRowLoad = 1;
constexpr int kRowCoop = 2;
constexpr int kRowTotal = 4;
constexpr int kPendingNone = -1;
constexpr int kPendingBusy = 5;

using TheaterQueryFn = std::uint8_t(__fastcall*)();
using MenuFrameFn = bool(__fastcall*)(void*);

TheaterQueryFn g_origTheater = nullptr;
MenuFrameFn g_origFrame = nullptr;

// Persistent bookkeeping for the title.
bool g_rowsOn = false;            // both title hooks are in
bool g_coopRowConfirmed = false;  // the last confirm landed on the co-op row
bool g_prevSaveChosen = false;    // last frame's value of the "save chosen" byte
bool g_theaterNoteDone = false;   // the Theater explanation was logged
bool g_menuReadyNoted = false;
bool g_opensOnline = false;     // asked for at a save point (save_look.cpp)
ULONGLONG g_lobbyDeadline = 0;  // tick at which an auto-open of the lobby is abandoned (0 = none)

template <typename T>
volatile T& Slot(std::uintptr_t rva) {
    return *reinterpret_cast<volatile T*>(GameBase() + rva);
}

bool IsTwoRowTitle() { return (Slot<std::uint32_t>(kDataTitleFlags) & kTwoRowBit) != 0; }

// Calls the game's frame function with the confirm bit of the pad mask forced on or off; the
// original mask is restored afterwards.
bool CallFrameWithConfirm(void* task, bool on) {
    volatile std::uint64_t& mask = Slot<std::uint64_t>(kDataButtonsNew);
    const std::uint64_t saved = mask;
    mask = on ? (saved | kButtonConfirm) : (saved & ~kButtonConfirm);
    const bool ret = g_origFrame(task);
    mask = saved;
    return ret;
}

bool FrameSwallowingConfirm(void* task) { return CallFrameWithConfirm(task, false); }
bool FrameForcingConfirm(void* task) { return CallFrameWithConfirm(task, true); }

std::uint8_t __fastcall OnTheaterCheck() {
    const std::uint8_t genuine = g_origTheater();
    if (IsTwoRowTitle()) return genuine;
    if ((genuine & 1) != 0 && !g_theaterNoteDone) {
        LogLine("title: Theater is unlocked in this game; its row is LOAD (CO-OP) while the mod is on");
        g_theaterNoteDone = true;
    }
    return 1;
}

// True while the four-row title is fully built and idle enough to accept a request.
bool TitleAcceptsRequests() {
    if (IsTwoRowTitle()) return false;
    return Slot<std::uint64_t>(kDataLayoutPtr) != 0 && Slot<std::int32_t>(kDataNumRows) == kRowTotal &&
           Slot<std::uint8_t>(kDataTheaterByte) != 0 && Slot<std::uint8_t>(kDataInputLock) == 0 &&
           Slot<std::int32_t>(kDataPending) != kPendingBusy;
}

// What the NEW GAME dialog(s) decided.
struct NewGameChoice {
    bool alone = false;
    bool skipPrologue = false;
    bool forced = false;  // the new game was forced from the lobby, or the party was chosen
    bool shown = false;   // a dialog was put on screen
    bool backedOut = false;
};

NewGameChoice AskNewGame(void* task, bool forcedFromLobby) {
    NewGameChoice out;
    out.forced = forcedFromLobby;

    PartyView view;
    PartyGetView(view);
    const bool lobbyOn = PartyLobbyWanted();
    // view.linked drops after one lost packet; PartyNewGameConfirmed answers for a friend a little longer.
    const bool isMember = lobbyOn && !view.leader && (view.linked || PartyCanJoinFromTitle());
    const bool offerParty = reach::OfferPartyNewGame(lobbyOn, forcedFromLobby, view.leader);
    int answer = -2;  // -2: nothing asked, below zero otherwise: backed out

    if (!isMember && offerParty) {
        static const char* const kNames[4] = {"Play with the Party", "Play Alone", "Party - Skip the Prologue",
                                              "Alone - Skip the Prologue"};
        static const char* const kHints[4] = {
            "Friends at the title start with you. Others can join while you play.",
            "A new game for you only. Nobody joins it.",
            "Everyone starts at the Dive to the Heart after the days of Roxas.",
            "You alone start at the Dive to the Heart after the days of Roxas."};
        answer = NativeConfigTitleAsk(task, "New Game", kNames, kHints, 4, 0);
        if (answer >= 0) {
            const reach::NewGamePick pick = reach::PartyNewGamePick(answer);
            out.alone = pick.alone;
            out.skipPrologue = pick.skip;
            out.forced = pick.fromLobby;
        }
    } else if (!isMember) {
        static const char* const kNames[2] = {"Start from the Prologue", "Skip the Prologue"};
        static const char* const kHints[2] = {"The story from the very start. Roxas in Twilight Town.",
                                              "Start at the Dive to the Heart after the days of Roxas."};
        answer = NativeConfigTitleAsk(task, "New Game", kNames, kHints, 2, 0);
        if (answer >= 0) {
            out.skipPrologue = answer == 1;
            if (!out.forced) out.alone = true;
        }
    }

    out.shown = answer != -2;
    if (!out.shown) return out;

    const char* summary = "Back";
    if (answer >= 0) {
        if (out.alone)
            summary = out.skipPrologue ? "alone, the prologue skipped" : "alone";
        else
            summary = out.skipPrologue ? "the party, the prologue skipped" : "the party";
    }
    LogLine("title: NEW GAME: %s", summary);
    out.backedOut = answer < 0;
    return out;
}

// Once per run: note that the title input loop is up.
void NoteMenuReady() {
    if (g_menuReadyNoted) return;
    if (Slot<std::uint64_t>(kDataLayoutPtr) != 0 && Slot<std::int32_t>(kDataNumRows) == kRowTotal &&
        Slot<std::int32_t>(kDataPending) == kPendingNone && Slot<std::uint8_t>(kDataInputLock) == 0) {
        g_menuReadyNoted = true;
        LogLine("title: native input loop ready");
    }
}

// Detects the frame on which the save list handed back a save and asks for co-op accordingly.
void WatchSaveChoice(bool chosen) {
    if (chosen && !g_prevSaveChosen) {
        const bool coop = g_coopRowConfirmed;
        g_coopRowConfirmed = false;
        LogLine("title: save picked through %s", coop ? "LOAD (CO-OP)" : "LOAD");
        AskCoop(coop, coop ? "a save was loaded through LOAD (CO-OP)" : "a save was loaded through LOAD");
    }
    g_prevSaveChosen = chosen;
}

// What keeps the title from taking a lobby right now, or nullptr when nothing is happening on it.
const char* TitleBusyReason(bool chosen) {
    if (chosen) return "a save was just picked";
    if (Slot<std::uint64_t>(kDataLayoutPtr) == 0) return "the title's rows aren't up yet";
    if (Slot<std::int32_t>(kDataPending) != kPendingNone) return "the title is still carrying out a choice";
    if (Slot<std::uint8_t>(kDataInputLock) != 0) return "the title's input is locked";
    if (NativeConfigTitleBusy()) return "a co-op dialog is opening";
    return nullptr;
}

// ONLINE button, plus the lobby that opens by itself after an accepted Steam invite. busy: TitleBusyReason.
void ServiceLobbyOpening(const char* busy) {
    const bool quiet = busy == nullptr;
    if (TitleButtonPressed()) {
        // A press the title can't take is logged with the reason, so a lost press leaves a trace.
        const bool haveRole = NetLinkHasRole();
        if (!quiet) {
            LogLine("title: ONLINE pressed but ignored: %s", busy);
        } else if (haveRole ? PartyOpensLobby() : NativeTitleDialogsReady()) {
            LogLine("title: ONLINE button pressed: opening %s",
                haveRole ? "the party lobby" : "the Online menu (no role yet)");
            NativeConfigTitleParty();
        } else {
            LogLine("title: ONLINE pressed but ignored: %s",
                haveRole ? "the party can't open its lobby yet" : "the co-op dialogs aren't ready yet");
        }
    }

    // After an invite is accepted at the title (or the second game on a PC joins through the
    // first) the lobby should appear on its own: right away if the title is quiet, otherwise as
    // soon as it becomes quiet, but only within ten seconds. After that ONLINE is the way in.
    if (NetLinkTakeInviteStart()) {
        const char* origin = NetLinkIsGuest() ? "through the first game on this PC" : "from a Steam invite";
        const char* next = quiet ? "opening the party lobby" : "the lobby opens when the title is ready";
        LogLine("title: joined %s: %s", origin, next);
        g_lobbyDeadline = GetTickCount64() + 10000;
    }
    if (g_opensOnline) {
        g_opensOnline = false;
        LogLine("title: Online was picked at a save point: %s", quiet ? "opening it" : "it opens when the title is ready");
        g_lobbyDeadline = GetTickCount64() + 30000;  // the title's opening comes first
    }
    if (PartyTakeLobbyReopen()) {
        LogLine("title: the leader's game did not load: the party lobby opens again");
        g_lobbyDeadline = GetTickCount64() + 10000;
    }
    if (PartyLoadingByItself()) g_lobbyDeadline = 0;  // the leader's game is being loaded: no dialog over it
    if (g_lobbyDeadline == 0) return;
    if (quiet) {
        g_lobbyDeadline = 0;
        NativeConfigTitleParty();
    } else if (GetTickCount64() > g_lobbyDeadline) {
        g_lobbyDeadline = 0;
        LogLine("title: the title stayed busy: the lobby opens with ONLINE");
    }
}

// A confirm on a row other than the co-op row (NEW GAME or LOAD, or an unknown row).
bool HandleVanillaRow(void* task, int row, bool& newGameForced) {
    if (g_coopRowConfirmed) {
        LogLine("title: row %d confirmed, LOAD (CO-OP) dropped", row);
        g_coopRowConfirmed = false;
    }

    bool aloneChosen = false;
    if (row == kRowNewGame && NativeTitleDialogsReady() && !NativeConfigTitleBusy()) {
        const NewGameChoice choice = AskNewGame(task, newGameForced);
        aloneChosen = choice.alone;
        newGameForced = choice.forced;
        if (choice.shown) {
            if (choice.backedOut) return FrameSwallowingConfirm(task);
            PrologueSkipArm(choice.skipPrologue, true);
            Slot<std::int32_t>(kDataSelected) = kRowNewGame;
        }
    }

    if (row == kRowNewGame && PartyLobbyWanted() && !aloneChosen) {
        const PartyNewGame verdict = PartyNewGameConfirmed(newGameForced);
        if (verdict == PartyNewGame::kBlocked) return FrameSwallowingConfirm(task);
        if (verdict == PartyNewGame::kParty) {
            if (!CoopFileSelect(true)) {
                LogLine("title: party NEW GAME: the co-op save file can't be used; nothing happens");
                PartyNewGameSaveFailed();
                return FrameSwallowingConfirm(task);  // the Steam save must stay untouched
            }
            PartyNoteTitleRow(false);
            LogLine("title: NEW GAME confirmed for the party%s", newGameForced ? " (from the lobby)" : "");
            return newGameForced ? FrameForcingConfirm(task) : g_origFrame(task);
        }
    }

    if (row == kRowNewGame) OwnCharacterHostNewGame();  // own_character.cpp: a new playthrough
    if (row <= kRowLoad) {
        CoopFileSelect(false);  // Steam save
        AskCoop(false, row == kRowLoad ? "LOAD picked on the title" : "NEW GAME picked on the title");
        PartyNoteTitleRow(true);
    }

    // When our own dialog already used up the confirm press, hand the game a fresh one.
    return aloneChosen ? FrameForcingConfirm(task) : g_origFrame(task);
}

// A confirm on the co-op row.
bool HandleCoopRow(void* task, bool fromLobby) {
    if (!fromLobby && !PartyLoadingByItself() && NativeTitleDialogsReady()) {
        if (!NativeConfigTitleBusy()) {
            LogLine("title: CO-OP CONFIG confirmed: opening the co-op settings");
            NativeConfigTitleSettings();
        }
        return FrameSwallowingConfirm(task);
    }

    if (PartyMemberBlocksLoad()) {
        LogLine("title: LOAD (CO-OP) confirmed by a party member: waiting for the leader's save");
        return FrameSwallowingConfirm(task);
    }

    if (!CoopFileSelect(true)) {
        LogLine("title: LOAD (CO-OP) confirmed, but the co-op save file can't be used; nothing happens");
        PartyLoadSaveFailed();
        return FrameSwallowingConfirm(task);  // keeps the game off its Theater code
    }

    PartyNoteTitleRow(false);
    g_coopRowConfirmed = true;
    LogLine("title: LOAD (CO-OP) confirmed: opening the save list (co-op save file)");
    Slot<std::int32_t>(kDataSelected) = kRowLoad;  // makes the game run LOAD's code
    const bool ret = fromLobby ? FrameForcingConfirm(task) : g_origFrame(task);
    // Put the cursor back on our row so the picture on screen does not change.
    if (Slot<std::int32_t>(kDataSelected) == kRowLoad) Slot<std::int32_t>(kDataSelected) = kRowCoop;
    return ret;
}

bool MarkCoopLoad() {
    if (!CoopFileSelect(true)) {
        LogLine("title: a direct co-op load, but the co-op save file can't be used");
        return false;
    }
    g_coopRowConfirmed = true;
    return true;
}

bool __fastcall OnTitleMenuInput(void* task) {
    if (!g_rowsOn) return g_origFrame(task);
    NoteMenuReady();

    if (NativeConfigTitleTask(task)) return false;

    PartyTitleStep();

    // Keep the demo movie from starting while a party is waiting (the game's limit is 5100 frames).
    if (PartyLobbyWanted()) Slot<float>(kDataAttractClock) = 0.0f;

    const bool chosen = Slot<std::uint8_t>(kDataSaveChosen) != 0;
    WatchSaveChoice(chosen);

    ServiceLobbyOpening(TitleBusyReason(chosen));

    // Lobby requests behave like a confirm on the matching row, once the title is able to take them.
    bool openedFromLobby = false;
    if (PartyListRequested() && !chosen && TitleAcceptsRequests()) openedFromLobby = PartyTakeListRequest();

    bool newGameFromLobby = false;
    if (!openedFromLobby && PartyNewGameRequested() && !chosen && TitleAcceptsRequests() &&
        !NativeConfigTitleActive())
        newGameFromLobby = PartyTakeNewGameRequest();

    const bool pressed = (Slot<std::uint64_t>(kDataButtonsNew) & kButtonConfirm) != 0;
    const bool confirmed = openedFromLobby || newGameFromLobby || pressed;
    if (!confirmed || chosen || !TitleAcceptsRequests()) return g_origFrame(task);

    if (openedFromLobby) Slot<std::int32_t>(kDataSelected) = kRowCoop;
    if (newGameFromLobby) Slot<std::int32_t>(kDataSelected) = kRowNewGame;
    const int row = Slot<std::int32_t>(kDataSelected);

    if (!openedFromLobby && !newGameFromLobby && PartyHoldsConfirm(row)) return FrameSwallowingConfirm(task);
    if (row != kRowCoop) return HandleVanillaRow(task, row, newGameFromLobby);
    return HandleCoopRow(task, openedFromLobby);
}

}  // namespace

void TitleOpensOnline(bool on) { g_opensOnline = on; }

bool TitleMenuMarkCoopLoad() { return MarkCoopLoad(); }

// Without both hooks nothing here can pick the co-op save file, so co-op stays off (party_save.cpp too): the plain LOAD and
// NEW GAME rows play the player's own save.
void TitleRowsInit() {
    g_rowsOn = InstallHookAlways(kRvaMenuFrame, kSigMenuFrame, sizeof(kSigMenuFrame),
                                 reinterpret_cast<void*>(&OnTitleMenuInput), reinterpret_cast<void**>(&g_origFrame),
                                 "title menu input") &&
               InstallHookAlways(kRvaTheaterQuery, kSigTheaterQuery, sizeof(kSigTheaterQuery),
                                 reinterpret_cast<void*>(&OnTheaterCheck), reinterpret_cast<void**>(&g_origTheater),
                                 "title Theater check");
    LogLine("title: LOAD (CO-OP) row %s", g_rowsOn ? "on (4-row title)" : "OFF: a hook could not be installed: co-op stays off");
}

bool TitleRowsOn() { return g_rowsOn; }

void TitleRowsFrame() {
    static bool wasUp = false;
    const bool up = !g_rowsOn && Slot<std::uint64_t>(kDataLayoutPtr) != 0;
    if (up && !wasUp) InfoPanelNotice(L"Co-op is off. Another mod changed the title. Turn that mod off and start again.", 15000);
    wasUp = up;
}

}  // namespace kh2coop
