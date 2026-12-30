"""A BAR file (a motion set) without the bytes no entry reaches.

The game loads a motion set whole into its file heap, so bytes no entry points at still take room there. Building a set
by appending changed rows leaves the old ones behind (dual-wield Roxas's P_CX500.mset comes to 4.48 MB that way, about
2.07 MB of it unreached, and then a copy of him has no room left for its Drive Form body).

compact() keeps what the game reads exactly as it was:
- the header and the entry table (only the offsets change);
- every stretch of bytes some entry covers, as one block when entries overlap: overlapping data is never copied twice
  (laying a set's blobs out one by one gives a file the game cannot use). An entry that
  is itself a BAR covers whatever its own table reaches, even past its size field;
- each block's alignment (its offset mod 16), and the file's 16-byte end padding when it had one;
- size-0 entries (they only point at another entry's data) at the same place in the same block.
A size-0 entry that points at no entry's data is refused: its extent is unknown, so nothing could be dropped safely.
With inner=True an entry whose block is its own (no other entry shares those bytes) and whose data is itself a BAR (a
motion's animation and triggers) is compacted the same way, one level down.
"""
import struct

MAGIC = b"BAR\x01"
ROW = 16
ROW_FMT = "<HH4sII"


def _rows(blob):
    if blob[:4] != MAGIC:
        raise ValueError("not a BAR")
    n = struct.unpack_from("<I", blob, 4)[0]
    if ROW * (1 + n) > len(blob):
        raise ValueError("the entry table runs past the end")
    return [list(struct.unpack_from(ROW_FMT, blob, ROW * (1 + i))) for i in range(n)]


def _reach(blob, start, end):
    """Where an entry's bytes end: its size, or further when it is a BAR whose own entries reach past it."""
    if blob[start:start + 4] != MAGIC or start + 8 > len(blob):
        return end
    n = struct.unpack_from("<I", blob, start + 4)[0]
    far = start + ROW * (1 + n)
    if far > len(blob):
        return end
    for k in range(n):
        _, _, _, off, size = struct.unpack_from(ROW_FMT, blob, start + ROW * (1 + k))
        far = max(far, start + off + size)
    return max(end, min(far, len(blob)))


def compact(blob: bytes, inner: bool = True) -> bytes:
    rows = _rows(blob)
    table_end = ROW * (1 + len(rows))
    sized = sorted((r[3], _reach(blob, r[3], r[3] + r[4]), i) for i, r in enumerate(rows) if r[4])
    for start, end, i in sized:
        if start < table_end or end > len(blob):
            raise ValueError(f"entry {i} lies outside the data ({start}..{end})")
    blocks = []  # [start, end, [sized entry indices]]
    for start, end, i in sized:
        if blocks and start < blocks[-1][1]:
            blocks[-1][1] = max(blocks[-1][1], end)
            blocks[-1][2].append(i)
        else:
            blocks.append([start, end, [i]])

    def block_of(offset):
        for k, (start, end, _) in enumerate(blocks):
            if start <= offset < end:
                return k
        return None

    pointers = {}  # block -> offsets of the size-0 entries into it
    for i, r in enumerate(rows):
        if r[4]:
            continue
        k = block_of(r[3])
        if k is None:
            raise ValueError(f"size-0 entry {i} ({r[2]!r}) points at {r[3]}, no entry's data: its extent is unknown")
        pointers.setdefault(k, set()).add(r[3])

    data = []
    for k, (start, end, members) in enumerate(blocks):
        part = blob[start:end]
        alone = len(members) == 1 and rows[members[0]][3] == start and rows[members[0]][3] + rows[members[0]][4] == end
        # (end is the entry's reach: an inner table that reaches past its size keeps the entry as it is)
        if inner and alone and part[:4] == MAGIC and pointers.get(k, {start}) == {start}:
            try:
                part = compact(part, inner=False)
            except ValueError:
                pass  # an inner BAR it cannot read safely stays as it is
        data.append(part)

    out = bytearray(blob[:table_end])
    placed = []
    for (start, _, _), part in zip(blocks, data):
        out += bytes((start % 16 - len(out) % 16) % 16)
        placed.append(len(out))
        out += part
    if len(blob) % 16 == 0:
        out += bytes((16 - len(out) % 16) % 16)

    for i, r in enumerate(rows):
        k = block_of(r[3])
        new_off = placed[k] + (r[3] - blocks[k][0])
        size = r[4]
        if size and len(blocks[k][2]) == 1 and len(data[k]) != blocks[k][1] - blocks[k][0]:
            size = len(data[k])  # its inner BAR was compacted
        struct.pack_into(ROW_FMT, out, ROW * (1 + i), r[0], r[1], r[2], new_off, size)
    return bytes(out)
