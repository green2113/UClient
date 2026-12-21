#!/usr/bin/env python3
"""Use a DevRelease HEADLESS_CLIENT build. Pass --map FILE to run hybrid on a real map."""

import argparse
import shutil
from pathlib import Path
from tempfile import TemporaryDirectory

from generate_gores_test_maps import climb, double_gap, encode_map, terrain
from integration_test import TestEnvironment, TestRunner


def run(runner, map_file, delay_after):
    with TemporaryDirectory(dir=runner.test_dir) as tmp:
        env = TestEnvironment(runner, "gores", tmp, 150)
        root = Path(tmp)
        (root / "maps").mkdir()
        client = env.client(["cl_show_welcome 0", "snd_enable 0"])
        try:
            client.wait_for_startup()
            for mode in (1, 2, 3):
                client.command(f"uc_gores_ai {mode}")
                client.wait_for_log_prefix("gores_ai: Join the game")
            client.command("uc_gores_ai 4")
            client.wait_for_log_prefix("gores_ai: Use 0 to stop")
            if map_file:
                shutil.copyfile(map_file, root / "maps/course.map")
                client.command(f"uc_gores_test_hybrid maps/course.map {delay_after}")
                while True:
                    event = client.wait_for_log(lambda e: e.line.startswith(("gores_test: ", "gores_ai: ")), "hybrid run", 120)
                    print(event.line, flush=True)
                    if event.line.startswith("gores_test: "):
                        if not event.line.startswith("gores_test: Simulated finish"):
                            raise AssertionError(event.line)
                        return
            for name, layout, count, expected in (
                ("gores_right", terrain(), 3, "Simulated finish"),
                ("gores_left", terrain(reverse=True), 3, "Simulated finish"),
                ("gores_double", double_gap(), 3, "Simulated finish"),
                ("gores_climb", climb(), 3, "Simulated finish"),
                ("gores_blocked", terrain(blocked=True), 1, "No safe route"),
            ):
                path = f"maps/{name}.map"
                (root / path).write_bytes(encode_map(*layout))
                for command in ("uc_gores_test", "uc_gores_test_plan", "uc_gores_test_hybrid"):
                    for _ in range(count):
                        client.command(f"{command} {path}")
                        result = client.wait_for_log(lambda e: e.line.startswith("gores_test: "), "simulation", 6)
                        print(name, command, result.line, flush=True)
                        if not result.line.startswith("gores_test: " + expected):
                            raise AssertionError(result.line)
                        if command != "uc_gores_test" and expected == "Simulated finish" and "wait 0 ticks" in result.line:
                            raise AssertionError("Expected a planning phase before playback")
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
    parser.add_argument("--delay-after", type=int, default=0, help="Delay one input change after this movement tick")
    args = parser.parse_args()
    if args.delay_after < 0 or (args.delay_after and not args.map):
        parser.error("--delay-after requires --map and a nonnegative tick")
    client = args.client.resolve()
    runner = TestRunner(client, client.parent / "DDNet-Server", None, Path(__file__).resolve().parents[1],
                        client.parent, False, False, False, 1)
    run(runner, args.map, args.delay_after)


if __name__ == "__main__":
    main()
