// Tetra DMO baseband (M4, image PTDM): TETRA direct mode receiver with voice.
//   I/Q 3.072 MS/s -> Mayhem's TETRA channel filters (384 kHz, 48 kHz) -> sample FIFO (21 ms) ->
//   DMO thread: dv::TetraBurstDemod (burst by burst) -> dv::TetraDmo (calls, short data, traffic) ->
//   voice thread: dv::tetra_speech_decode (EN 300 395-2) -> mbelib-neo ACELP -> 8 kHz buffer -> x3 interpolation ->
//   AudioOutput (24 kHz).
// The burst demodulator works on whole windows (up to ~1.5 ms of processing at once), longer than a DMA buffer
// (0.67 ms): it runs in its own thread below the baseband thread, which only filters and queues the samples.
// Plays the clear call on the channel (encrypted ones are shown, not played). Status for the user interface five
// times a second (tetra_dmo_status_t in a FIFODataMessage).
// SPDX-License-Identifier: GPL-3.0-or-later

#include "baseband_processor.hpp"
#include "baseband_thread.hpp"
#include "rssi_thread.hpp"
#include "dsp_decimate.hpp"
#include "dsp_fir_taps.hpp"
#include "audio_output.hpp"
#include "audio_dma.hpp"
#include "event_m4.hpp"
#include "message.hpp"
#include "portapack_shared_memory.hpp"
#include "dsp_fft.hpp"

#include "tetra_burst_demod.hpp"
#include "tetra_dmo.hpp"
#include "tetra_speech.hpp"
#include "tetra_tone.hpp"
#include "tetra_dmo_status.hpp"

extern "C" {
#include "tetra_acelp.h"
extern int16_t tetra_lsp_cb1[256][3];
extern int16_t tetra_lsp_cb2[512][3];
extern int16_t tetra_lsp_cb3[512][4];
extern int16_t tetra_gain_cb[64][2];
}

#include <array>
#include <atomic>
#include <complex>
#include <cstdint>
#include <cstring>

// Debug counters at a fixed symbol (read from the USB shell with read_memory; address from the .map):
//  [0] execute calls  [1] max execute cycles  [2] executes > 0.6 ms  [3] max burst demod run cycles (64 samples)
//  [4] samples lost (FIFO full)  [5] bursts  [6] traffic slots  [7] dropped voice jobs  [8] good frames
extern "C" {
// high pass 330 Hz, +4 dB at 1.1 kHz, -3 dB above 2.8 kHz (chosen by ear on the H2's speaker)
float tetra_tone_eq[15] __attribute__((used)) = {0.847540f, -1.695081f, 0.847540f, -1.666292f, 0.723869f, 1.176288f, -0.907407f, 0.220910f, -0.907407f, 0.397197f, 0.897467f, 0.746392f, 0.266145f, 0.660332f, 0.249672f};
}
extern "C" { volatile uint32_t tetra_dmo_dbg[16] __attribute__((used)); }
static inline uint32_t cyc() { return *(volatile uint32_t*)0xE0001004U; }   // DWT->CYCCNT

WORKING_AREA(tetra_dmo_wa, 3072);   // ~1.5 KB measured (-fstack-usage) down to the Viterbi
WORKING_AREA(tetra_voice_wa, 4096);
static msg_t dmo_thread_fn(void* arg);
static msg_t voice_thread_fn(void* arg);

