#!/usr/bin/env python3
"""Where to put the three game windows of run_demo.sh, as shell variables:

    P1_POS=x,y P2_POS=x,y SPEC_POS=x,y P_SCALE=1.0 SPEC_SCALE=0.84

The game draws in 1280x1024 and the window can be scaled. With two monitors
the players go side by side on the bigger one and the spectator on the other;
with one, all three side by side. Monitors come from GNOME (Mutter) when it is
there, otherwise from the X11 work area.
"""

import subprocess
import sys

GAME_W, GAME_H = 1280, 1024
TOP_BAR = 32  # GNOME's top bar on the primary monitor


def gnome_monitors():
    """[(x, y, w, h, primary)] in desktop coordinates"""
    from gi.repository import Gio  # type: ignore

    bus = Gio.bus_get_sync(Gio.BusType.SESSION)
    reply = bus.call_sync("org.gnome.Mutter.DisplayConfig", "/org/gnome/Mutter/DisplayConfig",
                          "org.gnome.Mutter.DisplayConfig", "GetCurrentState", None, None, 0, 2000, None)
    _, monitors, logical, _ = reply.unpack()
    modes = {}
    for (connector, *_), mode_list, _ in monitors:
        for _, w, h, _, _, _, props in mode_list:
            if props.get("is-current"):
                modes[connector] = (w, h)
    result = []
    for x, y, scale, transform, primary, members, _ in logical:
        if not members or members[0][0] not in modes:
            continue
        w, h = modes[members[0][0]]
        if transform % 2 == 1:  # rotated 90 or 270 degrees
            w, h = h, w
        w, h = int(w / scale), int(h / scale)
        top = TOP_BAR if primary else 0
        result.append((x, y + top, w, h - top, primary))
    return result


def x11_workarea():
    out = subprocess.run(["xprop", "-root", "_NET_WORKAREA"], capture_output=True, text=True, check=True).stdout
    x, y, w, h = [int(v) for v in out.split("=")[1].split(",")[:4]]
    return [(x, y, w, h, True)]


def fit(w, h, count):
    """Scale for `count` game windows side by side in w x h, at most 1"""
    return min(1.0, w / (GAME_W * count), h / GAME_H)


def main():
    try:
        monitors = gnome_monitors()
    except Exception:
        try:
            monitors = x11_workarea()
        except Exception:
            monitors = [(0, 0, 3 * GAME_W, GAME_H, True)]
    if not monitors:
        monitors = [(0, 0, 3 * GAME_W, GAME_H, True)]

    monitors.sort(key=lambda m: m[2] * m[3], reverse=True)
    big = monitors[0]
    bx, by, bw, bh, _ = big

    if len(monitors) >= 2:
        sx, sy, sw, sh, _ = monitors[1]
        p_scale = fit(bw, bh, 2)
        s_scale = fit(sw, sh, 1)
        pw = int(GAME_W * p_scale)
        layout = {
            "P1_POS": f"{bx},{by}",
            "P2_POS": f"{bx + pw},{by}",
            "SPEC_POS": f"{sx},{sy}",
            "P_SCALE": f"{p_scale:.3f}",
            "SPEC_SCALE": f"{s_scale:.3f}",
        }
    else:
        scale = fit(bw, bh, 3)
        w = int(GAME_W * scale)
        layout = {
            "P1_POS": f"{bx},{by}",
            "P2_POS": f"{bx + w},{by}",
            "SPEC_POS": f"{bx + 2 * w},{by}",
            "P_SCALE": f"{scale:.3f}",
            "SPEC_SCALE": f"{scale:.3f}",
        }
    print(" ".join(f"{k}={v}" for k, v in layout.items()))
    return 0


if __name__ == "__main__":
    sys.exit(main())
