// Add a unique id, menu name and isolated model prefix for each compatible skin.
KH2COOP_CHARACTER("sora", "Sora", "")
KH2COOP_CHARACTER("sora_kh3", "Sora KH3", "P_CX200")
KH2COOP_CHARACTER("sora_kh1", "Sora KH1", "P_CX300")
// A skin of another character: his look on Sora's skeleton and moves (so Drive Forms, summons, Limits and reaction
// commands all work), listed at a save point under that character. Online and in single player (save point, its
// Character page), like the bodies.
// P_CX400: tools/make_riku_skin.py makes it from the game's own Riku (P_EH000), with recoloured forms.
KH2COOP_SKIN_OF("riku", "riku_sora", "Riku - Sora Moves", "P_CX400")
// Roxas has a section of his own at a save point, with a dual wielding and a regular Roxas: his look on Sora's moves
// (P_CX100), and dual-wield Roxas (P_CX500, from Kite's Playable Dual Wield Roxas): his model and motions with the game's
// Roxas dual-wield moveset and form.
KH2COOP_SKIN_OF("roxas_section", "roxas", "Roxas", "P_CX100")
KH2COOP_DUAL_SKIN_OF("roxas_section", "roxas_dual", "Roxas - Dual Wield", "P_CX500")
// A character with a body of his own in the game, not a skin over Sora's motions: his model, motion set and moves
// (object id), and his own weapon (its object). Online and in single player.
KH2COOP_BODY("riku", "Riku", 0x819, 0x317)  // P_EH000, his party member's; W_EH000, Way to the Dawn
// A section only: a save point row that opens its looks; never worn itself. Its looks speak with that object's battle
// voice (look_voice.cpp; 0 = Sora's): Roxas's is P_EX110 (0x5A, member 14 "roxas"; its banks <world>0_roxas come from
// tools/make_roxas_voice.py).
KH2COOP_SECTION("roxas_section", "Roxas", 0x5A)