class TetraDmoProcessor : public BasebandProcessor {
   public:
    TetraDmoProcessor() {
        decim_0.configure(taps_25k0_tetra_decim_0.taps);
        decim_1.configure(taps_25k0_tetra_decim_1.taps);
        bd.init();
        bd.set_sink(&TetraDmoProcessor::on_burst, this);
        dmo.init();
        dmo.set_events(&TetraDmoProcessor::on_event, this);
        tetra_acelp_reset(&acelp);
        std::memset(&status, 0, sizeof(status));
        status.magic = TETRA_DMO_MAGIC;
        status.lsp_cb[0] = &tetra_lsp_cb1[0][0];
        status.lsp_cb[1] = &tetra_lsp_cb2[0][0];
        status.lsp_cb[2] = &tetra_lsp_cb3[0][0];
        status.gain_cb = &tetra_gain_cb[0][0];
        *(volatile uint32_t*)0xE000EDFCU |= 1U << 24;      // CoreDebug DEMCR.TRCENA
        *(volatile uint32_t*)0xE0001000U |= 1U;            // DWT CYCCNTENA
        chBSemInit(&fifo_sem, TRUE);
        chBSemInit(&job_sem, TRUE);
        chThdCreateStatic(tetra_dmo_wa, sizeof(tetra_dmo_wa), NORMALPRIO - 5, dmo_thread_fn, this);
        chThdCreateStatic(tetra_voice_wa, sizeof(tetra_voice_wa), NORMALPRIO - 10, voice_thread_fn, this);
        audio_output.configure(false);
        baseband_thread.start();
    }

    void execute(const buffer_c8_t& buffer) override {
        const uint32_t t0 = cyc();
        const auto d0 = decim_0.execute(buffer, dst_buffer_0);   // 384 kHz
        const auto ch = decim_1.execute(d0, dst_buffer_1);       // 48 kHz
        if (status.retune_seq != retune_seen) {
            retune_seen = status.retune_seq;
            fft_skip = 16; fft_n = 0; fft_acc.fill(0.0f);
            retune_request.store(true, std::memory_order_release);
        }
        if (status.fft_mode) {          // scan: the spectrum only
            spectrum(buffer);
            play_audio(ch.count / 2U);
            report(ch.count);
            return;
        }
        float pw = 0.0f;
        const uint32_t w = fifo_w.load(std::memory_order_relaxed);
        const uint32_t room = FIFO - (w - fifo_r.load(std::memory_order_acquire));
        for (size_t i = 0; i < ch.count; i++) {
            const auto v = ch.p[i];
            pw += (float)v.real() * v.real() + (float)v.imag() * v.imag();
            if (i < room) fifo[(w + i) & (FIFO - 1U)] = v;
        }
        if (ch.count > room) { tetra_dmo_dbg[4] += ch.count - room; status.fifo_lost += ch.count - room; }
        fifo_w.store(w + (ch.count < room ? ch.count : room), std::memory_order_release);
        chBSemSignal(&fifo_sem);
        if (ch.count) power_avg += 0.2f * (pw / ch.count - power_avg);

        play_audio(ch.count / 2U);
        report(ch.count);
        const uint32_t t1 = cyc();
        tetra_dmo_dbg[0]++;
        if (t1 - t0 > tetra_dmo_dbg[1]) tetra_dmo_dbg[1] = t1 - t0;
        if (t1 - t0 > 122000U) tetra_dmo_dbg[2]++;
    }

    void on_message(const Message* const) override {}

    // DMO thread: the queued samples through the burst demodulator and the DMO receiver
    void dmo_thread_run() {
        std::complex<float> iq[64];
        while (true) {
            chBSemWait(&fifo_sem);
            if (retune_request.exchange(false, std::memory_order_acquire)) {
                fifo_r.store(fifo_w.load(std::memory_order_acquire), std::memory_order_release);
                bd.reset();
                bd.set_offset(good_offset);  // the receiver's error, not the search's NCO hops on the last channel
                dmo.reset();
                stop_call();
                continue;
            }
            while (true) {
                const uint32_t r = fifo_r.load(std::memory_order_relaxed);
                uint32_t n = fifo_w.load(std::memory_order_acquire) - r;
                if (!n) break;
                if (n > 64U) n = 64U;
                for (uint32_t i = 0; i < n; i++) {
                    const auto v = fifo[(r + i) & (FIFO - 1U)];
                    iq[i] = std::complex<float>(v.real(), v.imag());
                }
                fifo_r.store(r + n, std::memory_order_release);
                const uint32_t t0 = cyc();
                bd.run(iq, n);
                if (bd.tracking()) good_offset = bd.offset_hz();
                const uint32_t dt = cyc() - t0;
                if (dt > tetra_dmo_dbg[3]) tetra_dmo_dbg[3] = dt;
                if (dt > run_max) run_max = dt;
            }
        }
    }

