import pytest

from flrc.config import chan_set, chan_spec, parse_config, plan_commands

CUR = ("OK role=auto cr=34 rate=auto range=0 rdv=2460 chanlist=all board=unset "
       "power=-18 chip=-18")


def cur(**kw):
    d = parse_config(CUR)
    d.update({k: str(v) for k, v in kw.items()})
    return d


def test_parse_config():
    d = parse_config(CUR)
    assert d["rdv"] == "2460"
    assert d["chanlist"] == "all"
    assert d["board"] == "unset"
    with pytest.raises(ValueError):
        parse_config("ERR unknown command")


def test_chan_roundtrip():
    assert chan_spec(chan_set("2424,2450,2474-2478")) == "2424,2450,2474-2478"
    assert chan_set("wifi-gaps") == chan_set("2424,2450,2474-2478")
    assert chan_spec(chan_set("all")) == "all"
    assert chan_spec(chan_set("2460,2460,2458-2460")) == "2458-2460"
    for bad in ("", "2461", "2470-2440", "2424,", "2424, 2450", "abc"):
        with pytest.raises(ValueError):
            chan_set(bad)


def test_board_before_power():
    assert plan_commands(cur(), {"power": 10, "board": "pa"}) == ["board pa", "power 10"]


def test_rdv_inside_old_list_goes_first():
    assert plan_commands(cur(), {"chanlist": "2440-2450", "rdv": 2450}) == [
        "rdv 2450", "chanlist 2440-2450"]


def test_old_rdv_in_new_list_chanlist_first():
    assert plan_commands(cur(chanlist="2460"), {"chanlist": "2450-2460", "rdv": 2450}) == [
        "chanlist 2450-2460", "rdv 2450"]


def test_rdv_outside_both_lists():
    assert plan_commands(cur(chanlist="2460"), {"chanlist": "2424,2450", "rdv": 2450}) == [
        "chanlist 2424,2450,2460", "rdv 2450", "chanlist 2424,2450"]


def test_chanlist_must_hold_rdv():
    with pytest.raises(ValueError):
        plan_commands(cur(), {"chanlist": "2440"})          # current rdv 2460 not in it, no new rdv


def test_rest_in_order_and_unchanged_skipped():
    assert plan_commands(cur(), {"range": 5, "role": "master", "rdv": 2460, "rate": "auto"}) == [
        "role master", "range 5"]


def test_nothing_to_do():
    assert plan_commands(cur(), {}) == []


class BoardModel:
    """The firmware's rules for rdv/chanlist/board/power, enough for the CLI tests."""

    def __init__(self, **kw):
        self.s = dict(role="auto", cr="34", rate="auto", range="0", rdv="2460", chanlist="all",
                      board="unset", power="-18", chip="-18")
        self.s.update(kw)
        self.sent = []

    def __call__(self, line):
        self.sent.append(line)
        cmd, _, arg = line.partition(" ")
        if cmd == "config":
            return "OK " + " ".join(f"{k}={v}" for k, v in self.s.items())
        if cmd == "chanlist":
            if int(self.s["rdv"]) not in chan_set(arg):
                return "ERR rdv not in that list"
            self.s["chanlist"] = chan_spec(chan_set(arg))
        elif cmd == "rdv":
            if int(arg) not in chan_set(self.s["chanlist"]):
                return "ERR rdv not in the chanlist"
            self.s["rdv"] = arg
        elif cmd == "power" and self.s["board"] == "unset" and int(arg) > -6:
            return "ERR usage: power -18..-6"
        elif cmd in ("board", "power", "role", "range"):
            self.s[cmd] = arg
        elif cmd == "save":
            return "OK saved"
        return f"OK {cmd}={arg}"


@pytest.fixture
def board(monkeypatch):
    import flrc.device as device_mod
    from fake_modem import FakeModem
    m = FakeModem()
    model = BoardModel(chanlist="2460")
    m.cmd_handler = model
    monkeypatch.setattr(device_mod.serial, "Serial", lambda: m)
    return model


def test_cli_reaches_target_outside_both_lists(board, capsys):
    from flrc.flrcctl import main
    assert main(["--port", "fake", "config", "--chanlist", "2424,2450", "--rdv", "2450", "--save"]) == 0
    assert board.s["chanlist"] == "2424,2450" and board.s["rdv"] == "2450"
    assert board.sent[-2:] == ["save", "config"]
    out = capsys.readouterr().out
    assert "chanlist" in out and "2424,2450" in out


def test_cli_stops_at_first_err(board, capsys):
    from flrc.flrcctl import main
    assert main(["--port", "fake", "config", "--power", "10", "--role", "master"]) == 1
    assert "role master" not in board.sent
    assert "ERR" in capsys.readouterr().out


def test_cli_without_options_prints_config(board, capsys):
    from flrc.flrcctl import main
    assert main(["--port", "fake", "config"]) == 0
    assert board.sent == ["config"]
    assert "rdv" in capsys.readouterr().out


def test_rdv_off_grid_says_so():
    with pytest.raises(ValueError, match="2 MHz grid"):
        plan_commands(cur(), {"rdv": 2461})
    with pytest.raises(ValueError, match="2 MHz grid"):
        plan_commands(cur(), {"rdv": 2500})


def test_cli_err_prints_where_the_board_is(board, capsys):
    from flrc.flrcctl import main
    assert main(["--port", "fake", "config", "--power", "10", "--role", "master"]) == 1
    assert board.sent[-1] == "config"            # read back after the failure
    out = capsys.readouterr().out
    assert "ERR" in out and "chanlist" in out and "power" in out
