"""The lobby characters' poses and their breathing as numbers for the mod: src/dll/lobby_poses.inc.

Usage: py -3 tools/make_lobby_poses.py SOURCE_DIR [OUT.inc]
  SOURCE_DIR/poses/<name>.json   a posed armature (Blender: every bone's rest and pose matrix, the camera)
  SOURCE_DIR/rigs/<model>.txt    a model's bones (parent, rest matrix) and its skin
  SOURCE_DIR/moves/<Name>.json   the pose's animation, where there is one: of every joint how far it is from the pose, frame by
                                 frame (Blender: turn x y z w and shift, metres, +z up, -y ahead); the last frame is the first
  (the sources are not in the repository: build/lobby_poses)

A pose was made on a cutscene model (H_EX...); here it goes onto the skeleton the lobby's model has, bone by bone, by the
place a bone has at rest. A bone without a partner moves with its parent. Onto another body (Riku's) it goes by body part,
and the hands are put where they were to the chest.
A pose without an animation breathes by a formula in the mod (src/dll/lobby_poses.cpp): that needs the joints' bones and which joint every bone follows.
Standing, the feet are at 0; sitting, the seat is. Seen from the front as the pose's own picture was.
"""
import json
import pathlib
import sys

import numpy as np

SORA = dict(leg=(7.7, 88.5, -.8), knee=(7.7, 58.2, 1.2), ankle=(7.7, 15.4, -2.4), shoulder=(12.2, 128.8, -5.2), elbow=(35.9, 128.8, -5.2),
            wrist=(57.1, 128.8, -4.4), spine=(0, 112.9, -.6), chest=(0, 132.4, -5.2), head=(0, 141.2, -3.7))
RIKU = dict(leg=(9.5, 96, -2.5), knee=(9.5, 58.8, -3.5), ankle=(9.5, 17.1, -8.3), shoulder=(17.6, 146.4, -7.7), elbow=(41.1, 146.4, -8.3),
            wrist=(66.5, 146.4, -7), spine=(0, 133.9, -1.8), chest=(0, 154.4, -7.1), head=(0, 161.7, -4.7))