    void voice_thread_run() {
        while (true) {
            chBSemWait(&job_sem);
            while (job_r.load(std::memory_order_relaxed) != job_w.load(std::memory_order_acquire)) {
                const uint32_t r = job_r.load(std::memory_order_relaxed);
                decode_job(jobs[r % JOBS]);
                job_r.store(r + 1U, std::memory_order_release);
            }
        }
    }

   private:
    static constexpr size_t baseband_fs = 3072000;
    // memory: this object and the baseband thread's 16 KB sample buffer share the M4's heap (about 60 KB)
    static constexpr uint32_t FIFO = 1024U;          // 48 kHz samples (21 ms; the longest search run is ~6 ms)
    static constexpr unsigned RING = 2048U;          // 8 kHz samples (256 ms)
    static constexpr unsigned PREFILL = 1200U;       // 150 ms

    std::array<complex16_t, 512> dst_0{};
    const buffer_c16_t dst_buffer_0{dst_0.data(), dst_0.size()};
    std::array<complex16_t, 512> dst_1{};
    const buffer_c16_t dst_buffer_1{dst_1.data(), dst_1.size()};
    dsp::decimate::FIRC8xR16x24FS4Decim8 decim_0{};
    dsp::decimate::FIRC16xR16x32Decim8 decim_1{};

    // the scan's spectrum uses the sample FIFO's memory (no samples are queued while fft_mode)
    struct Fft { std::array<std::complex<float>, 256> buf; std::array<float, 256> acc; };
    union Shared { complex16_t fifo[FIFO]; Fft fft; Shared() : fifo{} {} } shared{};
    complex16_t* const fifo = shared.fifo;
    std::array<std::complex<float>, 256>& fft_buf = shared.fft.buf;
    std::array<float, 256>& fft_acc = shared.fft.acc;
    std::atomic<uint32_t> fifo_r{0}, fifo_w{0};
    BinarySemaphore fifo_sem{};
    std::atomic<bool> retune_request{false};
    uint32_t retune_seen = 0;
    float power_avg = 0.0f;
    uint32_t run_max = 0;

    dv::TetraBurstDemod bd{};                        // DMO thread
    dv::TetraDmo dmo{};                              // DMO thread
    float perr_avg = 30.0f;
    float good_offset = 0.0f;
    uint8_t playing = 0;
    uint32_t play_talker = 0, play_dst = 0;

    tetra_acelp_state acelp{};
    dv::SpeechTone tone{};
    uint32_t bad_run = 0;
    int16_t ring[RING] = {};
    std::atomic<unsigned> ring_r{0}, ring_w{0};
    std::atomic<bool> ring_reset_request{false};
    unsigned phase3 = 0;
    struct Job { uint8_t bits[432]; bool stolen; bool reset; };
    static constexpr uint32_t JOBS = 4;
    Job jobs[JOBS] = {};
    std::atomic<uint32_t> job_r{0}, job_w{0};
    BinarySemaphore job_sem{};
    bool started = false;
    int16_t hold = 0;
    uint16_t peak = 0;
    AudioOutput audio_output{};
    std::array<int16_t, 32> audio24{};

    tetra_dmo_status_t status{};
    uint32_t since_report = 0;

    unsigned ring_fill() const { return (ring_w.load(std::memory_order_acquire) - ring_r.load(std::memory_order_relaxed)) & (RING - 1U); }

