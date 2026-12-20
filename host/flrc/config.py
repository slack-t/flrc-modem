"""Board settings for `flrcctl config`: read the `config` reply and work out the
commands that take a board from its current settings to the wanted ones.

The board refuses a chanlist without the current rendezvous and a rendezvous outside
the current chanlist, so the order matters; `plan_commands` picks one that never
trips over that rule.
"""
import re

FIRST, LAST, STEP = 2402, 2480, 2
ALL = frozenset(range(FIRST, LAST + 1, STEP))
WIFI_GAPS = frozenset({2424, 2450, 2474, 2476, 2478})
_ITEM = re.compile(r"^(\d{4})(?:-(\d{4}))?$")


def parse_config(reply: str) -> dict:
    """Keys of an `OK key=value ...` config reply; ValueError on anything else."""
    if not reply.startswith("OK "):
        raise ValueError(reply)
    return dict(kv.split("=", 1) for kv in reply[3:].split() if "=" in kv)


def _on_grid(mhz: int) -> bool:
    return FIRST <= mhz <= LAST and (mhz - FIRST) % STEP == 0


def chan_set(spec: str) -> set:
    """Channels (MHz) of a chanlist spec, with the board's rules; ValueError if invalid."""
    if spec == "all":
        return set(ALL)
    if spec == "wifi-gaps":
        return set(WIFI_GAPS)
    out = set()
    for item in spec.split(","):
        m = _ITEM.match(item)
        if not m:
            raise ValueError(f"bad chanlist item {item!r}")
        lo = int(m.group(1))
        hi = int(m.group(2) or lo)
        if not (_on_grid(lo) and _on_grid(hi)) or hi < lo:
            raise ValueError(f"bad chanlist item {item!r}")
        out.update(range(lo, hi + 1, STEP))
    return out


def chan_spec(chans) -> str:
    """The board's own formatting: "all", or ascending items with runs as "a-b"."""
    chans = sorted(chans)
    if set(chans) == ALL:
        return "all"
    items, i = [], 0
    while i < len(chans):
        j = i
        while j + 1 < len(chans) and chans[j + 1] == chans[j] + STEP:
            j += 1
        items.append(str(chans[i]) if i == j else f"{chans[i]}-{chans[j]}")
        i = j + 1
    return ",".join(items)


def plan_commands(cur: dict, want: dict) -> list:
    """Commands from settings `cur` (parse_config) to `want` (only the options given:
    board, power, chanlist, rdv, role, mode, rate, range). Settings already as wanted
    are skipped. ValueError if the wanted chanlist would not hold the rendezvous."""
    cmds = []
    board_changed = "board" in want and str(want["board"]) != cur.get("board")
    if board_changed:
        cmds.append(f"board {want['board']}")
    if "power" in want and (board_changed or str(want["power"]) != cur.get("power")):
        cmds.append(f"power {want['power']}")

    old_rdv = int(cur["rdv"])
    old_list = chan_set(cur["chanlist"])
    new_rdv = int(want["rdv"]) if "rdv" in want else old_rdv
    new_list = chan_set(str(want["chanlist"])) if "chanlist" in want else old_list
    if not _on_grid(new_rdv):
        raise ValueError(f"rdv {new_rdv} is not on the 2 MHz grid ({FIRST}, {FIRST + STEP} .. {LAST})")
    if new_rdv not in new_list:
        raise ValueError(f"rdv {new_rdv} is not in chanlist {chan_spec(new_list)}")
    rdv_cmd, list_cmd = f"rdv {new_rdv}", f"chanlist {chan_spec(new_list)}"
    if new_rdv != old_rdv and new_list != old_list:
        if new_rdv in old_list:
            cmds += [rdv_cmd, list_cmd]
        elif old_rdv in new_list:
            cmds += [list_cmd, rdv_cmd]
        else:
            cmds += [f"chanlist {chan_spec(old_list | new_list)}", rdv_cmd, list_cmd]
    elif new_rdv != old_rdv:
        cmds.append(rdv_cmd)
    elif new_list != old_list:
        cmds.append(list_cmd)

    for opt, key in (("role", "role"), ("mode", "cr"), ("rate", "rate"), ("range", "range")):
        if opt in want and str(want[opt]) != cur.get(key):
            cmds.append(f"{opt} {want[opt]}")
    return cmds
