#!/usr/bin/env python3
"""Basic controls through the freeaoe network API, step by step:

  1. connect and wait for the match to start
  2. select a villager (pick one of our own units by type)
  3. move it
  4. build a house next to the town center, trying spots until the server accepts one
  5. send a second villager to help build it
  6. train a villager at the town center
  7. wait until the house is done, printing what happens

Run a server first, for example:
    ./freeaoe --server --game-sample=arabia --team-size=1
then:
    python3 basic_controls.py --name Ana --team 2

With --stay the bot keeps its player in the match after the steps (leaving
counts as resigning), until Ctrl+C.
"""

import argparse
import math
import sys
import time

from aoe_client import (AoeClient, EventType, HOUSE, Rejected, TOWN_CENTER, VILLAGER_MALE,
                        VILLAGER_TYPES)


def say(text):
    print(time.strftime("%H:%M:%S"), text, flush=True)


def print_event(event):
    names = {EventType.CONVERTED: "converted", EventType.PLAYER_DEFEATED: "defeated",
             EventType.PLAYER_CONNECTION: "connection"}
    say(f"  event {names.get(event.type, event.type)}: {event.text}")


def house_spots(town_center, map_cols, map_rows):
    """Spots around the town center, nearest first, on the side away from the map center"""
    center_x, center_y = map_cols / 2, map_rows / 2
    away = math.atan2(town_center.y - center_y, town_center.x - center_x)
    spots = []
    for radius in (5, 6, 7, 8):
        for step in range(12):
            # Start pointing away from the middle of the map, then alternate around
            offset = ((step + 1) // 2) * (math.pi / 6) * (1 if step % 2 else -1)
            angle = away + offset
            x = town_center.x + radius * math.cos(angle)
            y = town_center.y + radius * math.sin(angle)
            if 1 <= x < map_cols - 2 and 1 <= y < map_rows - 2:
                spots.append((round(x), round(y)))
    return spots


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--host", default="127.0.0.1")
    parser.add_argument("--port", type=int, default=27015)
    parser.add_argument("--name", default="Python")
    parser.add_argument("--team", type=int, default=0, help="1 or 2, 0 for whichever has room")
    parser.add_argument("--stay", action="store_true", help="stay in the match after the steps, until Ctrl+C")
    args = parser.parse_args()

    client = AoeClient(args.host, args.port, name=args.name, team=args.team)
    client.on_event(print_event)

    # 1. Connect: the server gives us a player slot, then everyone waits in the lobby
    try:
        client.connect()
    except Rejected as e:
        say(f"the server refused us: {e}")
        return 1
    say(f"joined as player {client.player_id} in team {client.team}, waiting for the others...")
    start = client.wait_start()
    say(f"match started on a {start.map_cols}x{start.map_rows} map: " +
        ", ".join(f"{name} (player {pid}, team {team})" for pid, team, _, _, name in start.players))
    client.wait_snapshot()

    try:
        # 2. Select a villager. There is no selection on the server: "selecting"
        #    is picking unit ids out of the snapshot, and orders carry the ids.
        villagers = client.my_units(type_ids=VILLAGER_TYPES)
        town_centers = client.my_units(type_ids=[TOWN_CENTER])
        if not villagers or not town_centers:
            say("no villager or town center?")
            return 1
        town_center = town_centers[0]
        villager = min(villagers, key=lambda v: v.distance_to(town_center.x, town_center.y))
        say(f"selected villager {villager.id} at ({villager.x:.1f}, {villager.y:.1f}), "
            f"town center {town_center.id} at ({town_center.x:.1f}, {town_center.y:.1f})")

        # 3. Move it two tiles towards the side of the town center away from the middle
        dx = 1 if town_center.x < start.map_cols / 2 else -1
        result = client.move([villager.id], villager.x + 2 * dx, villager.y).result()
        say(f"move: {result.code_name}")
        time.sleep(1.5)

        # 4. Build a house. Placing can fail (blocked, not in sight, too little wood):
        #    the result says why, so try the next spot.
        snapshot = client.state()
        say(f"we have {snapshot.wood:.0f} wood, population {snapshot.pop_used:.0f}/{snapshot.pop_cap:.0f}")
        house_id = 0
        for attempt, (x, y) in enumerate(house_spots(town_center, start.map_cols, start.map_rows)[:20], 1):
            result = client.build([villager.id], HOUSE, x, y).result()
            if result.ok:
                house_id = result.created_id
                say(f"build house at ({x}, {y}): ok, the foundation is unit {house_id}")
                break
            say(f"build house at ({x}, {y}): {result.code_name} ({result.detail})")
            if result.code_name == "cant_afford":
                break
        if not house_id:
            say("could not place a house")
            return 1

        # 5. A second villager helps: acting on our own foundation means building it
        helpers = [v for v in client.my_units(type_ids=VILLAGER_TYPES) if v.id != villager.id]
        if helpers:
            helper = min(helpers, key=lambda v: v.distance_to(x, y))
            result = client.act_on([helper.id], house_id).result()
            say(f"villager {helper.id} helps build: {result.code_name}")

        # 6. Train a villager at the town center
        result = client.train(town_center.id, VILLAGER_MALE).result()
        say(f"train villager: {result.code_name}{' (' + result.detail + ')' if result.detail else ''}")

        # 7. Wait for the house, the snapshot has its construction progress
        last_shown = -1
        deadline = time.monotonic() + 180
        while time.monotonic() < deadline:
            snapshot = client.wait_snapshot(client.state().number)
            house = snapshot.unit(house_id)
            if not house:
                say("the house is gone")
                break
            percent = int(house.progress * 100)
            if percent // 20 != last_shown // 20:
                say(f"house {percent}% built")
                last_shown = percent
            if house.progress >= 1:
                say(f"house done, population cap is now {snapshot.pop_cap:.0f}")
                break

        town_center = client.state().unit(town_center.id)
        if town_center and town_center.queue_length:
            say(f"town center is training, {town_center.production_progress * 100:.0f}% of the current villager")

        if args.stay:
            say("staying in the match, Ctrl+C to leave (that resigns)")
            while client.game_over is None:
                time.sleep(10)
                s = client.state()
                say(f"food {s.food:.0f} wood {s.wood:.0f} gold {s.gold:.0f} stone {s.stone:.0f}, "
                    f"population {s.pop_used:.0f}/{s.pop_cap:.0f}, {len(client.my_units())} units")
            say(f"game over, team {client.game_over} won")
    except KeyboardInterrupt:
        pass
    finally:
        client.close()
    return 0


if __name__ == "__main__":
    sys.exit(main())
