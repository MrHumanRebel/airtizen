#!/usr/bin/env python3
"""Decode the Dolby/DTS streams: each test signal reaches only its own speaker,
the bass goes only to the subwoofer, and the two add up flat at the crossover."""
import array, cmath, math, shutil, subprocess, sys, tempfile, unittest
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

BINARY = sys.argv.pop(1)
SPEAKERS = {1: 0, 2: 1, 4: 3, 8: 4, 16: 5}  # test channel bit: 5.1 position

@unittest.skipUnless(shutil.which('ffmpeg'), 'needs ffmpeg')
class Channels(unittest.TestCase):
    def tone(self, fmt, bits, hz, levels=(0, 0, 0), slope=24):
        """Each channel's amplitude and phase at hz, 1.0 = the test level."""
        with tempfile.TemporaryDirectory() as folder:
            path = str(Path(folder) / 'a.mp4')
            subprocess.run([BINARY, fmt, str(bits), str(hz), path, *map(str, (*levels, slope))], check=True)
            raw = array.array('f', subprocess.run(['ffmpeg', '-v', 'error', '-i', path, '-f', 'f32le', '-'], capture_output=True, check=True).stdout)
        count = 3 if fmt == 'ac3-2.1' else 6
        out = []
        for c in range(count):
            x = raw[c::count][48000:96000]
            out.append(sum(v * cmath.exp(-2j * math.pi * hz * i / 48000) for i, v in enumerate(x)) / len(x) * 2 / (.1 * math.sqrt(2)))
        return out if count == 6 else [out[0], out[1], 0, out[2], 0, 0]

    def test_speakers(self):
        def check(job):
            fmt, bit = job
            for hz in (50, 1000):
                got = [20 * math.log10(abs(v) + 1e-9) for v in self.tone(fmt, bit, hz)]
                own = got.pop(SPEAKERS[bit])
                self.assertLess(max(got), -80, (fmt, bit, hz, got))  # nothing on any other speaker
                if (hz == 50) == (bit == 4): self.assertAlmostEqual(own, -10 if bit == 4 else 0, delta=1, msg=(fmt, bit, hz))
                else: self.assertLess(own, -28, (fmt, bit, hz))
        jobs = [(f, b) for f in ('ac3-2.1', 'ac3-4.1', 'dts-2.1', 'dts-4.1') for b in SPEAKERS if b < 8 or f.endswith('4.1')]
        with ThreadPoolExecutor(4) as pool: list(pool.map(check, jobs))

    def test_front_and_subwoofer_add_up_flat(self):
        def check(job):
            fmt, bits, hz, slope = job
            got = self.tone(fmt, bits, hz, slope=slope)
            level = 20 * math.log10(abs(got[0] + got[1] + got[3] * math.sqrt(10)) / (2 if bits == 7 else 1))  # the decoder's +10 dB
            # DTS at 12 dB: less LFE make-up, so the encoder never overloads
            self.assertLess(abs(level), 3 if (fmt, slope) == ('dts-4.1', 12) else 1.5, (fmt, bits, hz, slope, level))
        with ThreadPoolExecutor(4) as pool: list(pool.map(check, [(f, b, h, s) for f in ('ac3-4.1', 'dts-4.1') for b, s in ((5, 12), (5, 24), (7, 24), (5, 48)) for h in (30, 60, 90, 120, 180, 300)]))

    def test_crossover_slope(self):
        def check(job):
            fmt, slope = job
            # One octave from the 120 Hz crossover, both ways: front at 60 Hz, subwoofer (+10 dB) at 240 Hz.
            for bit, hz in ((1, 60), (4, 240)):
                if bit == 4 and fmt != 'ac3-4.1': continue  # DTS ends its LFE there
                got = 20 * math.log10(abs(self.tone(fmt, bit, hz, slope=slope)[SPEAKERS[bit]])) + (10 if bit == 4 else 0)
                self.assertAlmostEqual(got, {12: -14, 24: -24.6, 48: -48.2}[slope], delta=1, msg=(fmt, slope, bit))
        with ThreadPoolExecutor(4) as pool: list(pool.map(check, [(f, s) for f in ('ac3-4.1', 'dts-4.1') for s in (12, 24, 48)]))

    def test_speaker_levels(self):
        def check(job):
            fmt, levels, expected = job
            for bit, hz, want in ((1, 1000, expected[0]), (2, 1000, expected[0]), (16, 1000, expected[1]), (4, 40, expected[2])):
                flat, got = (abs(self.tone(fmt, bit, hz, l)[SPEAKERS[bit]]) for l in ((0, 0, 0), levels))
                self.assertAlmostEqual(20 * math.log10(got / flat), want, delta=.2, msg=(fmt, levels, bit))
        # Fronts above 0 lower the others instead: the same balance, no clipping.
        cases = [((-60, 30, 60), (-6, 3, 6)), ((40, 0, -30), (0, -4, -7))]
        with ThreadPoolExecutor(4) as pool: list(pool.map(check, [(f, *c) for f in ('ac3-4.1', 'dts-4.1') for c in cases]))

if __name__ == '__main__': unittest.main()
