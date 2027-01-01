#!/usr/bin/env python3
"""Run src/kernel/drivers/sound/hda/codec.c against models of codecs.

QEMU has only a codec with one converter and one output. Those in real machines are graphs
with selectors, mixers and several outputs, so this has some. A file of Linux describes the
codec of the host: `hda_codec.py /proc/asound/card*/codec*` shows what would be connected.
"""
import ctypes
import os
import re
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DAC, ADC, MIXER, SELECTOR, PIN = 0, 1, 2, 3, 4
IN_AMP, OUT_AMP, OWN_AMP, OWN_FORMAT = 1 << 1, 1 << 2, 1 << 3, 1 << 4
LIST, DIGITAL, POWER = 1 << 8, 1 << 9, 1 << 10
LINE, SPEAKER, HEADPHONES, MICROPHONE = 0, 1, 2, 10
ALL_RATES = 0x7F
ENODEV = 19

STUBS = """
#include <stddef.h>
#include <stdlib.h>
unsigned (*ask_model)(unsigned node, unsigned verb);
unsigned hda_command(void *hda, unsigned codec, unsigned node, unsigned verb)
{ (void)hda; (void)codec; return ask_model(node, verb); }
int klog_effective_level(const char *name) { (void)name; return 100; }
void klog_emit(void) {}
void *kmalloc_zeroed(size_t size) { return calloc(1, size); }
void kfree(void *p, size_t size) { (void)size; free(p); }
"""


class Output(ctypes.Structure):
    _fields_ = [("codec", ctypes.c_uint8), ("dacs", ctypes.c_uint8 * 8),
                ("dac_count", ctypes.c_uint), ("rates", ctypes.c_uint32 * 8)]


class Node:
    def __init__(self, kind, caps=0, inputs=(), pin=0, default=0, rates=0, in_amp=0,
                 out_amp=0, raw=None):
        self.caps = kind << 20 | caps | (LIST if inputs else 0)
        self.inputs, self.pin, self.default, self.rates = list(inputs), pin, default, rates
        self.in_amp, self.out_amp = in_amp, out_amp
        self.raw = raw                  # entries of the list, if they are not `inputs`
        self.selected, self.control, self.stream, self.amps = 0, 0, None, {}
        self.external_amp = False


def output(device, inputs, caps=0, connected=True):
    return Node(PIN, caps | OUT_AMP | OWN_AMP | POWER, inputs, pin=1 << 4 | 1 << 3 | 1 << 16,
                default=(0 if connected else 1) << 30 | device << 20)


class Model:
    def __init__(self, nodes, rates=ALL_RATES):
        self.nodes, self.rates = nodes, rates

    def answer(self, at, verb):
        command, value = verb >> 8, verb & 0xFF
        node = self.nodes.get(at)
        if command == 0xF00:
            if at == 0:
                return {4: 1 << 16 | 1}.get(value, 0)
            if at == 1:
                first = min(self.nodes)
                return {4: first << 16 | max(self.nodes) - first + 1, 5: 1,
                        0xA: self.rates}.get(value, 0)
            if not node:
                return 0xF << 20
            return {9: node.caps, 0xA: node.rates, 0xC: node.pin, 0xD: node.in_amp,
                    0x12: node.out_amp, 0xE: len(node.raw or node.inputs)}.get(value, 0)
        if not node:
            return 0
        if command == 0xF02:
            entries = (node.raw or node.inputs)[value:value + 4]
            return sum(entry << 8 * i for i, entry in enumerate(entries))
        if command == 0xF1C:
            return node.default
        if command == 0x701:
            node.selected = value
        elif command == 0x706:
            node.stream = value
        elif command == 0x707:
            node.control = value
        elif command == 0x70C:
            node.external_amp = bool(value & 2)
        elif verb >> 16 == 3:
            node.amps["out" if verb & 0x8000 else verb >> 8 & 0xF] = verb & 0xFF
        return 0

    def way(self, at):
        """The nodes that the sound of a pin comes through, as the codec is set now."""
        way = [at]
        while self.nodes[at].caps >> 20 & 0xF != DAC:
            node = self.nodes[at]
            if node.caps >> 20 & 0xF == MIXER:
                open_ones = [i for i in node.amps if i != "out" and not node.amps[i] & 0x80]
                assert len(open_ones) == 1, f"node {at:#x} has inputs {open_ones} open"
                at = node.inputs[open_ones[0]]
            else:
                at = node.inputs[node.selected]
            way.append(at)
        for n in way:
            if self.nodes[n].caps & OUT_AMP:
                assert self.nodes[n].amps.get("out") == self.nodes[n].out_amp & 0x7F, \
                    f"the amplifier of node {n:#x} is {self.nodes[n].amps}"
        return way


def build(scratch):
    stubs, library = os.path.join(scratch, "stubs.c"), os.path.join(scratch, "codec.so")
    with open(stubs, "w") as f:
        f.write(STUBS)
    subprocess.run([os.environ.get("CC", "gcc"), "-std=gnu11", "-O1", "-shared", "-fPIC", "-w",
                    f"-I{ROOT}/src/kernel/include", f"-I{ROOT}/src/include", "-o", library,
                    stubs, f"{ROOT}/src/kernel/drivers/sound/hda/codec.c"], check=True)
    return ctypes.CDLL(library)