W, H, P = "place", "head", "hips"  # what a hand holds on to
PARTS = ["hips", "pelvis", "spine", "chest", "head"] + [k + s for s in ("_L", "_R") for k in ("shoulder", "elbow", "wrist", "leg", "knee", "ankle")]  # LobbyJoint
# name: pose, the rig it was made on, the lobby's model, left and right hand, sitting, by body part
POSES = {
    "SoraSit": ("sora_sit", "H_EX500", "P_EX100", W, W, True, False),
    "SoraStand": ("game_stance", "P_EX100", "P_EX100", None, None, False, False),
    "SoraStand2": ("sora_kh1_stand2", "H_EX500_KH1F", "P_EX100", None, H, False, False),
    "Kh1Sit": ("sora_kh1_sit", "H_EX500_KH1F", "P_EX100_KH1F", W, W, True, False),
    "Kh1Stand": ("game_stance_kh1", "P_EX100_KH1F", "P_EX100_KH1F", None, None, False, False),
    "Kh1Stand2": ("sora_kh1_stand2", "H_EX500_KH1F", "P_EX100_KH1F", None, H, False, False),
    "RoxasSit": ("game_stance", "P_EX100", "P_CX100", W, W, True, False),
    "RoxasStand": ("roxas_stand", "H_EX510", "P_CX100", P, P, False, False),
    "RikuSkinStand": ("riku_stand", "H_EX710", "P_CX400", None, None, False, True),
    "RikuSit": ("sora_sit", "H_EX500", "P_EH000", W, W, True, True),
    "RikuStand": ("riku_stand", "H_EX710", "P_EH000", None, None, False, False),
}
# On the pillar (its top is a disc round the origin, y = 0): where the hips are, and of each leg where the ankle is, the shoe's
# turn and dip in degrees and where the knee points. Left first; seen with the hips looking ahead. A standing shoe is flat.
HANGING = (9, -36, 37, 6, 14, (.1, 1, .6))
PLACED = {
    "SoraSit": dict(hips=(1, 3), legs=(HANGING, (-3, 16, 24, -60, 0, (-.8, .8, .3)))),
    "SoraStand": dict(hips=(0, -7), legs=((12, None, -10, 14, 0, (.3, 0, 1)), (-12, None, -7, -14, 0, (-.3, 0, 1)))),
    "SoraStand2": dict(hips=(-2, -8), legs=((12, None, -8, 8, 0, (.3, 0, 1)), (-11.6, None, -11, -5, 0, (-.1, 0, 1)))),
    "Kh1Sit": dict(hips=(0, 4), legs=(HANGING, (-8, -22, 52, -8, 2, (-.15, 1, .5)))),
    "Kh1Stand": dict(hips=(0, -7), legs=((12, None, -10, 14, 0, (.3, 0, 1)), (-12, None, -7, -14, 0, (-.3, 0, 1)))),
    "Kh1Stand2": dict(hips=(-2, -8), legs=((12, None, -8, 8, 0, (.3, 0, 1)), (-11.6, None, -11, -5, 0, (-.1, 0, 1)))),
    "RoxasSit": dict(hips=(0, 3), legs=((17, -36, 38, 20, 12, (.7, 1, .6)), (-18, -34, 42, -24, 10, (-.75, 1, .5)))),
    "RoxasStand": dict(hips=(0, -4), legs=((11.6, None, -11, 4, 0, (.1, 0, 1)), (-11.6, None, -9, -6, 0, (-.1, 0, 1)))),
    "RikuSkinStand": dict(hips=(0, -8), legs=((8, None, -10, 8, 0, (.1, 0, 1)), (-8, None, -9, -8, 0, (-.1, 0, 1)))),
    "RikuSit": dict(hips=(0, 3), legs=((9, -34, 40, 6, 14, (.1, 1, .6)), (-8, -28, 46, -8, 10, (-.15, 1, .5)))),
    "RikuStand": dict(hips=(0, -8), legs=((9, None, -11, 8, 0, (.1, 0, 1)), (-9, None, -10, -8, 0, (-.1, 0, 1)))),
}
# Sitting leant forward: degrees (the head goes up again and ahead), and of each hand its place from the knee, where the elbow points, the hand, and its back.
FACES = {"SoraStand": 14, "Kh1Stand": 14, "RoxasSit": 6}  # the game's stance stands askew: the hips' turn on the pillar, degrees
LEANT = {
    "RoxasSit": dict(back=30, head=-24, turn=-24, arms=(((-1, 8, 5), (1, -.2, -.6), (-.35, -.75, .55), (.35, .5, .8)), ((0, 8, 1), (-1, -.2, -.6), (.3, -.8, .5), (-.35, .5, .8)))),
}
# What the wind takes. Of a bone at rest: the place it hangs from, which way is away from the body, and how far a gust lifts it. A
# hem lies on the back and the belly, not on the chest it is sewn to: "lies on".
HEM = [(70, 0, 0, -1), (129, .3, 0, 1), (131, .9, 0, .4), (133, 1, 0, -.1), (135, .55, 0, -.85), (221, -.3, 0, 1), (223, -.9, 0, .4), (225, -1, 0, -.1), (227, -.55, 0, -.85)]
SORAS = [(i, (1, 16, .6), n, 40, "spine") for i, *n in HEM]
SITTING_LIFT = 18
SPIKES = [(i, None, (0, 0, 0), 11, None) for i in (143, 145, 147, 149, 151, 153, 155, 157, 159, 161, 163)]
HOOD = [(73, (0, 135, -11), (0, .3, -1), 22, None)]
LONG_HAIR = [(i, (0, 168, -12), (0, 0, 0), 24, None) for i in (104, 106, 108, 110, 112, 114, 116)] + [(i, None, (0, 0, 0), 9, None) for i in (118, 119, 121, 122, 124, 125, 127, 129, 131, 133, 135, 137, 139, 142, 144, 146, 148)]
CLOTH = {"P_EX100": SORAS + SPIKES + HOOD, "P_EX100_KH1F": SORAS + SPIKES + HOOD, "P_CX100": SORAS, "P_CX400": [], "P_EH000": LONG_HAIR}
CROSSED = (.7, 0, 8, 25)  # of Riku's arms on Sora's skeleton: how far from the chest, how far crossed, how much lower, the hands' tilt
SHOES_APART = 1  # facing the camera they stand on a thin beam: this far from shoe to shoe at most
TO_BLENDER = np.array([[1, 0, 0, 0], [0, 0, -1, 0], [0, 1, 0, 0], [0, 0, 0, 1.]])