    void stop_call() { playing = 0; play_talker = 0; play_dst = 0; }

    // DMO thread: a burst from the demodulator
    static void on_burst(void* ctx, const dv::TetraBurst& b) {
        auto* self = static_cast<TetraDmoProcessor*>(ctx);
        self->perr_avg += 0.1f * (b.phase_err_deg - self->perr_avg);
        tetra_dmo_dbg[5]++;
        if (!self->dmo.push(b)) {
            if (self->playing && !self->dmo.traffic_on()) self->stop_call();
            return;
        }
        tetra_dmo_dbg[6]++;
        self->on_traffic();
    }

    void on_traffic() {
        if (dmo.call_encrypted()) { stop_call(); return; }
        bool reset = false;
        // a new call or another talker: start the speech decoder afresh
        if (!playing || dmo.talker() != play_talker || dmo.call_dst() != play_dst) {
            playing = 1; play_talker = dmo.talker(); play_dst = dmo.call_dst();
            reset = true;
        }
        const uint32_t w = job_w.load(std::memory_order_relaxed);
        if (w - job_r.load(std::memory_order_acquire) >= JOBS) { tetra_dmo_dbg[7]++; return; }
        Job& j = jobs[w % JOBS];
        std::memcpy(j.bits, dmo.traffic(), 432);
        j.stolen = dmo.stolen();
        j.reset = reset;
        job_w.store(w + 1U, std::memory_order_release);
        chBSemSignal(&job_sem);
    }

    // DMO thread: call events and short data for the M0
    static void on_event(void* ctx, const dv::TetraDmoEvent& e) {
        auto* self = static_cast<TetraDmoProcessor*>(ctx);
        auto& s = self->status;
        if (e.type == dv::TetraDmoEvent::SDS) {
            auto& d = s.sds[s.sds_w & 3U];
            d.from = e.src; d.to = e.dst; d.type = e.sds_type;
            std::memset(d.data, 0, sizeof(d.data));
            if (e.sds_type == 4U) { d.nbits = 16; d.data[0] = (uint8_t)(e.status >> 8); d.data[1] = (uint8_t)e.status; }
            else {
                d.nbits = e.nbits;
                for (unsigned i = 0; i < e.nbits && i < sizeof(d.data) * 8U; i++) if (e.bits[i]) d.data[i >> 3] |= (uint8_t)(0x80U >> (i & 7U));
            }
            __atomic_thread_fence(__ATOMIC_RELEASE);
            s.sds_w++;
            return;
        }
        auto& v = s.ev[s.ev_w & 7U];
        v.type = e.type; v.comm = e.comm; v.group = e.group ? 1U : 0U; v.encrypted = e.encrypted ? 1U : 0U;
        v.dst = e.dst; v.src = e.src;
        __atomic_thread_fence(__ATOMIC_RELEASE);
        s.ev_w++;
        if (e.type == dv::TetraDmoEvent::CALL_END || e.type == dv::TetraDmoEvent::TX_CEASED) self->stop_call();
    }

