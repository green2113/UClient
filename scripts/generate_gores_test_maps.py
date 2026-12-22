#!/usr/bin/env python3
"""Generate small DDNet v4 physics maps for local Gores tests."""

import argparse
import struct
import zlib
from pathlib import Path


WIDTH, HEIGHT = 68, 14
CEILING, FLOOR = 2, 11
GAP_START = 12
SOLID, NOHOOK, FREEZE, UNFREEZE = 1, 3, 9, 11
START, FINISH, SPAWN = 33, 34, 191 + 1
GAME_FLAG, FRONT_FLAG = 1, 8


def terrain(*, reverse=False, blocked=False, width=WIDTH):
    game = bytearray(width * HEIGHT)
    front = bytearray(width * HEIGHT) if reverse else None
    hazards = front if reverse else game
    gap_end = width - GAP_START

    for x in range(width):
        # Measure each column from the spawn side.
        column = width - 1 - x if reverse else x
        floor = FLOOR - 1 if reverse and column >= gap_end else FLOOR
        for y in range(HEIGHT):
            i = y * width + x
            if x in (0, width - 1) or y >= floor or (blocked and x in (33, 34)):
                game[i] = NOHOOK
            elif y <= CEILING:
                game[i] = SOLID
            elif column == 4 and y == floor - 1:
                game[i] = SPAWN
            elif column == 7:
                game[i] = START
            elif column == width - 8:
                game[i] = FINISH
            elif GAP_START <= column < gap_end and y == floor - 1:
                hazards[i] = FREEZE
    return game, front


def double_gap():
    game, front = terrain()
    # Two 19-tile gaps separated by a raised landing under a low no-hook roof.
    for x in range(31, 37):
        for y in range(CEILING, 6):
            game[y * WIDTH + x] = NOHOOK
        game[(FLOOR - 1) * WIDTH + x] = NOHOOK
    # The second gap needs more clearance on approach.
    for x in range(40, 51):
        game[(FLOOR - 2) * WIDTH + x] = FREEZE
    return game, front


def freeze_pass():
    game, front = terrain()
    # Walk through a freeze gate, then leave on unfreeze. The ceiling stays low
    # so the tee cannot simply jump over the gate.
    for x in range(GAP_START, WIDTH - GAP_START):
        game[(FLOOR - 1) * WIDTH + x] = 0
    for x in range(28, 31):
        for y in range(CEILING + 1, FLOOR):
            game[y * WIDTH + x] = FREEZE
        game[(FLOOR - 1) * WIDTH + x] = FREEZE
    for y in range(CEILING + 1, FLOOR):
        game[y * WIDTH + 31] = UNFREEZE
    return game, front


def climb():
    game, front = terrain()
    # Climb above two freeze pillars without landing between them.
    for start in (18, 47):
        for y in range(6, FLOOR):
            game[y * WIDTH + start:y * WIDTH + start + 5] = bytes([FREEZE]) * 5
    # Drop through a three-tile passage under the no-hook overhang.
    for y in range(CEILING, 7):
        game[y * WIDTH + 31:y * WIDTH + 36] = bytes([NOHOOK]) * 5
    return game, front


# Each gate is five tiles long. U/D are the high/low gates from gores_climb.
# Lowercase gates leave four tiles, uppercase three, and ^ v = only two.
# F hangs freeze from a hookable roof instead of a solid no-hook overhang.
# Entries give the centre-to-centre spacing and the sequence of gates.
COURSES = (
    # 01-06: alternate between the ceiling and floor.
    (16, "UDUd"),
    (18, "UDUD"),
    (16, "uDUDU"),
    (16, "UDUDU"),
    (15, "UDuDUD"),
    (16, "UDUDUD"),
    # 07-12: steer through windows with freeze above and below.
    (15, "UDoUDU"),
    (15, "UODuDU"),
    (15, "UDUODUD"),
    (15, "UODUDOU"),
    (15, "UDOUODUO"),
    (15, "UDUODUDU"),
    # 13-18: replace forgiving solid overhangs with hanging freeze.
    (15, "UDFUODUD"),
    (15, "UFUDOUFD"),
    (15, "UDUFOUDUO"),
    (15, "UFUDOUFDU"),
    (15, "UDUFOUDUFU"),
    (16, "UFUDOFUDUD"),
    # 19-24: introduce two-tile passages, first high, then in midair.
    (15, "^DUFOUDUDU"),
    (14, "UDU^DOUFUD"),
    (15, "^DUDOUFU^DU"),
    (15, "UFOUDU=UDOF"),
    (15, "^DUFOUDU=DUD"),
    (14, "UDU=DUFU^DUD"),
    # 25-30: chain tight descents and climbs without a landing.
    (14, "^DUDOUvUFOUD"),
    (14, "UFU=DUD^DUvUD"),
    (15, "^DUvUDOUFU=DU"),
    (14, "UD^DU=UFUDUvUD"),
    (14, "^DUvUD=UFUD^DUF"),
    (14, "^DUvUD=UFUD^DUvU"),
)


