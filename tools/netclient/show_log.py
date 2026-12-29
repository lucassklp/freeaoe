#!/usr/bin/env python3
"""Shows a freeaoe match log (logs/match-*.jsonl) one readable line per entry.

    show_log.py logs/match-20261228-224813.jsonl     print it
    show_log.py logs                                 the newest log in the folder
    show_log.py --follow --pid 1234 logs/match-...   keep printing new lines until process 1234 exits
    show_log.py --raw ...                            the JSON lines as they are
"""

import argparse
import json
import os
import sys
import time
from pathlib import Path

UNIT_NAMES = {
    70: "house", 109: "town center", 83: "villager", 293: "villager (f)", 125: "monk", 74: "militia",
    12: "barracks", 562: "lumber camp", 68: "mill", 584: "mining camp", 50: "farm", 72: "palisade",
}

COLORS = sys.stdout.isatty() and os.environ.get("NO_COLOR") is None


def color(code, text):
    return f"\033[{code}m{text}\033[0m" if COLORS else text


def unit_type(type_id):
    name = UNIT_NAMES.get(type_id)
    return f"{name} ({type_id})" if name else f"type {type_id}"


def describe_args(cmd, args):
    units = args.get("units")
    who = f"units {units}" if units else ""
    if cmd == "MOVE":
        return f"{who} -> ({args['x']:.1f}, {args['y']:.1f})"
    if cmd in ("ACT_ON", "GARRISON"):
        return f"{who} on unit {args['target']}"
    if cmd == "BUILD":
        return f"{unit_type(args['type'])} at ({args['x']:.0f}, {args['y']:.0f}) by {who}"
    if cmd == "TRAIN":
        return f"{args.get('count', 1)}x {unit_type(args['type'])} at building {args['building']}"
    if cmd == "RESEARCH":
        return f"tech {args['tech']} at building {args['building']}"
    if cmd == "STANCE":
        return f"{who} stance {args['stance']}"
    if cmd == "UNGARRISON":
        return f"building {args['building']} {who}".strip()
    return who


def who(entry):
    name = entry.get("name", "?")
    return f"P{entry.get('player', '?')} {name} ({entry.get('client', '?')}, team {entry.get('team', '?')})"


def format_entry(entry):
    ts = entry.get("ts", "")
    clock = ts[11:23] if len(ts) >= 23 else ts
    head = color("90", f"{clock} t{entry.get('tick', 0):<5}")
    event = entry.get("event", "?")

    if event == "command":
        ok = entry.get("result") == "ok"
        text = f"{who(entry)}  {color('1', entry.get('cmd', '?'))} {describe_args(entry.get('cmd'), entry.get('args', {}))}"
        if ok:
            result = color("32", "ok")
            if entry.get("created"):
                result += f", created unit {entry['created']}"
        else:
            result = color("31", f"REFUSED {entry.get('reason')}")
            if entry.get("detail"):
                result += f" ({entry['detail']})"
        return f"{head} {text} -> {result}"

    if event == "converted":
        text = f"unit {entry['unit']} ({unit_type(entry['type'])}) converted by monk {entry['monk']}: player {entry['from']} -> player {entry['to']}"
        return f"{head} {color('35;1', 'CONVERTED')} {text}"
    if event == "game_over":
        team = entry.get("winningTeam")
        text = f"team {team} wins" if team else "nobody wins"
        return f"{head} {color('33;1', 'GAME OVER')} {text} after {entry.get('gameTimeMs', 0) / 1000:.0f} s"
    if event == "match_started":
        return f"{head} {color('33;1', 'MATCH STARTED')} {entry.get('players', '')}"
    if event in ("joined", "reconnected", "observer_joined"):
        return f"{head} {color('36', event)} {who(entry)} from {entry.get('addr', '?')}"
    if event in ("disconnected", "observer_left", "abandoned", "player_defeated"):
        reason = f": {entry['reason']}" if entry.get("reason") else ""
        return f"{head} {color('33', event)} {who(entry)}{reason}"

    rest = {k: v for k, v in entry.items() if k not in ("ts", "tick", "event")}
    return f"{head} {color('36', event)} " + " ".join(f"{k}={v}" for k, v in rest.items())


def newest_log(folder: Path):
    logs = sorted(folder.glob("match-*.jsonl"), key=lambda p: p.stat().st_mtime)
    return logs[-1] if logs else None


def process_alive(pid):
    try:
        os.kill(pid, 0)
        return True
    except ProcessLookupError:
        return False
    except PermissionError:
        return True


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("path", help="a match log, or a folder (its newest log)")
    parser.add_argument("--follow", "-f", action="store_true", help="keep printing new lines")
    parser.add_argument("--pid", type=int, help="with --follow: stop when this process (the server) exits")
    parser.add_argument("--raw", action="store_true", help="print the JSON lines unchanged")
    args = parser.parse_args()

    path = Path(args.path)
    if path.is_dir():
        found = newest_log(path)
        if not found:
            print(f"no match-*.jsonl in {path}", file=sys.stderr)
            return 1
        path = found

    def show(line):
        line = line.strip()
        if not line:
            return
        if args.raw:
            print(line, flush=True)
            return
        try:
            print(format_entry(json.loads(line)), flush=True)
        except (ValueError, KeyError, TypeError):
            print(line, flush=True)

    try:
        with open(path, encoding="utf-8") as log:
            pending = ""
            while True:
                chunk = log.readline()
                if chunk:
                    pending += chunk
                    if pending.endswith("\n"):
                        show(pending)
                        pending = ""
                    continue
                if not args.follow:
                    break
                if args.pid and not process_alive(args.pid):
                    show(pending)
                    print(color("90", "(the server stopped)"))
                    break
                time.sleep(0.1)
    except KeyboardInterrupt:
        pass
    return 0


if __name__ == "__main__":
    sys.exit(main())
