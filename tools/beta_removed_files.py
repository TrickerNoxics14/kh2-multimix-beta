"""The mod files the open beta package does not ship.

KKD_OVER_SS: the files of KKDoverSS.kh2pcpatch (Kingdom Key D over a Keyblade: W_EX010_30* models, its picture, and the five
msg/<lang>/sys.bar files, whose KKD texts are the only change the patch makes to them).
SEPHIROTH_REFIGHTABLE: the files of SephirothRefightable.kh2pcpatch (the event effects, hb.bar and hb01.ard changes, F_CZ240,
libretto-hb.bar and the three whole data files 00objentry.bin, 03system.bin and 07localset.bin that the patch changes).
Both lists are the destinations named in runtime/extra-mods/kh2pcpatch-manifest.json. Paths are relative to mod/kh2, with /.

Why the beta ships none of those eight data files: tools/make_installer.py copies the files of both patches from
runtime/mod/kh2, and tools/build_keyblade_data.py rebuilds 03system.bin, 00objentry.bin and the five sys.bar files there from
the patched copies kept as its baseline, with Endless Void's rows on top. So those tables carry the Sephiroth and KKD changes;
07localset.bin is the Sephiroth patch's file as it is. Without them the game reads its own files, which is the game without
KKD, Sephiroth and Endless Void. Endless Void (item 602, object 0x1301, its model and picture) needs those tables, so it is
out of the beta too: the DLL's self-check turns it off ("endless void: off (no item row 602)", endless_void.cpp) and nothing
is granted.
"""

KKD_OVER_SS = (
    "msg/fr/sys.bar",
    "msg/gr/sys.bar",
    "msg/it/sys.bar",
    "msg/sp/sys.bar",
    "msg/us/sys.bar",
    "obj/W_EX010_30.a.us",
    "obj/W_EX010_30.mdlx",
    "obj/W_EX010_30_NM.a.us",
    "obj/W_EX010_30_NM.mdlx",
    "obj/W_EX010_30_TR.a.us",
    "obj/W_EX010_30_TR.mdlx",
    "obj/W_EX010_30_WI.a.us",
    "obj/W_EX010_30_WI.mdlx",
    "remastered/itempic/item-046.imd/-0.dds",
    "remastered/obj/W_EX010_30.a.us/-0.dds",
    "remastered/obj/W_EX010_30.a.us/se/obj/se500",
    "remastered/obj/W_EX010_30.mdlx/-0.dds",
    "remastered/obj/W_EX010_30_NM.a.us/-0.dds",
    "remastered/obj/W_EX010_30_NM.a.us/se/obj/se500",
    "remastered/obj/W_EX010_30_NM.mdlx/-0.dds",
    "remastered/obj/W_EX010_30_TR.a.us/-0.dds",
    "remastered/obj/W_EX010_30_TR.a.us/se/obj/se500",
    "remastered/obj/W_EX010_30_TR.mdlx/-0.dds",
    "remastered/obj/W_EX010_30_WI.a.us/-0.dds",
    "remastered/obj/W_EX010_30_WI.a.us/se/obj/se500",
    "remastered/obj/W_EX010_30_WI.mdlx/-0.dds",
)