def rig(path):
    """Parents, rest matrices (row vectors, as the game keeps them), and every corner of the skin as (bone, x, y, z, weight) lists."""
    parents, rest, skin = [], [], []
    for line in open(path):
        a = line.split()
        if a[0] == "b":
            m = np.eye(4)
            m[:, :3] = np.array([float(x) for x in a[3:15]]).reshape(4, 3)
            parents.append(int(a[2]))
            rest.append(m)
        elif a[0] == "v":
            f = [float(x) for x in a[1:]]
            skin.append([f[8 + 5 * k:13 + 5 * k] for k in range((len(f) - 8) // 5)])
    return parents, np.array(rest), skin


def pose(path):
    """Of a posed armature: parents, each bone's move (column vectors, game units), rest places; the camera's turn in degrees."""
    r = json.load(open(path))
    bones = r["arm"][0]["bones"]
    at = {b["n"]: i for i, b in enumerate(bones)}
    grow = np.diag([100, 100, 100, 1.])
    back = np.linalg.inv(TO_BLENDER)
    moves = [back @ grow @ np.array(b["pose"]) @ np.linalg.inv(np.array(b["rest"])) @ np.linalg.inv(grow) @ TO_BLENDER for b in bones]
    places = [(back @ grow @ np.array(b["rest"]))[:3, 3] for b in bones]
    look = -np.array(next(o for o in r["objects"] if o["type"] == "CAMERA")["world"])[:3, 2]
    return [at.get(b["parent"], -1) for b in bones], np.array(moves), np.array(places), np.degrees(np.arctan2(-look[0], look[1]))


def stance(path, rest):
    """The same of a motion of the game's own: every bone's matrix at one moment, on the skeleton the lobby's model has."""
    world = np.tile(np.eye(4), (len(rest), 1, 1))
    lines = [[float(x) for x in line.split()[2:]] for line in open(path)]
    for i in range(len(rest)):
        m = np.array(lines[min(i, len(lines) - 1)]).reshape(4, 3)
        u, size, v = np.linalg.svd(m[:3])
        world[i][:, :3] = np.vstack([u @ v * size.mean(), m[3]])  # a motion squashes a few bones a little
    return np.array([(np.linalg.inv(r) @ m).T for r, m in zip(rest, world)])


def plain(moves, parents, rest, skin, named):
    """A motion turns bones that carry no skin its own way (they steer the legs and arms): each gets the move of the one after it at its place that does."""
    weight = np.zeros(len(parents))
    for corner in skin:
        for c in corner:
            weight[int(c[0])] += c[4]
    moves = moves.copy()
    for i in named.values():
        chain = [k for k in range(i, len(parents)) if np.linalg.norm(rest[k][3, :3] - rest[i][3, :3]) < .3]
        chain = [k for k in chain if k == i or parents[k] in chain or parents[parents[k]] in chain]
        last = max(chain, key=lambda k: (weight[k], k))
        while last != i and last >= 0:
            moves[parents[last]] = moves[last]
            last = parents[last]
    return moves


def joints(parents, places, spots):
    """Body part -> bone: by the joint's place at rest; of several there the one nearest the root, which all the skin below follows."""
    def depth(i):
        return 0 if i < 0 else 1 + depth(parents[i])
    out = {"hips": 0, "pelvis": 1}
    for part, p in spots.items():
        for side, sign in ((("_L", 1), ("_R", -1)) if p[0] else (("", 1),)):
            near = [i for i in range(len(parents)) if i not in out.values() and np.linalg.norm(places[i] - np.array(p) * (sign, 1, 1)) < .3]
            assert near, f"no bone for {part}{side}"
            out[part + side] = min(near, key=lambda i: (depth(i), i))
    return out


def shift(p):
    m = np.eye(4)
    m[:3, 3] = p
    return m


def about(p, axis, degrees):
    a = np.asarray(axis, float) / np.linalg.norm(axis)
    t = np.radians(degrees)
    k = np.array([[0, -a[2], a[1]], [a[2], 0, -a[0]], [-a[1], a[0], 0]])
    m = np.eye(4)
    m[:3, :3] = np.eye(3) + np.sin(t) * k + (1 - np.cos(t)) * k @ k
    return shift(p) @ m @ shift(-np.asarray(p))


def turn(p, u, v):
    """The least turn about p that brings the direction u onto v."""
    u, v = u / np.linalg.norm(u), v / np.linalg.norm(v)
    c = np.cross(u, v)
    s = np.linalg.norm(c)
    return np.eye(4) if s < 1e-9 else about(p, c, np.degrees(np.arctan2(s, u @ v)))


def ap(m, p):
    return (m @ np.append(p, 1))[:3]


def limb(root, a, b, c, goal):
    """The moves of an upper and a lower limb (joints a, b, c, carried by `root`) that bring its end to `goal`, bent the way it was."""
    a1, b1, c1 = ap(root, a), ap(root, b), ap(root, c)
    upper, lower, way = np.linalg.norm(b1 - a1), np.linalg.norm(c1 - b1), goal - a1
    far = min(np.linalg.norm(way), (upper + lower) * .9999)
    way = way / np.linalg.norm(way)
    out = (b1 - a1) - ((b1 - a1) @ way) * way
    out = out / np.linalg.norm(out) if np.linalg.norm(out) > 1e-6 else np.array([0, 0, 1.])
    x = (upper ** 2 - lower ** 2 + far ** 2) / (2 * far)
    bend = a1 + way * x + out * np.sqrt(max(0, upper ** 2 - x ** 2))
    first = turn(a1, b1 - a1, bend - a1) @ root
    return first, turn(ap(first, b), ap(first, c) - ap(first, b), a1 + way * far - ap(first, b)) @ first


def onto(from_parents, moves, places, parents, rest):
    """Each bone's move on the lobby's skeleton."""
    out, took = [], []
    for i, up in enumerate(parents):
        here = [k for k in range(len(places)) if np.linalg.norm(places[k] - rest[i][3, :3]) < .05]
        same = [k for k in here if up >= 0 and from_parents[k] == took[up]]
        k = i if i in here else (same or [k for k in here if k not in took] or [-1])[0]
        took.append(k)
        out.append(moves[k] if k >= 0 else out[up])
    return np.array(out)


def onto_other_body(from_parents, moves, places, spots, parents, rest, to_spots, sit):
    named, mine = joints(from_parents, places, spots), joints(parents, rest[:, 3, :3], to_spots)
    x, source, out, at = rest[:, 3, :3], [], [], []
    part = {i: k for k, i in mine.items()}
    size = x[:, 1].max() / places[:, 1].max()
    for i, up in enumerate(parents):
        source.append(named[part[i]] if i in part else source[up])
        u, _, v = np.linalg.svd(moves[source[i]][:3, :3])
        m = np.eye(4)
        m[:3, :3] = u @ v
        at.append(ap(moves[named["hips"]], places[named["hips"]]) * size if up < 0 else at[up] + out[up][:3, :3] @ (x[i] - x[up]))
        m[:3, 3] = at[i] - m[:3, :3] @ x[i]
        out.append(m)
    out = np.array(out)
    then = {k: ap(moves[i], places[i]) for k, i in named.items()}
    now = {k: ap(out[i], x[i]) for k, i in mine.items()}
    way = lambda p, a, b: np.linalg.norm(p[a] - p[b])
    arm = lambda p, s: way(p, "shoulder_" + s, "elbow_" + s) + way(p, "elbow_" + s, "wrist_" + s)
    middle = lambda p, k: (p[k + "_L"] + p[k + "_R"]) / 2
    if sit:  # as far from the chest as his arms are long, the hands as close to each other as they were
        far, apart, down, flat = arm(now, "L") / arm(then, "L"), 1, 0, 0
    else:    # crossed arms on a narrower chest: less crossed, or the hands (as long as before) stick out behind the arms
        far, apart, down, flat = CROSSED
    goals = lambda: {s: middle(now, "shoulder") + (middle(then, "wrist") - middle(then, "shoulder")) * far + (then["wrist_" + s] - middle(then, "wrist")) * apart - (0, down, 0) for s in "LR"}
    while any(np.linalg.norm(goals()[s] - now["shoulder_" + s]) > .97 * arm(now, s) for s in "LR"):
        far *= .99
    fix = {}
    for s, goal in goals().items():
        fix[mine["shoulder_" + s]], fix[mine["elbow_" + s]] = limb(np.eye(4), now["shoulder_" + s], now["elbow_" + s], now["wrist_" + s], goal)
        ahead = np.cross((now["shoulder_L"] - now["shoulder_R"]) * (1, 0, 1), (0, 1, 0))
        fix[mine["wrist_" + s]] = shift(goal - now["wrist_" + s]) @ about(now["wrist_" + s], ahead, flat if s == "L" else -flat)
    who = followers(parents, fix)
    return np.array([(fix[w] if w >= 0 else np.eye(4)) @ m for w, m in zip(who, out)])


def feet_together(moves, parents, rest, skin, named):
    """A wide stance made narrow, for a beam hardly wider than a shoe. The hips rise so that the legs stay as straight as they were."""
    x = rest[:, 3, :3]
    at = {k + s: ap(moves[named[k + s]], x[named[k + s]]) for k in ("leg", "knee", "ankle") for s in ("_L", "_R")}
    who = followers(parents, {named["ankle_L"]: 0, named["ankle_R"]: 0})
    world = np.array([r @ m.T for r, m in zip(rest, moves)])
    shoe = {named["ankle_L"]: [], named["ankle_R"]: []}
    for corner in skin:
        foot = {who[int(c[0])] for c in corner}
        if len(foot) == 1 and -1 not in foot:
            shoe[foot.pop()].append(sum(np.array(c[1:]) @ world[int(c[0])][:, :3] for c in corner)[0])
    gap = min(shoe[named["ankle_L"]]) - max(shoe[named["ankle_R"]]) - SHOES_APART
    if gap <= 0:
        return moves
    goal = {s: at["ankle" + s] - (sign * gap / 2, 0, 0) for s, sign in (("_L", 1), ("_R", -1))}
    down = 0
    for s in goal:
        way, now = goal[s] - at["leg" + s], np.linalg.norm(at["ankle" + s] - at["leg" + s])
        down += (np.sqrt(now ** 2 - way[0] ** 2 - way[2] ** 2) + way[1]) / 2
    fix = {}
    for s in goal:
        to = goal[s] - (0, down, 0)
        fix[named["leg" + s]], fix[named["knee" + s]] = limb(np.eye(4), at["leg" + s], at["knee" + s], at["ankle" + s], to)
        fix[named["ankle" + s]] = shift(to - at["ankle" + s])
    who = followers(parents, fix)
    return np.array([(fix[w] if w >= 0 else np.eye(4)) @ m for w, m in zip(who, moves)])


def frame(way, front):
    """Columns: down a limb, to where its joint points, and across."""
    d = way / np.linalg.norm(way)
    f = np.asarray(front, float) - (np.asarray(front, float) @ d) * d
    f /= np.linalg.norm(f)
    return np.array([d, f, np.cross(d, f)]).T


def on_pillar(moves, parents, rest, named, place, sit):
    """The body moved over the pillar and both legs set anew, from their rest places."""
    x = rest[:, 3, :3]
    at = {k: ap(moves[i], x[i]) for k, i in named.items()}
    looks = np.degrees(np.arctan2(at["leg_R"][2] - at["leg_L"][2], at["leg_L"][0] - at["leg_R"][0]))
    face = about((0, 0, 0), (0, 1, 0), looks)
    hips = ap(face, (place["hips"][0], 0, place["hips"][1])) - at["hips"]
    shift_hips = np.array([hips[0], 9 - min(at["leg_L"][1], at["leg_R"][1]), hips[2]])
    limbs, room = [], []
    for s, (ax, ay, az, turned, dip, front) in zip("LR", place["legs"]):
        a, b, c = (x[named[k + "_" + s]] for k in ("leg", "knee", "ankle"))
        goal, front, turned = ap(face, (ax, c[1] if ay is None else ay, az)), ap(face, front), turned + looks
        limbs.append((s, a, b, c, goal, turned, dip, front))
        flat = (at["leg_" + s] + shift_hips - goal) * (1, 0, 1)
        room.append(goal[1] + np.sqrt((.992 * (np.linalg.norm(b - a) + np.linalg.norm(c - b))) ** 2 - flat @ flat) - at["leg_" + s][1])
    if not sit:
        shift_hips[1] = min(room)  # the straighter leg carries the weight
    whole = {named["hips"]: shift(shift_hips)}
    for s, a, b, c, goal, turned, dip, front in limbs:
        a1, upper, lower = at["leg_" + s] + shift_hips, np.linalg.norm(b - a), np.linalg.norm(c - b)
        way = goal - a1
        far = min(np.linalg.norm(way), (upper + lower) * .9999)
        way /= np.linalg.norm(way)
        out = np.asarray(front, float) - (np.asarray(front, float) @ way) * way
        out /= np.linalg.norm(out)
        along = (upper ** 2 - lower ** 2 + far ** 2) / (2 * far)
        b1 = a1 + way * along + out * np.sqrt(max(0, upper ** 2 - along ** 2))
        c1 = a1 + way * far
        knee = out if far < .97 * (upper + lower) else np.array([np.sin(np.radians(turned)), 0, np.cos(np.radians(turned))])
        for part, here, there, old, new in (("leg_", a, a1, b - a, b1 - a1), ("knee_", b, b1, c - b, c1 - b1)):
            m = np.eye(4)
            m[:3, :3] = frame(new, knee) @ frame(old, (0, 0, 1)).T
            whole[named[part + s]] = shift(there) @ m @ shift(-here)
        whole[named["ankle_" + s]] = shift(c1) @ about((0, 0, 0), (0, 1, 0), turned) @ about((0, 0, 0), (1, 0, 0), dip) @ shift(-c)
    fix = {i: m if i == named["hips"] else m @ np.linalg.inv(moves[i]) for i, m in whole.items()}
    return np.array([fix[w] @ m for w, m in zip(followers(parents, fix), moves)])


def lean(moves, parents, rest, named, how):
    """The back leant forward, the head up again, and both arms set anew: the forearms come to rest on the legs."""
    x = rest[:, 3, :3]
    at = {k: ap(moves[i], x[i]) for k, i in named.items()}
    side = np.array([1, 0, 0])
    low = about(at["spine"], side, how["back"] / 2)
    high = about(ap(low, at["chest"]), side, how["back"] / 2) @ low
    fix = {named["spine"]: low, named["chest"]: high, named["head"]: about(ap(high, at["head"]), side, how["head"]) @ about(ap(high, at["head"]), (0, 1, 0), how["turn"]) @ high}
    moves = np.array([(fix[w] if w >= 0 else np.eye(4)) @ m for w, m in zip(followers(parents, fix), moves)])
    fix = {}
    for s, sign, (place, elbow, hand, back) in (("L", 1, how["arms"][0]), ("R", -1, how["arms"][1])):
        a, b, c = (x[named[k + s]] for k in ("shoulder_", "elbow_", "wrist_"))
        a1, goal = ap(moves[named["shoulder_" + s]], a), ap(moves[named["knee_" + s]], x[named["knee_" + s]]) + place
        upper, lower, way = np.linalg.norm(b - a), np.linalg.norm(c - b), goal - a1
        far = min(np.linalg.norm(way), (upper + lower) * .999)
        way /= np.linalg.norm(way)
        out = np.asarray(elbow, float) - (np.asarray(elbow, float) @ way) * way
        out /= np.linalg.norm(out)
        along = (upper ** 2 - lower ** 2 + far ** 2) / (2 * far)
        b1, c1 = a1 + way * along + out * np.sqrt(max(0, upper ** 2 - along ** 2)), a1 + way * far
        straight = np.array([sign, 0, 0.])
        for part, here, there, new, points, old in (("shoulder_", a, a1, b1 - a1, out, (0, 0, -1)), ("elbow_", b, b1, c1 - b1, out, (0, 0, -1)), ("wrist_", c, c1, np.asarray(hand, float), back, (0, 1, 0))):
            m = np.eye(4)
            m[:3, :3] = frame(new, points) @ frame(straight, old).T
            i = named[part + s]
            fix[i] = shift(there) @ m @ shift(-here) @ np.linalg.inv(moves[i])
    return np.array([(fix[w] if w >= 0 else np.eye(4)) @ m for w, m in zip(followers(parents, fix), moves)])


def followers(parents, movers):
    who = []
    for i, up in enumerate(parents):
        who.append(i if i in movers else who[up] if up >= 0 else -1)
    return who


def quaternion(r):
    """x, y, z, w of a rotation given as the rows a row vector is multiplied with."""
    r = r.T
    w = np.array([1 + r[0, 0] - r[1, 1] - r[2, 2], 1 - r[0, 0] + r[1, 1] - r[2, 2], 1 - r[0, 0] - r[1, 1] + r[2, 2], 1 + np.trace(r)])
    k = int(np.argmax(w))
    q = {0: (w[0], r[0, 1] + r[1, 0], r[0, 2] + r[2, 0], r[2, 1] - r[1, 2]), 1: (r[0, 1] + r[1, 0], w[1], r[1, 2] + r[2, 1], r[0, 2] - r[2, 0]),
         2: (r[0, 2] + r[2, 0], r[1, 2] + r[2, 1], w[2], r[1, 0] - r[0, 1]), 3: (r[2, 1] - r[1, 2], r[0, 2] - r[2, 0], r[1, 0] - r[0, 1], w[3])}[k]
    return np.array(q) / np.linalg.norm(q)


def by_hand(src, name, parents, named, lies):
    """A resting pose made by hand in Blender on top of the built one: of every bone its movement there, or None."""
    path = src / "body" / f"{name}.json"
    if not path.exists():
        return None
    bones = json.loads(path.read_text(encoding="utf-8"))["bones"]
    called = {i: k for k, i in named.items()}
    out = []
    for i in range(len(parents)):
        i = lies.get(i, i)  # a hem goes with what it lies on
        while called.get(i, f"bone_{i:03d}") not in bones:  # a bone without skin was not exported
            i = parents[i]
        x, y, z, w, tx, ty, tz = bones[called.get(i, f"bone_{i:03d}")]
        q, m = np.array([x, z, -y, w]) / np.linalg.norm([x, y, z, w]), np.eye(4)
        v, s = q[:3], q[3]
        m[:3, :3] = (s * s - v @ v) * np.eye(3) + 2 * np.outer(v, v) + 2 * s * np.array([[0, -v[2], v[1]], [v[2], 0, -v[0]], [-v[1], v[0], 0]])
        m[:3, 3] = 100 * tx, 100 * tz, -100 * ty
        out.append(m)
    return np.array(out)


def build(src, name):
    which, made_on, model, left, right, sit, by_part = POSES[name]
    parents, rest, skin = rig(src / "rigs" / f"{model}.txt")
    games = which.startswith("game_")
    if games:
        moves, camera = stance(src / "poses" / f"{which}.txt", rest), 0
    else:
        from_parents, moves, places, camera = pose(src / "poses" / f"{which}.json")
    spots = RIKU if model == "P_EH000" else SORA
    if by_part:
        moves = onto_other_body(from_parents, moves, places, RIKU if made_on == "H_EX710" else SORA, parents, rest, spots, sit)
    elif not games:
        moves = onto(from_parents, moves, places, parents, rest)
    named = joints(parents, rest[:, 3, :3], spots)
    if games:
        l, r = (ap(moves[named["leg_" + s]], rest[named["leg_" + s]][3, :3]) for s in "LR")
        camera = np.degrees(np.arctan2(r[2] - l[2], l[0] - r[0])) - FACES[name]
    moves = np.array([about((0, 0, 0), (0, 1, 0), -camera) @ m for m in moves])
    if games:
        moves = plain(moves, parents, rest, skin, named)
    if name in PLACED:
        moves = on_pillar(moves, parents, rest, named, PLACED[name], sit)
    elif not sit:
        moves = feet_together(moves, parents, rest, skin, named)
    if name in LEANT:
        moves = lean(moves, parents, rest, named, LEANT[name])
    lies = {i: named[on] for i, _, _, _, on in CLOTH[model] if on}
    for i, on in lies.items():
        moves[i] = moves[on]
    at = {k: ap(moves[i], rest[i][3, :3]) for k, i in named.items()}
    world = np.array([r @ m.T for r, m in zip(rest, moves)])
    body = np.array([sum(np.array(c[1:]) @ world[int(c[0])][:, :3] for c in corner) for corner in skin])
    if sit:
        x, _, z = at["hips"]
        floor = min(at["leg_L"][1], at["leg_R"][1]) - 9
    else:
        floor = body[:, 1].min()
        feet = body[body[:, 1] < floor + 12]
        x, z = (feet[:, 0].min() + feet[:, 0].max()) / 2, (feet[:, 2].min() + feet[:, 2].max()) / 2
    if name in PLACED:
        x = z = 0
    world[:, 3, :3] -= (x, floor, z)
    at = {k: p - (x, floor, z) for k, p in at.items()}
    lead = {named[k]: k_at for k_at, k in enumerate(PARTS)}
    who = [lead[i] for i in followers(parents, lead)]
    cloth = []
    for i, hangs, out, lift, _ in sorted(CLOTH[model], key=lambda c: c[0]):
        x0 = rest[i][3, :3]
        if hangs is None:  # a strand of hair: half way to the middle of the head
            hangs = (x0 + rest[named["head"]][3, :3] + (0, 11, 1)) / 2
        elif i in lies:    # (inwards, up): a hem hangs from above
            hangs = x0 * (hangs[0], 1, hangs[2]) + (0, hangs[1], 0)
        if i in lies:
            who[i] = lead[lies[i]]
            if sit:  # held down by the body: only the edge lifts
                lift = SITTING_LIFT
        n = moves[i][:3, :3] @ out
        cloth.append((i, ap(moves[i], hangs) - (x, floor, z), n / (np.linalg.norm(n) or 1), lift))
    more = by_hand(src, name, parents, named, lies)
    if more is not None:
        world = np.array([w @ m.T for w, m in zip(world, more)])
        cloth = [(i, ap(more[i], h), more[i][:3, :3] @ n, lift) for i, h, n, lift in cloth]
    size = np.linalg.svd(world[:, :3, :3], compute_uv=False)
    assert np.ptp(size, axis=1).max() < .01, f"{name}: a bone is stretched"
    size = size.mean(1)
    return dict(name=name, sit=sit, world=world, size=size, who=who, joints=[named[k] for k in PARTS], hold=(left, right), cloth=cloth, tall=body[:, 1].max() - floor)


KEY_RATE = 10  # kLobbyKeyRate


def moves(src, name):
    """The animation as tracks of keys: (of each joint its track or 255, [key][track] -> 7 numbers), or None."""
    path = src / "moves" / f"{name}.json"
    if not path.exists():
        return None
    d = json.loads(path.read_text(encoding="utf-8"))
    count = round(d["frames"] / d["fps"] * KEY_RATE)  # a round takes a whole number of keys
    assert count <= 160, f"{name}: {d['frames']} frames"
    at = np.arange(count) * d["frames"] / count
    low, part = at.astype(int), (at % 1)[:, None]
    tracks, of = [], []
    for joint in PARTS:
        a = np.array(d["joints"][joint], float)
        assert abs(a[0] - a[-1]).max() < 2e-3, f"{name}, {joint}: the end is not the start"
        for i in range(1, len(a)):  # the same turn has two signs
            if a[i, :4] @ a[i - 1, :4] < 0:
                a[i, :4] *= -1
        a = (a[low] * (1 - part) + a[low + 1] * part)[:, [0, 2, 1, 3, 4, 6, 5]] * [1, 1, -1, 1, 100, 100, -100]
        if a[0, 3] < 0:
            a[:, :4] *= -1
        if abs(a - [0, 0, 0, 1, 0, 0, 0]).max() < 1e-3:
            of.append(255)
            continue
        same = next((i for i, t in enumerate(tracks) if abs(a - t).max() < 1e-3), len(tracks))
        if same == len(tracks):
            tracks.append(a)
        of.append(same)
    keys = np.round(np.stack(tracks, 1) * ([32767] * 4 + [128] * 3)).astype(int)
    assert abs(keys).max() < 32768, name
    return of, keys


def text(p, moving):
    n = p["name"]
    out = [f"const std::int16_t k{n}Bones[][8] = {{"]
    line = " "
    for w, s in zip(p["world"], p["size"]):
        q = quaternion(w[:3, :3] / s)
        v = [*np.round(q * 32767).astype(int), *np.round(w[3, :3] * 128).astype(int), round(s * 16384)]
        assert max(map(abs, v)) < 32768, n
        item = "{" + ",".join(map(str, v)) + "},"
        if len(line) + len(item) > 170:
            out.append(line)
            line = " "
        line += item
    out += [line, "};"]
    if moving:
        of, keys = moving
        out.append(f"const std::int16_t k{n}Keys[][7] = {{")
        out += [" " + ",".join("{" + ",".join(map(str, t)) + "}" for t in key) + "," for key in keys]
        out += ["};", f"constexpr LobbyMoves k{n}Moves = {{k{n}Keys, {{{', '.join(map(str, of))}}}, {keys.shape[1]}, {keys.shape[0]}}};"]
    if p["cloth"]:
        out.append(f"constexpr LobbyCloth k{n}Cloth[] = {{" + ", ".join("{%d, {%d, %d, %d}, {%d, %d, %d}, %d}" % (i, *np.round(h * 128), *np.round(o * 128), lift) for i, h, o, lift in p["cloth"]) + "};")
    hold = ["kHold" + {None: "Nothing", W: "Place", H: "Head", P: "Hips"}[h] for h in p["hold"]]
    out += [f"const std::uint8_t k{n}Leads[] = {{" + ",".join(map(str, p["who"])) + "};",
            f"constexpr LobbyPose k{n} = {{k{n}Bones, k{n}Leads, {{{', '.join(map(str, p['joints']))}}}, {len(p['world'])}, {hold[0]}, {hold[1]}, {str(p['sit']).lower()}, {f'&k{n}Moves' if moving else 'nullptr'}, {f'k{n}Cloth' if p['cloth'] else 'nullptr'}, {len(p['cloth'])}}};", ""]
    return out


def main():
    src = pathlib.Path(sys.argv[1])
    out = pathlib.Path(sys.argv[2]) if len(sys.argv) > 2 else pathlib.Path(__file__).resolve().parents[1] / "src/dll/lobby_poses.inc"
    lines = ["// Generated by tools/make_lobby_poses.py: the lobby characters' poses. Do not edit.",
             "// Of a bone: its turn (x y z w, 32767 = 1), its place (128 = 1), its size (16384 = 1), all to the floor under the character.",
             "// Leads: the joint (LobbyJoint) every bone goes with. Then the bone of each joint.",
             "// Keys: an animation (LobbyMoves), one line a key; turn 32767 = 1, shift 128 = 1. Cloth: what the wind takes (LobbyCloth).", ""]
    for name in POSES:
        p = build(src, name)
        moving = moves(src, name)
        lines += text(p, moving)
        print(f"{name}: {len(p['world'])} bones, reaches {p['tall']:.0f}" + (f", {moving[1].shape[0] / KEY_RATE} s in {moving[1].shape[1]} tracks" if moving else ""))
    out.write_text("\n".join(lines), encoding="ascii", newline="\r\n")
    print(out, out.stat().st_size)


if __name__ == "__main__":
    main()
