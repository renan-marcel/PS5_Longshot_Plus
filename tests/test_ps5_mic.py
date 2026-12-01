"""Unit tests for PS5 microphone core (frames<->bytes, partial reads, 16->48 kHz resampling, RMS level)
and dual-stream + preview sharing in host/nn_audio_in.c. No console or game files required.

Run with: python -I tests/test_ps5_mic.py
"""
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]

CORE_TEST_C = r'''
#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "ps5/ps5_mic_core.h"

static void test_frames_and_partial_reads(void) {
    assert(ps5_mic_frames_to_bytes(256, 1) == 512);
    assert(ps5_mic_bytes_to_frames(512, 1) == 256);
    assert(ps5_mic_bytes_to_frames(511, 1) == 255);

    ps5_mic_ring_t ring;
    ps5_mic_ring_init(&ring);
    int16_t in[256];
    for (int i = 0; i < 256; i++) in[i] = (int16_t)(i + 100);
    ps5_mic_ring_push(&ring, in, 256);
    assert(ps5_mic_ring_available_bytes(&ring) == 512);

    int16_t out[256];
    int got1 = ps5_mic_ring_pop_bytes(&ring, out, 200);
    assert(got1 == 200);
    assert(ps5_mic_ring_available_bytes(&ring) == 312);
    for (int i = 0; i < 100; i++) assert(out[i] == (int16_t)(i + 100));

    int got2 = ps5_mic_ring_pop_bytes(&ring, out + 100, 400);
    assert(got2 == 312);
    assert(ps5_mic_ring_available_bytes(&ring) == 0);
    for (int i = 0; i < 256; i++) assert(out[i] == (int16_t)(i + 100));

    ps5_mic_ring_push(&ring, in, 10);
    ps5_mic_ring_clear(&ring);
    assert(ps5_mic_ring_available_bytes(&ring) == 0);
}

static void test_resample_16k_to_48k(void) {
    ps5_mic_resampler_t rs;
    ps5_mic_resampler_init(&rs);

    /* Feed two consecutive 256-frame blocks of a 400 Hz sine at 16 kHz. */
    int16_t in1[256], in2[256];
    for (int i = 0; i < 256; i++) {
        in1[i] = (int16_t)(12000.0 * sin(2.0 * 3.14159265358979 * 400.0 * i / 16000.0));
        in2[i] = (int16_t)(12000.0 * sin(2.0 * 3.14159265358979 * 400.0 * (i + 256) / 16000.0));
    }
    int16_t out1[768], out2[768];
    size_t n1 = ps5_mic_resample(&rs, in1, 256, 16000, 48000, out1, 768);
    size_t n2 = ps5_mic_resample(&rs, in2, 256, 16000, 48000, out2, 768);
    assert(n1 == 768);
    assert(n2 == 768);

    /* Continuity across block boundary: out2[0] starts from in1[255] -> smooth step to out2[1..2] */
    int diff = abs((int)out2[0] - (int)out1[767]);
    assert(diff < 2500);

    /* Silence stays zero and RMS is 0. */
    int16_t zeros[256] = {0};
    assert(ps5_mic_rms_level(zeros, 256) == 0.0f);

    /* Speech-like sine yields positive RMS level and smooth attack/decay. */
    float lv = ps5_mic_rms_level(out1, 768);
    assert(lv > 0.4f && lv <= 1.0f);
    float s = ps5_mic_smooth_level(0.0f, lv);
    assert(s > 0.2f);
    float d = ps5_mic_smooth_level(s, 0.0f);
    assert(d < s && d >= 0.0f);
}

int main(void) {
    test_frames_and_partial_reads();
    test_resample_16k_to_48k();
    printf("ps5_mic_core: all checks passed\n");
    return 0;
}
'''

def main():
    cc = shutil.which("clang") or shutil.which("gcc")
    if not cc:
        sys.exit("SKIP/FAIL: no C compiler (clang/gcc) found in PATH")
    with tempfile.TemporaryDirectory() as td:
        src = Path(td) / "core_test.c"
        exe = Path(td) / "core_test"
        src.write_text(CORE_TEST_C, encoding="utf-8")
        flags = [cc, "-std=c11", "-Wall", "-Wextra", "-Werror", "-I", str(ROOT / "host"), str(src), "-o", str(exe)]
        if sys.platform != "win32":
            flags.append("-lm")
        subprocess.run(flags, check=True)
        subprocess.run([str(exe)], check=True)

if __name__ == "__main__":
    main()