SEPHIROTH_REFIGHTABLE = (
    "00objentry.bin",
    "03system.bin",
    "07localset.bin",
    "ard/fr/hb01.ard",
    "ard/gr/hb01.ard",
    "ard/it/hb01.ard",
    "ard/sp/hb01.ard",
    "ard/us/hb01.ard",
    "event/effect/cz_event_000.pax",
    "event/effect/cz_event_001.pax",
    "libretto-hb.bar",
    "msg/fr/hb.bar",
    "msg/gr/hb.bar",
    "msg/it/hb.bar",
    "msg/sp/hb.bar",
    "msg/us/hb.bar",
    "obj/F_CZ240.a.jp",
    "obj/F_CZ240.a.us",
    "obj/F_CZ240.mdlx",
    "remastered/event/effect/cz_event_000.pax/-0.dds",
    "remastered/event/effect/cz_event_000.pax/-1.dds",
    "remastered/event/effect/cz_event_000.pax/-10.dds",
    "remastered/event/effect/cz_event_000.pax/-11.dds",
    "remastered/event/effect/cz_event_000.pax/-12.dds",
    "remastered/event/effect/cz_event_000.pax/-2.dds",
    "remastered/event/effect/cz_event_000.pax/-3.dds",
    "remastered/event/effect/cz_event_000.pax/-4.dds",
    "remastered/event/effect/cz_event_000.pax/-5.dds",
    "remastered/event/effect/cz_event_000.pax/-6.dds",
    "remastered/event/effect/cz_event_000.pax/-7.dds",
    "remastered/event/effect/cz_event_000.pax/-8.dds",
    "remastered/event/effect/cz_event_000.pax/-9.dds",
    "remastered/event/effect/cz_event_001.pax/-0.dds",
    "remastered/event/effect/cz_event_001.pax/-1.dds",
    "remastered/event/effect/cz_event_001.pax/-10.dds",
    "remastered/event/effect/cz_event_001.pax/-11.dds",
    "remastered/event/effect/cz_event_001.pax/-12.dds",
    "remastered/event/effect/cz_event_001.pax/-2.dds",
    "remastered/event/effect/cz_event_001.pax/-3.dds",
    "remastered/event/effect/cz_event_001.pax/-4.dds",
    "remastered/event/effect/cz_event_001.pax/-5.dds",
    "remastered/event/effect/cz_event_001.pax/-6.dds",
    "remastered/event/effect/cz_event_001.pax/-7.dds",
    "remastered/event/effect/cz_event_001.pax/-8.dds",
    "remastered/event/effect/cz_event_001.pax/-9.dds",
    "remastered/msg/fr/hb.bar/FR_hb_bar0.png",
    "remastered/msg/gr/hb.bar/GR_hb_bar0.png",
    "remastered/msg/it/hb.bar/IT_hb_bar0.png",
    "remastered/msg/sp/hb.bar/SP_hb_bar0.png",
    "remastered/msg/us/hb.bar/US_hb_bar0.png",
    "remastered/obj/F_CZ240.a.jp/-0.dds",
    "remastered/obj/F_CZ240.a.jp/-1.dds",
    "remastered/obj/F_CZ240.a.jp/-2.dds",
    "remastered/obj/F_CZ240.a.jp/-3.dds",
    "remastered/obj/F_CZ240.a.jp/-4.dds",
    "remastered/obj/F_CZ240.a.jp/-5.dds",
    "remastered/obj/F_CZ240.a.jp/se/obj/se399",
    "remastered/obj/F_CZ240.a.us/-0.dds",
    "remastered/obj/F_CZ240.a.us/-1.dds",
    "remastered/obj/F_CZ240.a.us/-2.dds",
    "remastered/obj/F_CZ240.a.us/-3.dds",
    "remastered/obj/F_CZ240.a.us/-4.dds",
    "remastered/obj/F_CZ240.a.us/-5.dds",
    "remastered/obj/F_CZ240.a.us/se/obj/se399",
)

# Endless Void (tools/make_endless_void_files.py SHIP): the Keyblade's model, effects, textures and picture. Its rows live in the
# data files above, which the beta does not ship, so the beta has none of it either. Matched by path part.
ENDLESS_VOID_PARTS = ("w_ex010_s0", "item-360.imd")

# The one-Keyblade Roxas's own moves: in the beta his look plays Sora's.
ROXAS_MOVES = ("p_cx100.mset", "p_cx100_key.mset")

# Riku, dual-wield Roxas, the PvP pages' and the Game Over screen's pictures, by path part prefix, and any part containing
# "riku".
LOOK_PART_PREFIXES = ("p_cx400", "p_cx500", "w_ex010_rx", "lobby_roxas_dual", "over_", "pvp_")

_EXACT = frozenset(KKD_OVER_SS) | frozenset(SEPHIROTH_REFIGHTABLE)


def beta_removed(rel):
    """True for a path (relative to mod/kh2, with /) that the beta zip does not ship."""
    if rel in _EXACT:
        return True
    for part in rel.split("/"):
        low = part.lower()
        if low.startswith(LOOK_PART_PREFIXES) or low in ROXAS_MOVES or "riku" in low:
            return True
        if low.startswith(ENDLESS_VOID_PARTS[0]) or low == ENDLESS_VOID_PARTS[1]:
            return True
        # a KKD model by name (every variant and its textures), in case a file of it is not in the list above
        if low.startswith("w_ex010_30"):
            return True
    return False