    // voice thread: one slot -> two speech frames -> 480 samples into the 8 kHz ring
    void decode_job(const Job& j) {
        if (j.reset) {
            bad_run = 0;
            tetra_acelp_reset(&acelp);
            tone.talker();
            ring_reset_request = true;
        }
        uint8_t frames[274], bfi[2];
        dv::tetra_speech_decode(j.bits, j.stolen, frames, bfi);
        status.bad_frames += bfi[0] + bfi[1];
        status.good_frames += 2 - bfi[0] - bfi[1];
        tetra_dmo_dbg[8] += 2 - bfi[0] - bfi[1];
        for (int f = 0; f < 2; f++) {
            int16_t pcm[240];
            if (status.lsp_loaded != 1U) {
                std::memset(pcm, 0, sizeof(pcm));
            } else if (!bfi[f]) {
                tetra_frame_params fp;
                tetra_acelp_unpack(frames + 137 * f, &fp);
                tetra_acelp_decode(&acelp, &fp, pcm);
                bad_run = 0;
            } else {
                // one bad frame concealed at half level, longer runs silent (as in the network mode)
                tetra_acelp_decode(&acelp, nullptr, pcm);
                if (++bad_run > 1U) std::memset(pcm, 0, sizeof(pcm));
                else for (int k = 0; k < 240; k++) pcm[k] = (int16_t)(pcm[k] / 2);
            }
            tone.run(pcm);                                // for the small speaker, every talker as loud
            for (int k = 0; k < 240; k++) {
                const unsigned w = ring_w.load(std::memory_order_relaxed);
                if (((w - ring_r.load(std::memory_order_acquire)) & (RING - 1U)) < RING - 1U) {
                    ring[w] = pcm[k];
                    ring_w.store((w + 1U) & (RING - 1U), std::memory_order_release);
                }
                const uint16_t a = (uint16_t)(pcm[k] < 0 ? -pcm[k] : pcm[k]);
                if (a > peak) peak = a;
            }
        }
    }

    // n samples at 24 kHz from the 8 kHz buffer (polyphase x3, 24-tap low-pass: as the network mode)
    static constexpr float interp_h[24] = {-0.001219f, -0.001940f, 0.004531f, 0.019322f, 0.024417f, -0.008898f,
        -0.079751f, -0.122373f, -0.032926f, 0.236878f, 0.599782f, 0.862174f, 0.862174f, 0.599782f, 0.236878f,
        -0.032926f, -0.122373f, -0.079751f, -0.008898f, 0.024417f, 0.019322f, 0.004531f, -0.001940f, -0.001219f};
    float interp_x[8] = {};

    void play_audio(unsigned n) {
        if (ring_reset_request.exchange(false)) {
            ring_r.store(ring_w.load(std::memory_order_acquire), std::memory_order_release);
            started = false;
        }
        if (!started && ring_fill() >= PREFILL) started = true;
        for (unsigned i = 0; i < n && i < audio24.size(); i++) {
            if (phase3 == 0) {
                if (started && ring_fill() > 0) {
                    const unsigned r = ring_r.load(std::memory_order_relaxed);
                    hold = ring[r];
                    ring_r.store((r + 1U) & (RING - 1U), std::memory_order_release);
                }
                else { hold = 0; started = false; }
                for (int k = 7; k > 0; k--) interp_x[k] = interp_x[k - 1];
                interp_x[0] = hold;
            }
            float y = 0.0f;
            for (int k = 0; k < 8; k++) y += interp_h[3 * k + phase3] * interp_x[k];
            phase3 = (phase3 + 1U) % 3U;
            audio24[i] = (int16_t)(y > 32767.0f ? 32767.0f : (y < -32768.0f ? -32768.0f : y));
        }
        audio_output.write(buffer_s16_t{audio24.data(), n, 24000});
    }

    // the scan's spectrum: one 256-point FFT of each DMA buffer, 64 averaged (43 ms), as the network mode's
    std::array<float, 256> hann{};
    uint32_t fft_skip = 16, fft_n = 0;
    bool fft_ready = false;
    void spectrum(const buffer_c8_t& b) {
        if (fft_skip) { fft_skip--; return; }
        if (b.count < 256) return;
        if (hann[128] == 0.0f) {   // Hann window; cos(2 pi i / 256) by rotation (no libm)
            float cr = 1.0f, sr = 0.0f;
            const float cs = 0.99969882f, sn = 0.02454123f;
            for (int i = 0; i < 256; i++) {
                hann[i] = 0.5f - 0.5f * cr;
                const float t = cr * cs - sr * sn;
                sr = sr * cs + cr * sn;
                cr = t;
            }
        }
        for (size_t i = 0; i < 256; i++) {
            const size_t r = __RBIT(i) >> 24;
            fft_buf[r] = {b.p[i].real() * hann[i], b.p[i].imag() * hann[i]};
        }
        fft_c_preswapped(fft_buf, 0, 8);
        for (size_t i = 0; i < 256; i++) {
            const auto v = fft_buf[(i + 128) & 255];      // shifted: index 128 = DC
            fft_acc[i] += v.real() * v.real() + v.imag() * v.imag();
        }
        if (++fft_n < 64) return;
        for (size_t i = 0; i < 256; i++) { status.fft_bins[i] = fft_acc[i] / 64.0f; fft_acc[i] = 0.0f; }
        fft_n = 0;
        status.fft_retune = retune_seen;
        status.fft_seq++;
        fft_ready = true;            // reported at once: the scan waits for it
    }

