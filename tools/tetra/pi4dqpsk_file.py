#!/usr/bin/env python3
# TETRA pi/4-DQPSK demodulator of tetra-kit (gnuradio-3.10/pi4dqpsk_rtl.py, same DSP chain and the
# map_bb fix) reading a PortaPack Mayhem capture (.C16 = int16 I/Q, or .C8 = int8) instead of an SDR, and
# sending the bits by UDP to tetra-kit's decoder, so a HackRF capture can be decoded on the host.
# usage: pi4dqpsk_file.py CAPTURE.C16 --rate 500000 --offset-khz 0 [--udp-port 45000] [--speed 4]
# SPDX-License-Identifier: GPL-3.0
import argparse, cmath, os, re
from gnuradio import analog, blocks, digital, filter, gr, network
from gnuradio.filter import firdes


class tetra_file_rx(gr.top_block):
    def __init__(self, path, samp_rate, offset_hz, udp_port, speed, filter_bw=12500, swap_iq=False, const=None):
        gr.top_block.__init__(self, "tetra_file_rx")
        sps, nfilts, channel_rate = 2, 32, 36_000
        decim = max(1, int(samp_rate) // 62500)
        rrc_taps = firdes.root_raised_cosine(nfilts, nfilts, 1.0 / float(sps), 0.35, 11 * sps * nfilts)
        constel = digital.constellation_qpsk().base()
        lms = digital.adaptive_algorithm_lms(constel, 0.0001).base()

        if path.upper().endswith(".C8"):
            self.src = blocks.file_source(gr.sizeof_char, path, False)
            self.cv = blocks.interleaved_char_to_complex(False, 128.0)
        else:
            self.src = blocks.file_source(gr.sizeof_short, path, False)
            self.cv = blocks.interleaved_short_to_complex(False, False, 32768.0)
        self.throttle = blocks.throttle(gr.sizeof_gr_complex, samp_rate * speed, True)
        self.freq_xlating = filter.freq_xlating_fir_filter_ccc(
            decim, firdes.low_pass(1, samp_rate, filter_bw, filter_bw * 0.2), offset_hz, samp_rate)
        self.mmse_resampler = filter.mmse_resampler_cc(0, float(samp_rate) / (float(decim) * float(channel_rate)))
        self.agc = analog.feedforward_agc_cc(8, 1)
        self.fll = digital.fll_band_edge_cc(sps, 0.35, 45, cmath.pi / 100.0)
        self.clk = digital.pfb_clock_sync_ccf(sps, 2 * cmath.pi / 100.0, rrc_taps, nfilts, nfilts / 2, 1.5, sps)
        self.equalizer = digital.linear_equalizer(15, sps, lms, True, [], 'corr_est')
        self.diff = digital.diff_phasor_cc()
        self.const_dec = digital.constellation_decoder_cb(constel)
        self.mapper = digital.map_bb([3, 2, 1, 0])      # TETRA Gray mapping (tetra-kit fix for GR 3.10)
        self.unpack = blocks.unpack_k_bits_bb(constel.bits_per_symbol())
        self.udp = network.udp_sink(gr.sizeof_char, 1, "127.0.0.1", udp_port, 0, 1472, False)

        chain = [self.src, self.cv]
        if swap_iq:
            self.conj = blocks.conjugate_cc(); chain.append(self.conj)
        chain += [self.throttle, self.freq_xlating, self.mmse_resampler, self.agc, self.fll, self.clk,
                  self.equalizer, self.diff, self.const_dec, self.mapper, self.unpack, self.udp]
        for a, b in zip(chain, chain[1:]):
            self.connect(a, b)
        if const:
            self.dump = blocks.file_sink(gr.sizeof_gr_complex, const, False)
            self.connect(self.diff, self.dump)


def main():
    p = argparse.ArgumentParser()
    p.add_argument("capture")
    p.add_argument("--rate", type=float, help="sample rate (default: from the .TXT)")
    p.add_argument("--offset-khz", type=float, default=0.0, help="carrier minus capture centre, kHz")
    p.add_argument("--udp-port", type=int, default=45000)
    p.add_argument("--speed", type=float, default=4.0, help="times real time")
    p.add_argument("--swap-iq", action="store_true")
    p.add_argument("--const", help="dump the differential phasors (complex64) to this file")
    a = p.parse_args()
    rate = a.rate
    txt = os.path.splitext(a.capture)[0] + ".TXT"
    if not rate and os.path.exists(txt):
        m = re.search(r"sample_rate\s*=\s*(\d+)", open(txt, errors="replace").read())
        rate = float(m.group(1)) if m else None
    if not rate:
        raise SystemExit("falta --rate")
    tb = tetra_file_rx(a.capture, rate, a.offset_khz * 1e3, a.udp_port, a.speed, swap_iq=a.swap_iq, const=a.const)
    tb.start(); tb.wait()


if __name__ == "__main__":
    main()