def numbered_courses():
    for number, (spacing, gates) in enumerate(COURSES, 1):
        width = 38 + spacing * (len(gates) - 1)
        game, _ = terrain(width=width)

        for index, gate in enumerate(gates):
            x = 16 + index * spacing
            opening = 2 if gate in "^v=" else 3 if gate.isupper() else 4
            if gate in "uU^":
                top = CEILING + 1
            elif gate in "dDvF":
                top = FLOOR - 1 - opening
            else:
                top = 5
            for y in range(CEILING, FLOOR - 1):
                if top <= y < top + opening:
                    continue
                if y < top and gate in "dDv":
                    tile = NOHOOK
                elif y == CEILING:
                    continue
                else:
                    tile = FREEZE
                start = y * width + x
                game[start:start + 5] = bytes([tile]) * 5
        yield f"gores_{number:02d}", (game, None)


def ints(*values):
    return struct.pack(f"<{len(values)}i", *values)


def tiles(indices):
    # CTile: index, flags, skip, reserved.
    data = bytearray(4 * len(indices))
    data[::4] = indices
    return data


def tile_layer(width, flags, data, front=-1):
    # CMapItemLayerTilemap v3, including an empty StrToInts name.
    return (ints(0, 2, 0, 3, width, HEIGHT, flags, 255, 255, 255, 255, -1, 0, -1, data)
            + b"\x80" * 8 + b"\x00\x80\x80\x80"
            + ints(-1, -1, front, -1, -1))


def encode_map(game, front, front_flags=None):
    width = len(game) // HEIGHT
    layers = [tile_layer(width, GAME_FLAG, 0)]
    raw = [tiles(game)]
    if front is not None:
        # DDNet stores a blank m_Data alongside the actual m_Front tiles.
        layers.append(tile_layer(width, FRONT_FLAG, 1, front=2))
        raw.extend([bytes(len(raw[0])), tiles(front)])
        if front_flags is not None:
            raw[-1][1::4] = front_flags

    groups = [
        (0, [ints(1)]),  # Map version
        (1, [ints(1, -1, -1, -1, -1)]),  # Info
        (4, [ints(1, 0, 0, 100, 100, 0, len(layers))]),  # Game group
        (5, layers),
    ]
    types = bytearray()
    items = bytearray()
    item_offsets = []
    for kind, entries in groups:
        types.extend(ints(kind, len(item_offsets), len(entries)))
        for index, payload in enumerate(entries):
            item_offsets.append(len(items))
            items.extend(ints((kind << 16) | index, len(payload)))
            items.extend(payload)

    data = bytearray()
    data_offsets = []
    for block in raw:
        data_offsets.append(len(data))
        data.extend(zlib.compress(block))

    tables = types + ints(*item_offsets, *data_offsets, *map(len, raw))
    # Size and swap length exclude the first 16 bytes of the 36-byte header.
    swap_length = 36 - 16 + len(tables) + len(items)
    header = b"DATA" + ints(4, swap_length + len(data), swap_length, len(groups),
                            len(item_offsets), len(raw), len(items), len(data))
    return header + tables + items + data


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output_dir", type=Path)
    output_dir = parser.parse_args().output_dir
    output_dir.mkdir(parents=True, exist_ok=True)
    for name, layout in (
        ("gores_right", terrain()),
        ("gores_left", terrain(reverse=True)),
        ("gores_double", double_gap()),
        ("gores_climb", climb()),
        ("gores_blocked", terrain(blocked=True)),
        ("gores_freeze_pass", freeze_pass()),
        *numbered_courses(),
    ):
        path = output_dir / f"{name}.map"
        content = encode_map(*layout)
        try:
            with path.open("xb") as output:
                output.write(content)
        except FileExistsError:
            print(f"Skipping existing file: {path}")
        else:
            print(path)


if __name__ == "__main__":
    main()