    void report(size_t samples48) {
        since_report += samples48;
        if (fft_ready) { fft_ready = false; since_report = 48000U / 5U; }
        if (since_report < 48000U / 5U) return;
        since_report = 0;
        status.seq++;
        status.afc_hz = (int32_t)bd.offset_hz();
        status.tracking = bd.tracking() ? 1U : 0U;
        {
            const int q = 100 - ((int)perr_avg - 3) * 4;
            status.quality = (uint8_t)(!bd.tracking() ? 0 : q > 100 ? 100 : q < 0 ? 0 : q);
        }
        status.bursts = bd.bursts();
        status.crc_good = dmo.crc_good(); status.crc_bad = dmo.crc_bad(); status.traffic_slots = dmo.traffic_slots();
        status.cpu_max_us = run_max / 204U; run_max = 0;     // M4 at 204 MHz
        status.in_call = dmo.in_call() ? 1U : 0U;
        status.traffic = dmo.traffic_on() ? 1U : 0U;
        status.playing = playing;
        status.group = dmo.call_group() ? 1U : 0U;
        status.encrypted = dmo.call_encrypted() ? 1U : 0U;
        status.comm = dmo.comm();
        status.relay = dmo.relay();
        status.dst = dmo.call_dst();
        status.talker = dmo.talker();
        status.mni = dmo.mni();
        status.tn = (uint8_t)dmo.tn(); status.fn = (uint8_t)dmo.fn();
        status.sync_dmo = dmo.sync_dmo(); status.sync_tmo = dmo.sync_tmo();
        status.audio_level = peak; peak = 0;
        {
            float p = power_avg > 1e-3f ? power_avg : 1e-3f;
            union { float f; uint32_t u; } v{p};
            const float e = (float)((int)((v.u >> 23) & 0xFFU) - 127);
            v.u = (v.u & 0x007FFFFFU) | 0x3F800000U;
            const float m = v.f;
            const float l2 = e + (-0.34484843f * m + 2.02466578f) * m - 0.67487759f;
            status.power_db10 = (int16_t)((l2 - 31.0f) * 30.103f);
        }
        const FIFODataMessage message{reinterpret_cast<const int8_t*>(&status)};
        shared_memory.application_queue.push(message);
    }

    /* NB: Threads should be the last members in the class definition. */
    BasebandThread baseband_thread{baseband_fs, this, baseband::Direction::Receive, false};
    RSSIThread rssi_thread{};
};

static msg_t dmo_thread_fn(void* arg) {
    static_cast<TetraDmoProcessor*>(arg)->dmo_thread_run();
    return 0;
}
static msg_t voice_thread_fn(void* arg) {
    static_cast<TetraDmoProcessor*>(arg)->voice_thread_run();
    return 0;
}

static_assert(sizeof(TetraDmoProcessor) <= 46U * 1024U, "the M4 heap also holds the baseband thread's 16 KB buffer");

int main() {
    audio::dma::init_audio_out();
    EventDispatcher event_dispatcher{std::make_unique<TetraDmoProcessor>()};
    event_dispatcher.run();
    return 0;
}
