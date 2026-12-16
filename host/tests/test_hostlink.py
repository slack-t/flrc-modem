import json
import pathlib
import zlib

import pytest

from flrc import hostlink as hl

VECTORS = pathlib.Path(__file__).parent / "vectors" / "hostlink.json"


def gen_payload(n, mul, add):
    return bytes((i * mul + add) & 0xFF for i in range(n))


def test_roundtrip_sizes():
    for n in (0, 1, 2048):
        p = gen_payload(n, 13, 0)
        wire = hl.encode(hl.DATA, 42, p)
        assert wire[-1] == 0
        assert hl.Decoder().feed(wire) == [(hl.DATA, 42, p)]


def test_rejects_2049():
    with pytest.raises(ValueError):
        hl.encode(hl.DATA, 0, bytes(2049))


def test_bad_crc_then_resyncs():
    bad = bytearray(hl.encode(hl.CMD, 1, b"\x01\x02\x03\x04\x05"))
    bad[3] ^= 0x04  # payload 0x01 -> 0x05, no new zero
    d = hl.Decoder()
    assert d.feed(bytes(bad)) == []
    assert d.bad == 1
    assert d.feed(hl.encode(hl.CMD, 2, b"abc")) == [(hl.CMD, 2, b"abc")]


def test_garbage_before_frame():
    good = hl.encode(hl.RESP, 9, b"OK")
    d = hl.Decoder()
    assert d.feed(b"\x11\x22\x33" + good) == []      # merged with garbage -> bad
    assert d.feed(good) == [(hl.RESP, 9, b"OK")]
    assert d.feed(b"\x11\x22\x00" + good) == [(hl.RESP, 9, b"OK")]


def test_partial_feeds():
    wire = hl.encode(hl.DATA, 5, b"hello\x00world")
    d = hl.Decoder()
    out = []
    for b in wire:
        out += d.feed(bytes([b]))
    assert out == [(hl.DATA, 5, b"hello\x00world")]


def test_vectors_match():
    vectors = json.loads(VECTORS.read_text())
    assert len(vectors) == 6
    for v in vectors:
        p = bytes.fromhex(v["payload_hex"])
        assert p == gen_payload(len(p), v["mul"], v["add"])
        wire = hl.encode(v["type"], v["seq"], p)
        assert wire.hex() == v["wire_hex"]
        assert zlib.crc32(wire) == v["wire_crc32"]
