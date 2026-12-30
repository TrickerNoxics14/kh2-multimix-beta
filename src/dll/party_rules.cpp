// The party's gameplay rules (party_rules.hpp): the host decides, friends follow.
//
// Wire "KH2u" {u32 tag, u32 build, u32 serial, i32 values[3]}: the host's serial grows with every change; a friend
// takes a packet with a newer serial (counting from 0 again when the host was silent for kHostGoneMs: a restarted host
// counts from 1). Packets come in on the game's frame (NetLinkFrame), like the frame here: no locking.

#include "party_rules.hpp"

#include <windows.h>

#include <cstdint>
#include <cstdio>
#include <cstring>

#include "avatar_link.hpp"
#include "common.hpp"
#include "party_link.hpp"
#include "session_cap_rules.hpp"

namespace kh2coop {

namespace {

using u32 = std::uint32_t;

constexpr u32 kTag = 0x7532484B;  // "KH2u"
constexpr int kCount = static_cast<int>(PartyRule::Count);
constexpr ULONGLONG kSendEveryMs = 1000;
constexpr int kBurst = 3;          // sends right after a change
constexpr u32 kHostGoneMs = 5000;  // a friend: no rules packet for this long = the host is gone

#pragma pack(push, 1)
struct RulesPacket {
    u32 tag;
    u32 build;
    u32 serial;
    std::int32_t values[kCount];
};
#pragma pack(pop)

struct RuleInfo {
    const char* key;
    const char* name;
    int fallback, lo, hi;
};
// Today's defaults (enemy_scale.cpp, invincibility.cpp, auto_atlantica.cpp).
const RuleInfo kRules[kCount] = {
    {"ENEMY_SCALE", "Enemy HP", 50, 0, 200},
    {"INVINCIBLE", "Invincible", 0, 0, 1},
    {"AUTO_ATLANTICA", "Auto Atlantica", session_cap::kAutoAtlanticaDefault, 0, 1},
};

int g_own[kCount] = {};       // this game's own values
bool g_chosen[kCount] = {};   // ... picked by the player, not the default
int g_host[kCount] = {};      // a friend: the host's last values
bool g_ownWins[kCount] = {};  // a friend: changed by itself after the host left
bool g_heard = false;         // a friend: the host's rules came in during this party
u32 g_heardMs = 0;            // NetLinkNowMs of the host's last rules packet
u32 g_lastSerial = 0;
u32 g_serial = 1;  // the host's
ULONGLONG g_lastSend = 0;
int g_burst = 0;
bool g_inited = false;

int Clamp(int i, int v) { return v < kRules[i].lo ? kRules[i].lo : v > kRules[i].hi ? kRules[i].hi : v; }

int StartValue(int i) {
    char name[48];
    std::snprintf(name, sizeof(name), "KH2COOP_%s", kRules[i].key);
    char text[16] = {};
    g_chosen[i] = SettingText(name, text, sizeof(text)) && text[0];
    const int v = SettingInt(name, kRules[i].fallback);
    if (i == session_cap::kRuleInvincible && session_cap::InvincibleStoredDropped(BetaBuild(), v))
        LogLine("beta: Invincible is not in the beta: the stored %s=%d is ignored", name, v);
    switch (static_cast<PartyRule>(i)) {
        case PartyRule::EnemyScale: return Clamp(i, v == 1 ? 50 : v);  // 1 = the first version's "on" (enemy_scale.cpp)
        case PartyRule::Invincible: return session_cap::PartyRuleEffective(BetaBuild(), i, v == 1 ? 1 : 0);
        case PartyRule::AutoAtlantica: return v == 1 ? 1 : 0;
        default: return Clamp(i, v);
    }
}

bool Hosting() { return NetLinkLobbyUp() && NetLinkHasRole() && NetLinkIsHost(); }
bool Friend() { return NetLinkLobbyUp() && NetLinkHasRole() && !NetLinkIsHost(); }
bool HostHere() { return g_heard && NetLinkNowMs() - g_heardMs <= kHostGoneMs; }
int Index(PartyRule r) {
    const int i = static_cast<int>(r);
    return i >= 0 && i < kCount ? i : -1;
}

void Send() {
    RulesPacket p{};
    p.tag = kTag;
    p.build = NetLinkBuild();
    p.serial = g_serial;
    for (int i = 0; i < kCount; ++i) p.values[i] = g_own[i];
    NetLinkSendRaw(&p, static_cast<int>(sizeof(p)));
    g_lastSend = GetTickCount64();
}

void Forget(const char* why) {
    if (!g_heard) return;
    g_heard = false;
    g_lastSerial = 0;
    for (bool& w : g_ownWins) w = false;
    LogLine("party rules: %s: our own rules again", why);
}

void LogInEffect() {
    LogLine("party rules: in effect: Enemy HP %d, Invincible %d, Auto Atlantica %d (%s)",
        PartyRuleValue(PartyRule::EnemyScale),
        PartyRuleValue(PartyRule::Invincible), PartyRuleValue(PartyRule::AutoAtlantica),
        Hosting() ? "we host: ours, sent to the party" : !Friend() ? "alone: ours"
        : HostHere() ? "the host's" : g_heard ? "the host's last, the host is gone" : "ours, the host not heard yet");
}

}  // namespace

const char* PartyRuleKey(PartyRule r) {
    const int i = Index(r);
    return i < 0 ? "" : kRules[i].key;
}

int PartyRuleValue(PartyRule r) {
    const int i = Index(r);
    if (i < 0) return 0;
    if (!g_inited) PartyRulesInit();
    // the beta has no Invincible, whatever a stored value, an environment variable or a packet says
    if (g_heard && Friend() && !g_ownWins[i]) return session_cap::PartyRuleEffective(BetaBuild(), i, g_host[i]);
    return session_cap::PartyRuleEffective(BetaBuild(), i, g_own[i]);
}

bool PartyRuleChosen(PartyRule r) {
    const int i = Index(r);
    if (!g_inited) PartyRulesInit();
    return i >= 0 && g_chosen[i];
}

bool PartyRulesSetByHost() { return Friend() && HostHere(); }

bool PartyRuleSet(PartyRule r, int value) {
    const int i = Index(r);
    if (i < 0) return false;
    if (!g_inited) PartyRulesInit();
    value = Clamp(i, value);
    if (!session_cap::PartyRuleOffered(BetaBuild(), i)) {
        LogLine("beta: %s is not in the beta: %d refused", kRules[i].name, value);
        return false;
    }
    if (PartyRulesSetByHost()) {
        LogLine("party rules: %s %d refused: set by the host", kRules[i].name, value);
        return false;
    }
    g_own[i] = value;
    g_chosen[i] = true;
    if (g_heard && Friend()) g_ownWins[i] = true;  // the host is gone: this rule is ours from now on
    const bool saved = SetPlayerSetting(kRules[i].key, value);
    const bool host = Hosting();
    if (host) {
        ++g_serial;
        g_burst = kBurst;
    }
    LogLine("party rules: %s set to %d (%s%s)", kRules[i].name, value, saved ? "saved" : "NOT saved: the ini can't be written",
        host ? ", sent to the party" : "");
    return true;
}

void PartyRulesInit() {
    if (g_inited) return;
    g_inited = true;
    for (int i = 0; i < kCount; ++i) g_own[i] = StartValue(i);
    LogLine("party rules: ours: Enemy HP %d, Invincible %d, Auto Atlantica %d (a party's host decides "
        "them for everyone)", g_own[0], g_own[1], g_own[2]);
}

void PartyRulesFrame() {
    if (!g_inited) return;
    if (Hosting()) {
        Forget("we host now");
        const ULONGLONG now = GetTickCount64();
        if (g_burst > 0) {
            --g_burst;
            Send();
        } else if (now - g_lastSend >= kSendEveryMs) {
            Send();
        }
        return;
    }
    if (g_heard && (!Friend() || (!HostHere() && GameAtTitle()))) Forget(Friend() ? "the party is over" : "we left the party");
}

void PartyRulesOnPacket(const char* buf, int n) {
    if (!g_inited || n != static_cast<int>(sizeof(RulesPacket)) || !Friend()) return;
    RulesPacket p;
    std::memcpy(&p, buf, sizeof(p));
    if (p.build != NetLinkBuild() || NetLinkReceivePlayerId() != 0) return;  // the host's rules only
    const u32 now = NetLinkNowMs();
    const bool back = g_heard && !HostHere();
    if (!g_heard || back) g_lastSerial = 0;  // the host restarted or was away
    g_heardMs = now ? now : 1;
    if (p.serial <= g_lastSerial) return;
    g_lastSerial = p.serial;
    const bool first = !g_heard;
    if (back) {
        for (bool& w : g_ownWins) w = false;
        LogLine("party rules: the host is back: its rules again");
    }
    for (int i = 0; i < kCount; ++i) {
        const int v = Clamp(i, p.values[i]);
        const int before = first ? g_own[i] : PartyRuleValue(static_cast<PartyRule>(i));
        g_host[i] = v;
        if (v != before) LogLine("party rules: the host's %s is now %d", kRules[i].name, v);
    }
    g_heard = true;
    if (first) LogInEffect();
}

void PartyRulesDebug(int amount) {
    const int id = amount & 0xFF;
    const int value = amount >> 8;
    if (id == 0xFF) {
        LogInEffect();
        return;
    }
    LogLine("debug command: party rule %d -> %d", id, value);
    if (id < kCount) PartyRuleSet(static_cast<PartyRule>(id), value);
}

}  // namespace kh2coop
