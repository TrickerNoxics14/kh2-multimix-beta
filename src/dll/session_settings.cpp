// Session settings: build, send, receive, apply and clear the host's WORLD set.
// See session_settings_rules.hpp for the classes and the wire.
#include "session_settings.hpp"

#include <windows.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "avatar_link.hpp"
#include "capability_rules.hpp"
#include "common.hpp"
#include "party_link.hpp"
#include "reliable_link.hpp"
#include "session_settings_rules.hpp"

namespace kh2coop {
namespace {

namespace ss = session_settings;

ss::HostValues g_host;             // a friend: the host's current set
std::uint16_t g_sendSerial = 0;    // the host: increases per send
bool g_effectiveLogged = false;    // the host: the effective-set line is told once per session

// A key this game set explicitly (environment, launch file or ini) with a number as its value.
bool OwnExplicit(const ss::Key& k, int* value) {
    char text[64];
    if (!SettingText(k.name, text, sizeof(text))) return false;
    const char c = text[0];
    if (!((c >= '0' && c <= '9') || c == '-' || c == '+')) return false;  // a text value (a list, a path) does not travel
    *value = std::atoi(text);
    return true;
}

// "KH2COOP_WORLD_SYNC=0 KH2COOP_PUPPET=1 ..." in lines of at most 200 characters.
void LogKeyValues(const char* head, const char* const* names, const int* values, int count) {
    char line[256];
    int len = std::snprintf(line, sizeof(line), "%s", head);
    for (int i = 0; i < count; ++i) {
        char item[96];
        const int n = std::snprintf(item, sizeof(item), " %s=%d", names[i], values[i]);
        if (len + n > 200) {
            LogLine("%s", line);
            len = std::snprintf(line, sizeof(line), "session settings: effective WORLD set (continued):");
        }
        len += std::snprintf(line + len, sizeof(line) - static_cast<std::size_t>(len), "%s", item);
    }
    LogLine("%s", line);
}

}  // namespace

bool SessionSettingsActive() { return g_host.Active(); }

bool SessionSettingsHostValue(std::uint16_t index, int* value) { return g_host.Get(index, value); }

void SessionSettingsLogEffective() {
    const char* names[ss::kMaxKeys];
    int values[ss::kMaxKeys];
    int count = 0;
    for (int i = 0; i < ss::kKeyCount; ++i) {
        const ss::Key& k = ss::kKeys[i];
        if (k.cls != ss::Class::World) continue;
        int v = 0;
        const bool have = g_host.Active() ? g_host.Get(k.index, &v) : OwnExplicit(k, &v);
        if (!have) continue;
        names[count] = k.name;
        values[count] = v;
        ++count;
    }
    char head[96];
    std::snprintf(head, sizeof(head), "session settings: effective WORLD set (%d explicit, %s):", count,
                  g_host.Active() ? "the host's" : "ours");
    LogKeyValues(head, names, values, count);
}

void SessionSettingsSendTo(int memberId) {
    if (!NetLinkIsHost() || memberId < 0 || memberId >= static_cast<int>(kPartyPlayerCount)) return;
    if (!NetLinkPeerHasCap(memberId, capability::kCapSessionSettings)) {
        // Caps still unknown: silent, the caps-known hook calls again. Known without the bit: say so (once per new game).
        if (NetLinkPeerHasCap(memberId, capability::kCapReliable)) LogLine("session settings: P%d has no settings channel", memberId + 1);
        return;
    }
    static ss::Entry entries[ss::kMaxKeys];
    const int count = ss::BuildEntries(OwnExplicit, entries, ss::kMaxKeys);
    const int parts = ss::PartCount(count);
    const std::uint16_t serial = ++g_sendSerial;
    const int dest = NetLinkPartyOnline() ? memberId : kReliablePeer;
    for (int part = 0; part < parts; ++part) {
        unsigned char buf[sizeof(ss::Header) + ss::kEntriesPerPart * sizeof(ss::Entry)];
        const int from = part * ss::kEntriesPerPart;
        const int here = count - from < ss::kEntriesPerPart ? count - from : ss::kEntriesPerPart;
        ss::Header h {};
        h.tag = ss::kSessionSettingsTag;
        h.version = NetLinkWireVersion();
        h.build = NetLinkBuild();
        h.setSerial = serial;
        h.part = static_cast<std::uint8_t>(part);
        h.parts = static_cast<std::uint8_t>(parts);
        h.count = static_cast<std::uint16_t>(here > 0 ? here : 0);
        std::memcpy(buf, &h, sizeof(h));
        if (here > 0) std::memcpy(buf + sizeof(h), entries + from, static_cast<std::size_t>(here) * sizeof(ss::Entry));
        ReliableSendNoted("settings", dest, buf, static_cast<int>(sizeof(h)) + (here > 0 ? here : 0) * static_cast<int>(sizeof(ss::Entry)));
    }
    LogLine("session settings: sent set %u to P%d (%d keys, %d part%s)", static_cast<unsigned>(serial), memberId + 1, count, parts,
            parts == 1 ? "" : "s");
    if (!g_effectiveLogged) {
        g_effectiveLogged = true;
        SessionSettingsLogEffective();
    }
}

// Told when this game and the host differ on a key: a WORLD key the friend plays with the host's value, an install-time
// key it keeps for this launch, a BENCH key it ignores.
static void ReportDifferences() {
    int installDiffs = 0;
    const char* firstInstall = nullptr;
    for (int i = 0; i < ss::kKeyCount; ++i) {
        const ss::Key& k = ss::kKeys[i];
        if (k.cls == ss::Class::Personal) continue;
        int hostV = 0, ownV = 0;
        const bool hostHas = g_host.Get(k.index, &hostV);
        const bool ownHas = OwnExplicit(k, &ownV);
        if (!hostHas && !ownHas) continue;
        if (hostHas && ownHas && hostV == ownV) continue;
        char host[32], ours[32];
        if (hostHas) std::snprintf(host, sizeof(host), "host %d", hostV); else std::snprintf(host, sizeof(host), "host default");
        if (ownHas) std::snprintf(ours, sizeof(ours), "ours %d", ownV); else std::snprintf(ours, sizeof(ours), "ours default");
        if (k.cls == ss::Class::Bench) {
            if (hostHas && ownHas) LogLine("session settings: bench key %s differs (host %d, ours %d)", k.name, hostV, ownV);
            continue;
        }
        if (ss::kInstallFlags[k.index]) {
            LogLine("session settings: %s is install-time: %s, %s, applies at the next launch", k.name, host, ours);
            if (!firstInstall) firstInstall = k.name;
            ++installDiffs;
            continue;
        }
        if (hostHas) LogLine("session settings: %s: %s, %s (host's used)", k.name, host, ours);
        else LogLine("session settings: %s: %s, %s (host's used)", k.name, ours, host);
    }
    if (firstInstall) NetLinkRaiseSettingsNotice(firstInstall, installDiffs - 1);
}

void SessionSettingsOnPacket(const unsigned char* buf, int n) {
    if (!buf || n < static_cast<int>(sizeof(ss::Header))) return;
    if (NetLinkIsHost() || NetLinkReceivePlayerId() != 0) return;  // only the host's set counts, and only a friend takes one
    ss::Header h {};
    std::memcpy(&h, buf, sizeof(h));
    if (h.tag != ss::kSessionSettingsTag || h.version != NetLinkWireVersion() || h.build != NetLinkBuild()) return;
    if (h.count > ss::kEntriesPerPart || n < static_cast<int>(sizeof(h)) + h.count * static_cast<int>(sizeof(ss::Entry))) return;
    ss::Entry e[ss::kEntriesPerPart];
    if (h.count) std::memcpy(e, buf + sizeof(h), static_cast<std::size_t>(h.count) * sizeof(ss::Entry));
    if (!g_host.OnPart(h.setSerial, h.part, h.parts, e, h.count)) return;
    LogLine("session settings: received the host's set %u (%d keys)", static_cast<unsigned>(g_host.Serial()), g_host.Count());
    if (g_host.Unknown()) LogLine("session settings: %d of the host's keys are not in this version", g_host.Unknown());
    ReportDifferences();
    SessionSettingsLogEffective();
}

void SessionSettingsClear() {
    if (g_host.Active()) {
        const int n = g_host.Count();
        g_host.Clear();
        LogLine("session settings: back to ours (%d keys)", n);
    }
    g_effectiveLogged = false;
}

void SessionSettingsInit() { NetLinkRegisterCapsKnown(&SessionSettingsSendTo); }

}  // namespace kh2coop