def setup(library, model):
    """Returns the result, the converters, the rates, and the pins that are on."""
    kind = ctypes.CFUNCTYPE(ctypes.c_uint, ctypes.c_uint, ctypes.c_uint)
    ask = kind(model.answer)
    ctypes.c_void_p.in_dll(library, "ask_model").value = ctypes.cast(ask, ctypes.c_void_p).value
    out = Output()
    rc = library.hda_codec_setup(None, 0, ctypes.byref(out))
    if rc == 0:
        library.hda_codec_start(None, ctypes.byref(out), 0x11)
        for dac in out.dacs[:out.dac_count]:
            assert model.nodes[dac].stream == 0x10, f"node {dac:#x} has no stream"
    return (rc, out.dacs[:out.dac_count], [r for r in out.rates if r],
            [n for n, node in model.nodes.items() if node.control & 0x40])


# ------------------------------------------------------------------ cases -----

def expect(library, name, model, ways, rates=None):
    rc, dacs, got_rates, pins = setup(library, model)
    assert rc == (0 if ways else -ENODEV), f"{name}: result {rc}"
    if ways:
        assert [model.way(pin) for pin in pins] == ways, \
            f"{name}: {[model.way(pin) for pin in pins]}"
        assert sorted(dacs) == sorted({way[-1] for way in ways}), f"{name}: {dacs}"
        assert all(model.nodes[way[0]].external_amp for way in ways), name
    if rates:
        assert got_rates == rates, f"{name}: {got_rates}"
    print(f"hda codec: {name} ok")


def self_test(library):
    amp = OUT_AMP | OWN_AMP
    expect(library, "a converter for each output", Model({
        0x02: Node(DAC, amp | OWN_FORMAT | POWER, rates=0x560, out_amp=0x57),
        0x03: Node(DAC, amp | OWN_FORMAT | POWER, rates=0x540, out_amp=0x57),
        0x14: output(SPEAKER, [0x02]),
        0x18: Node(PIN, 0, pin=1 << 5, default=MICROPHONE << 20),
        0x1A: output(LINE, [0x02], connected=False),
        0x21: output(HEADPHONES, [0x02, 0x03]),
    }), [[0x14, 0x02], [0x21, 0x02]], [44100, 48000])
    expect(library, "mixers", Model({
        0x02: Node(DAC, amp, out_amp=0x40),
        0x0B: Node(MIXER, IN_AMP, [0x18]),
        0x0C: Node(MIXER, IN_AMP, [0x0B, 0x02]),
        0x14: output(LINE, [0x0C]),
        0x18: Node(PIN, 0, pin=1 << 5, default=MICROPHONE << 20),
    }), [[0x14, 0x0C, 0x02]])
    expect(library, "a selector with a range", Model({
        0x10: Node(ADC), 0x11: Node(ADC), 0x12: Node(DAC),
        0x20: Node(SELECTOR, 0, [0x10, 0x11, 0x12], raw=[0x10, 0x92]),
        0x30: output(LINE, [0x20]), 0x31: output(HEADPHONES, [0x20]),
    }), [[0x30, 0x20, 0x12], [0x31, 0x20, 0x12]])
    expect(library, "HDMI only", Model({
        0x02: Node(DAC, DIGITAL), 0x03: output(LINE, [0x02], DIGITAL)}), None)
    expect(library, "a loop", Model({
        0x20: Node(SELECTOR, 0, [0x21]), 0x21: Node(SELECTOR, 0, [0x20]),
        0x30: output(LINE, [0x20])}), None)


# --------------------------------------------------------- codecs of Linux -----

def from_linux(path):
    with open(path) as f:
        head, *blocks = re.split(r"^Node ", f.read(), flags=re.M)

    def number(pattern, text, default=0):
        found = re.search(pattern, text)
        return int(found[1], 16) if found else default

    nodes = {}
    for block in blocks:
        at, caps = (int(n, 16) for n in
                    re.match(r"0x(\w+) \[.*?\] wcaps 0x(\w+)", block).groups())
        listed = re.search(r"Connection: \d+\n((?: +0x.*\n?)+)", block)
        node = Node(0, 0, [int(n, 16) for n in re.findall(r"0x(\w+)", listed[1])]
                    if listed else (), number(r"Pincap 0x(\w+)", block),
                    number(r"Pin Default 0x(\w+)", block), number(r"rates \[0x(\w+)", block),
                    number(r"Amp-In caps: ofs=0x(\w+)", block),
                    number(r"Amp-Out caps: ofs=0x(\w+)", block))
        node.caps = caps
        nodes[at] = node
    return Model(nodes, number(r"rates \[0x(\w+)", head))


def main(paths):
    with tempfile.TemporaryDirectory() as scratch:
        library = build(scratch)
        if not paths:
            self_test(library)
        for path in paths:
            model = from_linux(path)
            rc, _, rates, pins = setup(library, model)
            ways = [" < ".join(f"{n:#04x}" for n in model.way(pin)) for pin in pins]
            print(f"{path}: {rc}, {rates}, {ways}")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
