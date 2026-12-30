"""The installer's kh2coop.ini: the co-op settings that have to match on every PC (tools/make_installer.py writes it)."""

# Shared co-op settings. {connection} is the only brace field in the text. Every
# KEY=VALUE setting gets its own line and comments never share one, so the file
# stays easy to read back.
_INI_HEAD = (
    '; Put this file next to "KINGDOM HEARTS II FINAL MIX.exe".\n'
    "; For single player just use NEW GAME or LOAD: co-op stays off until you use ONLINE. Keep this\n"
    "; file: renaming it turns nothing off, it only drops the settings the party's games compare.\n"
    "; It holds the connection and the co-op features that have to match on every\n"
    "; PC, and it is replaced on every update. Each player's own settings are in\n"
    "; kh2coop_player.ini, which holds all of them. The mod writes its full default list on the first start.\n"
    "[kh2coop]\n"
    "{connection}\n"
)

# (comment, key, value)
_INI_SETTINGS = (
    ("Each other player's character shows up as a real copy.", "PUPPET", 1),
    ("The copies have collision.", "PUPPET_COLLIDE", 1),
    ("Enemies may pick a copy as their target.", "CLONE_TARGET", 1),
    ("Enemies turn to another player's character when it is nearer to them.", "COPY_AGGRO", 1),
    ("Log who hits whom and who targets whom (1 = on, 0 = off).", "AGGRO_LOG", 0),
    ("A hit on another player's copy is sent to that player's game.", "FORWARD_HITS", 1),
    ("Show the other players this many ms late, blended (-1 = as short as the connection allows, 0 = snap).",
     "INTERP_MS", -1),
    ("The host owns the world: Goofy and the enemies follow the host's, and "
     "everyone's hits count there.", "WORLD_SYNC", 1),
    ("Pausing during a fight pauses every player's game.", "PAUSE_SYNC", 1),
    ("Encounters spawn for every player.", "SPAWN_SYNC", 1),
    ("A lethal hit while another player is in the room downs you instead of "
     "killing; all players down = Game Over.", "DOWNED", 1),
    ("Enemies far from the host but near another player treat that one as the "
     "player (must match the host).", "AI_NEAREST_PLAYER", 1),
    ("All games leave a room's loading screen together.", "LOAD_BARRIER", 1),
    ("The host waits at most this long (ms) for the other games.",
     "LOAD_BARRIER_MS", 5000),
    ("Log one line per enemy every 250 ms (1 = on, 0 = off).", "PARITY", 0),
)

FRIEND_INI_TEMPLATE = _INI_HEAD + "".join(f"; {note}\n{key}={val}\n"
                          for note, key, val in _INI_SETTINGS)
