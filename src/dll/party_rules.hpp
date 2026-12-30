#pragma once
// The party's gameplay rules: the settings that change the game for everyone. The host decides them.
//
// - Alone, or as the party's host: a rule is this game's own live value. It starts from kh2coop_player.ini (or the
//   KH2COOP_ environment variable that wins at start) and changes with PartyRuleSet, which also saves the ini.
// - The host sends its rules to the party ("KH2u", party_rules.cpp): three times on every change, then once a second.
// - A friend runs the host's rules from the first packet on and can't change them while the host is there
//   (PartyRuleSet refuses: "set by the host"). Its own ini keeps its own values for when it plays alone or hosts.
// - The host drops: the friend keeps the host's last rules (the party isn't over yet), but its rows can be changed
//   again; a rule the friend changes then is its own. Back at the title with no host, the party is over: its own rules.
namespace kh2coop {

enum class PartyRule : int { EnemyScale = 0, Invincible = 1, AutoAtlantica = 2, Count = 3 };

// The value in effect in this game: Enemy HP (extra percent per player past the first, 0-200), Invincible (0/1),
// Auto Atlantica (0/1).
int PartyRuleValue(PartyRule r);
// This player set it (the menu, the ini or this start's own setting); false: the mod's default.
bool PartyRuleChosen(PartyRule r);
// True for a friend while the party's host is there: its Party Rules rows are read-only.
bool PartyRulesSetByHost();
// Changes a rule: false (logged "refused: set by the host") when PartyRulesSetByHost(); else the live value, the ini,
// and for the host the party at once.
bool PartyRuleSet(PartyRule r, int value);
// The ini key (no KH2COOP_ prefix).
const char* PartyRuleKey(PartyRule r);

void PartyRulesInit();
void PartyRulesFrame();  // co-op on or off: the host's sends, the end of a party
void PartyRulesOnPacket(const char* buf, int n);
// Debug command 40 (tools/debug_cmd.py rule <id> <value> | rule show): `amount` = id | value << 8; id 255 logs the
// rules in effect.
void PartyRulesDebug(int amount);

}  // namespace kh2coop
