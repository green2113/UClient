#!/usr/bin/env python3
"""Use a DevRelease HEADLESS_CLIENT build. Pass --map FILE to run hybrid on a real map."""

import argparse
import re
import shutil
from pathlib import Path
from tempfile import TemporaryDirectory

from generate_gores_test_maps import CEILING, FLOOR, WIDTH, climb, double_gap, encode_map, freeze_pass, terrain
from integration_test import TestEnvironment, TestRunner


def one_way(reverse):
    game, front = terrain(reverse=reverse)
    front = front or bytearray(len(game))
    flags = bytearray(len(game))
    for y in range(CEILING + 1, FLOOR):
        i = y * WIDTH + WIDTH // 2
        front[i], flags[i] = 60, 11  # CandyWorld: TILE_STOP, ROTATION_270 blocks right.
    return game, front, flags


def race_cost(line):
    ticks, distance = re.search(r"race (\d+) ticks, ([\d.]+) units", line).groups()
    return int(ticks), float(distance)


def run(runner, map_file, delay_after, cache_spawn, speedrun):
    with TemporaryDirectory(dir=runner.test_dir) as tmp:
        env = TestEnvironment(runner, "gores", tmp, 150)
        root = Path(tmp)
        (root / "maps").mkdir()
        client = env.client(["cl_show_welcome 0", "snd_enable 0"])
        try:
            client.wait_for_startup()
            for mode in (1, 2, 3, 4):
                client.command(f"uc_gores_ai {mode}")
                client.wait_for_log_prefix("gores_ai: Join the game")
            client.command("uc_gores_ai 5")
            client.wait_for_log_prefix("gores_ai: Use 0 to stop")
            client.command("uc_gores_replan")
            client.wait_for_log_prefix("gores_ai: Join the game")
            if map_file:
                shutil.copyfile(map_file, root / "maps/course.map")

                def simulate(command, expected_log=""):
                    client.command(command)
                    matched = not expected_log
                    while True:
                        event = client.wait_for_log(lambda e: e.line.startswith(("gores_test: ", "gores_ai: ")), "map run", 120)
                        print(event.line, flush=True)
                        if event.line.startswith("gores_test: "):
                            if not event.line.startswith("gores_test: Simulated finish"):
                                raise AssertionError(event.line)
                            if not matched:
                                raise AssertionError(f"Missing {expected_log} for {command}")
                            return
                        matched = matched or event.line.startswith(expected_log)

                def hybrid(delay=0, spawn=0, replan=0):
                    return f"uc_gores_test_hybrid maps/course.map {delay} {spawn} {replan} {int(speedrun)}"

                simulate(hybrid(delay_after))
                if cache_spawn is not None:
                    client.exit()
                    client.wait_for_exit()
                    client = env.client(["cl_show_welcome 0", "snd_enable 0"])
                    client.wait_for_startup()
                    simulate(hybrid() if speedrun else "uc_gores_test_plan maps/course.map", "gores_ai: Loaded plan: 0 new inputs")
                    simulate(hybrid(spawn=cache_spawn), "gores_ai: Loaded plan:")
                    simulate(hybrid(spawn=cache_spawn), "gores_ai: Loaded plan: 0 new inputs")
                    simulate(hybrid(replan=1), "gores_ai: Saved plan")
                return
            for name, layout, count, expected in (
                ("gores_right", terrain(), 3, "Simulated finish"),
                ("gores_left", terrain(reverse=True), 3, "Simulated finish"),
                ("gores_double", double_gap(), 3, "Simulated finish"),
                ("gores_climb", climb(), 3, "Simulated finish"),
                ("gores_blocked", terrain(blocked=True), 1, "No safe route"),
                ("gores_freeze_pass", freeze_pass(), 3, "Simulated finish"),
                ("gores_one_way_blocked", one_way(False), 1, "No safe route"),
                ("gores_one_way_allowed", one_way(True), 1, "Simulated finish"),
            ):
                path = f"maps/{name}.map"
                (root / path).write_bytes(encode_map(*layout))
                for command in ("uc_gores_test", "uc_gores_test_plan", "uc_gores_test_hybrid"):
                    for attempt in range(count):
                        client.command(f"{command} {path}")
                        if expected == "Simulated finish" and command != "uc_gores_test":
                            cold = command == "uc_gores_test_plan" and attempt == 0
                            client.wait_for_log_prefix("gores_ai: Saved plan" if cold else "gores_ai: Loaded plan: 0 new inputs")
                        result = client.wait_for_log(lambda e: e.line.startswith("gores_test: "), "simulation", 6)
                        print(name, command, result.line, flush=True)
                        if not result.line.startswith("gores_test: " + expected):
                            raise AssertionError(result.line)
                        if command != "uc_gores_test" and expected == "Simulated finish" and "wait 0 ticks" in result.line:
                            raise AssertionError("Expected a planning phase before playback")
                baseline = race_cost(result.line) if expected == "Simulated finish" else None
                if name == "gores_right":
                    cache, = (root / "uclient/gores").glob("v1_*.plan")
                    original = cache.read_bytes()
                    for mode, impulse in ((2, 16), (3, -20), (3, 96)):
                        client.command(f"uc_gores_test_push {mode} {impulse} {path}")
                        client.wait_for_log_prefix("gores_ai: Simulated push during planning")
                        client.wait_for_log_prefix("gores_ai: Saved plan", timeout=6)
                        client.wait_for_log_prefix("gores_ai: Moved while planning; joining completed plan")
                        result = client.wait_for_log(lambda e: e.line.startswith("gores_test: "), "push recovery", 6)
                        print(name, "push", mode, impulse, result.line, flush=True)
                        if not result.line.startswith("gores_test: Simulated finish"):
                            raise AssertionError(result.line)
                        if cache.read_bytes() != original or list(cache.parent.glob("*.plan")) != [cache]:
                            raise AssertionError("A push changed the spawn cache")
                    cache.write_bytes(b"truncated")
                    client.command(f"uc_gores_test_hybrid {path}")
                    client.wait_for_log_prefix("gores_ai: Invalid plan cache")
                    client.wait_for_log_prefix("gores_ai: Saved plan")
                    client.wait_for_log_prefix("gores_test: Simulated finish")
                    # A valid pre-acceleration speedrun cache must not bypass the new search.
                    cache.with_name("s1_" + cache.name[3:]).write_bytes(original)
                for attempt in range(2 if baseline else 1):
                    client.command(f"uc_gores_test_hybrid {path} 0 0 0 1")
                    if baseline:
                        client.wait_for_log_prefix("gores_ai: Loaded plan: 0 new inputs" if attempt else "gores_ai: Speedrun selected:")
                    result = client.wait_for_log(lambda e: e.line.startswith("gores_test: "), "speedrun", 6)
                    print(name, "speedrun", result.line, flush=True)
                    if not result.line.startswith("gores_test: " + expected):
                        raise AssertionError(result.line)
                    if baseline and race_cost(result.line) > baseline:
                        raise AssertionError(f"Speedrun worse than {baseline}: {result.line}")
                if name in ("gores_right", "gores_left") and race_cost(result.line)[0] >= baseline[0]:
                    raise AssertionError(f"Speedrun did not improve {name}")
                if name == "gores_right":
                    client.command(f"uc_gores_test_push 4 16 {path}")
                    client.wait_for_log_prefix("gores_ai: Speedrun selected:")
                    client.wait_for_log_prefix("gores_ai: Moved while planning; joining completed plan")
                    client.wait_for_log_prefix("gores_test: Simulated finish")
        finally:
            try:
                if client.process.poll() is None and client.fifo:
                    client.exit()
                    client.wait_for_exit()
            finally:
                env.kill_all()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("client", type=Path)
    parser.add_argument("--map", type=Path)
    parser.add_argument("--speedrun", action="store_true", help="Use mode 4 for --map")
    parser.add_argument("--cache-spawn", type=int, help="Test restart, alternate spawn index and forced replanning")
    parser.add_argument("--delay-after", type=int, default=0, help="Delay one input change after this movement tick")
    args = parser.parse_args()
    if args.cache_spawn is not None and (not args.map or args.cache_spawn < 1):
        parser.error("--cache-spawn requires --map and a positive spawn index")
    if args.delay_after < 0 or (args.delay_after and not args.map):
        parser.error("--delay-after requires --map and a nonnegative tick")
    client = args.client.resolve()
    runner = TestRunner(client, client.parent / "DDNet-Server", None, Path(__file__).resolve().parents[1],
                        client.parent, False, False, False, 1)
    run(runner, args.map, args.delay_after, args.cache_spawn, args.speedrun)


if __name__ == "__main__":
    main()
