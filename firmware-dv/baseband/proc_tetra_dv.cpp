// Tetra DV baseband (M4): TETRA downlink receiver with voice.
//   I/Q 3.072 MS/s -> Mayhem's TETRA channel filters (384 kHz, 48 kHz) -> dv::TetraDemod (pi/4-DQPSK) ->
//   dv::TetraTraffic (bursts, BSCH time and cell, AACH, TCH/S) -> dv::tetra_speech_decode (EN 300 395-2) ->
//   mbelib-neo ACELP -> 8 kHz jitter buffer -> x3 interpolation (24-tap low-pass FIR) -> audio DMA (24 kHz).
//   Signalling blocks (SCH/F, SCH/HD, STCH) -> dv::TetraMac in the voice thread -> usage marker -> group (GSSI).
// Plays the first clear call it finds (of the group chosen on the M0, if any), until it has been silent for 1.5 s.
// The ACELP LSP codebooks are not in the image: the M0 copies them from the SD card (tetra_status.hpp). Status for the user interface five
// times a second (tetra_dv_status_t in a FIFODataMessage).
// SPDX-License-Identifier: GPL-3.0-or-later

#include "baseband_processor.hpp"
#include "baseband_thread.hpp"
#include "dsp_decimate.hpp"
#include "dsp_fir_taps.hpp"
#include "audio_dma.hpp"
#include "event_m4.hpp"
#include "message.hpp"
#include "portapack_shared_memory.hpp"

#define DV_ZERO
#include "tetra_demod.hpp"
#define TETRA_CYC() (*(volatile uint32_t*)0xE0001004U)
#include "tetra_voice.hpp"
#include "tetra_speech.hpp"
#include "tetra_tone.hpp"
#include "tetra_mac.hpp"
#include "tetra_dual.hpp"
#include "tetra_status.hpp"
#include "dsp_fft.hpp"

extern "C" {
#include "tetra_acelp.h"
extern int16_t tetra_lsp_cb1[256][3];
extern int16_t tetra_lsp_cb2[512][3];
extern int16_t tetra_lsp_cb3[512][4];
extern uint8_t tetra_tea_ram[6][256];
extern int16_t tetra_gain_cb[64][2];
}

// Test stages (cmake -DDV_TETRA_FLAGS=-DTETRA_DV_STAGE=n): 1 = bursts, BSCH, AACH only; 2 = + speech channel
// decoding; 3 = + ACELP and audio (default)
#ifndef TETRA_DV_STAGE
#define TETRA_DV_STAGE 3
#endif

#include <array>
#include <atomic>
#include <complex>
#include <cstdint>
#include <cstring>
#include <cmath>

// Debug counters at a fixed symbol (read from the USB shell with read_memory; address from the .map):
//  [0] execute calls  [7] dropped voice jobs
extern "C" {
// high pass 330 Hz, +4 dB at 1.1 kHz, -3 dB above 2.8 kHz (chosen by ear on the H2's speaker)
float tetra_tone_eq[15] __attribute__((used)) = {0.847540f, -1.695081f, 0.847540f, -1.666292f, 0.723869f, 1.176288f, -0.907407f, 0.220910f, -0.907407f, 0.397197f, 0.897467f, 0.746392f, 0.266145f, 0.660332f, 0.249672f};
}
extern "C" { volatile uint32_t tetra_dv_dbg[20] __attribute__((used)); }

// The speech decoding (channel decoder + ACELP, a few ms per slot) runs in its own thread below the baseband
// thread's priority, so the sample stream is never held up (a missed DMA buffer breaks the burst cadence).
WORKING_AREA(tetra_voice_wa, 4096);
static msg_t voice_thread_fn(void* arg);

class TetraDvProcessor : public BasebandProcessor {
   public:
    // the members without an initial value start at 0: here in one go (each one's own code took 1 KB of the image).
    // The file is built with -flifetime-dse=1, or the compiler takes these zeros for unused
    static void* operator new(size_t n) { void* p = chHeapAlloc(NULL, n); if (!p) chDbgPanic("mem"); std::memset(p, 0, n); return p; }
    static void operator delete(void* p) { chHeapFree(p); }
    TetraDvProcessor() {
        decim_0.configure(taps_25k0_tetra_decim_0.taps);
        decim_1.configure(taps_25k0_tetra_decim_1.taps);
        decim_1c.configure(taps_25k0_tetra_decim_1.taps);
        demod.init();
        tetra_acelp_reset(&acelp);
        status.magic = TETRA_DV_MAGIC;
        status.lsp_cb[0] = &tetra_lsp_cb1[0][0];
        status.lsp_cb[1] = &tetra_lsp_cb2[0][0];
        status.lsp_cb[2] = &tetra_lsp_cb3[0][0];
        status.gain_cb = &tetra_gain_cb[0][0];
#if !TETRA_DV_NO_TEA
        status.tea_tab = &tetra_tea_ram[0][0];
#endif
        traffic.set_signalling(&TetraDvProcessor::on_signalling, this);
        traffic.set_defer_bsch(true);
        traffic.set_known(gssi_of);
        mac.set_sink(&TetraDvProcessor::on_resource, this);
        mac.set_sds_sink(&TetraDvProcessor::on_sds, this);
        *(volatile uint32_t*)0xE000EDFCU |= 1U << 24;      // CoreDebug DEMCR.TRCENA
        *(volatile uint32_t*)0xE0001000U |= 1U;            // DWT CYCCNTENA
        chBSemInit(&job_sem, TRUE);
        chThdCreateStatic(tetra_voice_wa, sizeof(tetra_voice_wa), NORMALPRIO - 10, voice_thread_fn, this);
#if TETRA_DV_STAGE >= 3
#endif
        baseband_thread.start();
    }

    void execute(const buffer_c8_t& buffer) override {
        // a new frequency from the cell search: start over (cadence, time, cell, call)
        if (status.retune_seq != retune_seen) {
            retune_seen = status.retune_seq;
            fft_skip = 16; fft_n = 0; fft_acc.fill(0.0f);
            const uint8_t want = status.dual;
            if (want && status.retune_keep_cell && (dual || traffic.time_valid())) {
                // the control carrier's receiver goes on as it is; the call's starts with its cadence and time (a
                // cell's carriers have their slots together)
                if (!dual) { demod_c = demod; traffic_c = traffic; }
                demod = demod_c; traffic = traffic_c;
                traffic.same_cell();
                if (!dual) traffic_c.same_cell(true);
                demod.retune();
                dual = want;
                xlat.configure(taps_25k0_tetra_decim_0.taps.data(), 768000.0f + (float)status.dual_off, (float)baseband_fs);
            } else if (dual && status.retune_keep_cell && !want && traffic_c.time_valid()) {
                demod = demod_c; traffic = traffic_c;        // back on the control carrier, never left
                traffic.same_cell();
                dual = 0;
            } else {
                traffic.reset(status.retune_keep_cell != 0U);
                demod.retune();
                dual = 0;
            }
            if (!status.retune_keep_cell) { cell_gen = cell_gen + 1U; std::memset(air_of, 0, sizeof(air_of)); }
            playing = 0;
            std::memset(gssi_of, 0, sizeof(gssi_of));
            std::memset(party_of, 0, sizeof(party_of));
            std::memset(enc_of, 0, sizeof(enc_of));
            std::memset(priv_of, 0, sizeof(priv_of));
            if (status.follow_um >= 4U) {
                const uint8_t fu = status.follow_um & 63U;
                gssi_of[fu] = status.follow_gssi;
                if (status.follow_a) { priv_of[fu] = 1U; priv_a[fu] = status.follow_a; priv_b[fu] = status.follow_gssi; }
            }
            sysinfo_at_retune = mac.sysinfo_count();
            nwrk_at_retune = mac.nwrk_count();
            retune_guard = 24000U;   // 0.5 s at 48 kHz
        }
        // two carriers: whose this block is, by the control one's timeslot
        unsigned plan = dv::DUAL_VOICE;
        if (dual) {
            uint32_t tn;
            // a copy of the call's has its signalling function: each block says whose it is (from_control)
            dv::tetra_dual_keep(traffic_c, traffic);
            const uint32_t pos = traffic_c.position(tn);
            plan = dv::tetra_dual_plan(tn, pos, status.dual_ts);
            if (plan & dv::DUAL_CONTROL) {
                status.ctrl_blocks++;
                from_control = true;
                receive(traffic_c, demod_c, decim_1c, buffer, dual == 1U);
                from_control = false;
            } else traffic_c.skip(24);
        }
        // the old frequency's samples and signalling still in the pipeline: its SYSINFO would send the M0 back there
        if (retune_guard) {
            retune_guard = retune_guard > CH ? retune_guard - CH : 0U;
            sysinfo_at_retune = mac.sysinfo_count();
            nwrk_at_retune = mac.nwrk_count();
        }
        if (status.fft_mode) {          // cell search: the spectrum only
            spectrum(buffer);
#if TETRA_DV_STAGE >= 3
            play_audio(CH / 2U);
#endif
            report(CH);
            return;
        }
        if (plan & dv::DUAL_VOICE) receive(traffic, demod, decim_1, buffer, dual == 2U);
        else traffic.skip(24);
        {
            uint8_t a[120];
            uint32_t slot;
            if (traffic.take_bsch(a, slot)) {
                const uint32_t w = job_w.load(std::memory_order_relaxed);
                if (w - job_r.load(std::memory_order_acquire) < JOBS - 2U) {
                    Job& j = jobs[w % JOBS];
                    std::memcpy(j.bits, a, 120);
                    j.kind = JOB_BSCH; j.gen = (uint8_t)retune_seen; j.slot = slot; j.nsig = (uint16_t)retune_seen;
                    job_w.store(w + 1U, std::memory_order_release);
                    chBSemSignal(&job_sem);
                }
            }
            if (bsch_res_ready.load(std::memory_order_acquire)) {
                if (bsch_res_retune == (uint16_t)retune_seen) traffic.apply_bsch(bsch_res_slot, bsch_res);
                bsch_res_ready.store(false, std::memory_order_release);
            }
        }
        // a call ends after 1.5 s (~106 slots) without its traffic
        if (playing && traffic.bursts() - last_call_burst > 106U) playing = 0;
        // the group chosen on the M0 changed: leave a call of another group
        if (playing && !call_wanted(marker)) playing = 0;

#if TETRA_DV_STAGE >= 3
        play_audio(CH / 2U);
#endif
        report(CH);
        tetra_dv_dbg[0]++;
    }

    void on_message(const Message* const) override {}

   private:
    static constexpr size_t baseband_fs = 3072000;
    static constexpr uint32_t CH = 32U;              // samples of a block at 48 kHz

    // a block on one of the carriers: channel filters, demodulator, bursts. xl: the one away from the tuned place
    __attribute__((noinline)) void receive(dv::TetraTraffic& tr, dv::TetraDemod& dem, dsp::decimate::FIRC16xR16x32Decim8& dec,
                                           const buffer_c8_t& buffer, bool xl) {
        if (xl) xlat.run(reinterpret_cast<const int8_t*>(buffer.p), buffer.count, reinterpret_cast<int16_t*>(dst_0.data()));
        else decim_0.execute(buffer, dst_buffer_0);          // 384 kHz
        const auto ch = dec.execute(buffer_c16_t{dst_0.data(), 256, baseband_fs / 8}, dst_buffer_1);       // 48 kHz
        float pw = 0.0f;
        for (size_t i = 0; i < CH; i++) {
            iq[i] = std::complex<float>(ch.p[i].real(), ch.p[i].imag());
            pw += iq[i].real() * iq[i].real() + iq[i].imag() * iq[i].imag();
        }
        const bool control = from_control;
        if (!control) {
            power_avg += 0.2f * (pw * (xl ? 4.0f / CH : 1.0f / CH) - power_avg);   // XlatDecim8: half the level
            status.chan_power = power_avg;
        }
        const unsigned n = dem.run(iq.data(), CH, dibits.data());
        for (unsigned i = 0; i < 2U * n; i++)
            if (tr.push(dv::tetra_soft_bit(dibits[i >> 1], i & 1U)) && !control) on_traffic();
    }
    static constexpr unsigned RING = 4096U;          // 8 kHz samples (512 ms)
    static constexpr unsigned PREFILL = 1440U;       // 180 ms

    std::array<complex16_t, 512> dst_0{};
    const buffer_c16_t dst_buffer_0{dst_0.data(), dst_0.size()};
    std::array<complex16_t, 512> dst_1{};
    const buffer_c16_t dst_buffer_1{dst_1.data(), dst_1.size()};
    dsp::decimate::FIRC8xR16x24FS4Decim8 decim_0{};
    dsp::decimate::FIRC16xR16x32Decim8 decim_1{};
    dv::TetraDemod demod;
    dv::TetraTraffic traffic;
    // the control carrier's, while a call is followed on another one (tetra_dual.hpp)
    // (raw memory: always copied from the other ones before use)
    alignas(8) uint8_t demod_c_mem[sizeof(dv::TetraDemod)];
    alignas(8) uint8_t traffic_c_mem[sizeof(dv::TetraTraffic)];
    dv::TetraDemod& demod_c = *reinterpret_cast<dv::TetraDemod*>(demod_c_mem);
    dv::TetraTraffic& traffic_c = *reinterpret_cast<dv::TetraTraffic*>(traffic_c_mem);
    dsp::decimate::FIRC16xR16x32Decim8 decim_1c{};
    dv::XlatDecim8 xlat{};
    uint8_t dual;
    bool from_control;                       // the block being received is the control carrier's
    bool job_control;                        // voice thread: the signalling being read is
    dv::TetraMac mac;                              // voice thread only
    uint32_t gssi_of[64];                       // usage marker -> group, from MAC-RESOURCE type 110
    uint32_t party_of[64];                      // usage marker -> who talks
    uint8_t enc_of[64];                         // usage marker -> end-to-end encrypted call (or data)
    uint8_t air_of[64];                         // usage marker -> air interface encrypted, decrypted with a key
    // the user's keys (from the M0's), and the one of this cell
    tetra_key_t keys[tetra_dv_status_t::KEYS];
    uint16_t key_mcc[tetra_dv_status_t::KEYS], key_mnc[tetra_dv_status_t::KEYS];
    uint32_t keys_seen;
    const tetra_key_t* cell_key() {
#if TETRA_DV_NO_TEA
        return nullptr;
#endif
        if (!status.lsp_loaded) return nullptr;                  // nor the ciphers' tables yet
        if (status.keys_seq != keys_seen) {
            keys_seen = status.keys_seq;
            mac.forget_key();
            for (int i = 0; i < tetra_dv_status_t::KEYS; i++) {
                uint8_t ck[10];
                for (int b = 0; b < 10; b++) ck[b] = status.keys[i].ck[b];
                const uint8_t a = status.keys[i].alg;
                tetra_key_set(&keys[i], a == 1U ? TETRA_TEA1 : a == 2U ? TETRA_TEA2 : a == 3U ? TETRA_TEA3 : TETRA_TEA_NONE, ck);
                key_mcc[i] = status.keys[i].mcc; key_mnc[i] = status.keys[i].mnc;
            }
        }
        if (!status.mcc && !status.mnc) return nullptr;
        for (int i = 0; i < tetra_dv_status_t::KEYS; i++)
            if (keys[i].alg != TETRA_TEA_NONE && key_mcc[i] == status.mcc && key_mnc[i] == status.mnc) return &keys[i];
        return nullptr;
    }
    uint8_t priv_of[64];                        // usage marker -> private call: priv_a calls priv_b
    uint32_t priv_a[64], priv_b[64];
    struct PendingPriv { uint16_t call_id; uint32_t called, calling; uint8_t data; };
    PendingPriv pend[4];
    uint32_t pend_w;
    uint32_t retune_seen;
    volatile uint8_t cell_gen;                   // changes with each change of cell
    uint8_t cell_seen, gen_seen;             // voice thread: the ones the signalling decoder is at
    uint32_t both_stolen_at;                     // voice thread: the slot whose two halves were signalling
    uint32_t sysinfo_at_retune, nwrk_at_retune, retune_guard;
    float power_avg;

    // the groups chosen on the M0 (none = any clear call)
    uint32_t filter_at(int i) const { return i < 8 ? status.filter_gssi[i] : status.filter_more[i - 8]; }
    bool group_wanted(uint32_t g) const {
        bool any = false;
        for (int i = 0; i < tetra_dv_status_t::FILTERS; i++) {
            const uint32_t f = filter_at(i);
            if (f == 0U) continue;
            any = true;
            if (f == g) return true;
        }
        return !any;
    }
    bool is_member(uint32_t ssi) const {
        if (!ssi) return false;
        for (int i = 0; i < 32; i++) if (status.members[i] == ssi) return true;
        return false;
    }
    // a call to play: a chosen group, or a private call as AJUSTES says
    bool call_wanted(uint8_t m) const {
        m &= 63U;
        if (status.follow_um >= 4U && m == (status.follow_um & 63U)) return true;   // the M0 chose it already
        if (!priv_of[m]) return group_wanted(gssi_of[m]);
        if (status.priv_mode == 0U) return false;
        if (status.priv_mode == 2U) return true;
        bool any = false;
        for (int i = 0; i < tetra_dv_status_t::FILTERS; i++) any |= filter_at(i) != 0U;
        return !any || is_member(priv_a[m]) || is_member(priv_b[m]);
    }
    std::array<std::complex<float>, 64> iq{};
    std::array<uint8_t, 32> dibits{};

    tetra_acelp_state acelp;
    dv::SpeechTone tone;
    uint32_t bad_run;                            // consecutive bad speech frames (voice thread)
    uint32_t last_voice_burst;                   // when the last speech timeslot came (burst count)
    bool good_seen, in_speech;       // a good frame since the decoder started afresh; a bad run in speech
    uint8_t playing, marker, call_tn;
    uint32_t last_call_burst;
    uint8_t markers[8];
    uint32_t marker_seen[8];

    int16_t ring[RING];
    std::atomic<unsigned> ring_r{0}, ring_w{0};
    std::atomic<bool> ring_reset_request{false};
    unsigned phase3;

    enum : uint8_t { JOB_VOICE = 0, JOB_SIG = 1, JOB_BSCH = 2 };
    struct Job { uint8_t bits[432]; uint8_t kind; bool stolen; bool reset; bool control; bool guess; uint8_t gen; uint16_t nsig; uint8_t tn, fn, mn, half; uint32_t slot; };
    // the BSCH check decoded by the voice thread, applied by the baseband thread
    dv::TetraTraffic::BschInfo bsch_res{};
    uint32_t bsch_res_slot, bsch_res_retune;
    std::atomic<bool> bsch_res_ready{false};
    uint16_t bsch_surv[80];
    static constexpr uint32_t JOBS = 8;
    Job jobs[JOBS];
    std::atomic<uint32_t> job_r{0}, job_w{0};
    BinarySemaphore job_sem{};
    bool started;
    int16_t hold;
    uint16_t peak;

    std::array<int16_t, 32> audio24{};
    unsigned audio_n;                            // samples in it: written to the codec's DMA when full

    tetra_dv_status_t status;
    uint32_t since_report;
    uint32_t dropped_slots;

    unsigned ring_fill() const { return (ring_w.load(std::memory_order_acquire) - ring_r.load(std::memory_order_relaxed)) & (RING - 1U); }

    void note_marker(uint8_t m) {
        const uint32_t now = traffic.bursts();
        int slot = -1, oldest = 0;
        for (int i = 0; i < 8; i++) {
            if (markers[i] == m) { slot = i; break; }
            if (marker_seen[i] < marker_seen[oldest]) oldest = i;
        }
        if (slot < 0) slot = oldest;
        markers[slot] = m;
        marker_seen[slot] = now;
    }

    // baseband thread: a signalling block for the voice thread (dropped when it is behind)
    static bool on_signalling(void* ctx, const uint8_t* t5, unsigned n, uint8_t tn, uint8_t fn, uint8_t mn, uint8_t half) {
        auto* self = static_cast<TetraDvProcessor*>(ctx);
        const uint32_t w = self->job_w.load(std::memory_order_relaxed);
        // keep two places free for voice
        if (w - self->job_r.load(std::memory_order_acquire) >= JOBS - 2U) { self->status.sig_dropped++; return false; }
        Job& j = self->jobs[w % JOBS];
        // a stolen slot: its second half too, in case the first says it is also signalling
        const dv::TetraTraffic& tr = self->from_control ? self->traffic_c : self->traffic;
        j.control = self->from_control;
        j.stolen = tr.in_stch(); j.guess = tr.guess();
        std::memcpy(j.bits, t5, j.stolen ? 432U : n);
        j.slot = tr.bursts(); j.gen = (uint8_t)self->retune_seen;
        j.kind = JOB_SIG; j.nsig = (uint16_t)n; j.tn = tn; j.fn = fn; j.mn = mn; j.half = half;
        self->job_w.store(w + 1U, std::memory_order_release);
        chBSemSignal(&self->job_sem);
        return false;
    }

    // voice thread: a MAC-RESOURCE header; "SSI + usage marker" in clear binds the marker to the group
    // D-SETUP: the call's group, calling party and encryption; D-TX-GRANTED: who talks now
    static void on_resource(void* ctx, const dv::TetraResource& r) {
        auto* self = static_cast<TetraDvProcessor*>(ctx);
        // while a call is followed on another carrier, the control one's: only the group calls it announces, for the M0.
        // Its usage markers are not this carrier's
        if (self->job_control) {
            const bool data = (r.basic_service >> 5) != 0U;
            if (r.cmce == dv::CMCE_D_SETUP && r.addr_type == 6U && r.has_alloc && !r.alloc_unread && (r.up_down & 1U) && r.timeslots &&
                ((r.basic_service >> 2) & 3U) != 0U && (r.enc_mode == 0U || r.air_dec)) {
                self->status.alloc_hz = self->mac.carrier_hz(r.carrier);
                self->status.alloc_gssi = r.ssi;
                self->status.alloc_um = r.usage_marker;
                self->status.alloc_ts = r.timeslots;
                self->status.alloc_enc = ((r.basic_service & 0x10U) || data) ? 1U : 0U;
                self->status.alloc_priv = 0; self->status.alloc_a = 0;
                self->status.alloc_seq++;
            }
            return;
        }
        // air interface encryption: the address stays clear; without the key such a call's speech cannot be decoded
        // (not played, shown as encrypted). With it (decrypted, air_dec) it is read as a clear one and its speech
        // decrypted. A usage marker's traffic is encrypted as its last MAC-RESOURCE (EN 300 392-7 6.7.1.3)
        if (r.addr_type == 6U && r.usage_marker >= 4U) self->air_of[r.usage_marker & 63U] = r.enc_mode != 0U ? 1U : 0U;
        if (r.enc_mode != 0U && !r.air_dec) {
            if (r.addr_type == 6U && r.usage_marker >= 4U) self->enc_of[r.usage_marker & 63U] = 3U;
            return;
        }
        if (r.addr_type == 6U && r.usage_marker >= 4U && self->enc_of[r.usage_marker & 63U] == 3U)
            self->enc_of[r.usage_marker & 63U] = 0U;   // decrypted now (a key put in, or judged right again)
        const bool um = r.addr_type == 6U && r.usage_marker >= 4U;
        const uint8_t u = r.usage_marker & 63U;
        // the usage marker's group (or called party): set by a D-SETUP only. The network also addresses the caller
        // with the same marker (D-CONNECT, D-TX-GRANTED to its individual SSI): that is not the call's group. A
        // resource without a CMCE PDU binds a marker not known yet.
        if (um && (r.cmce == dv::CMCE_D_SETUP || (r.cmce == dv::CMCE_NONE && !self->gssi_of[u]))) {
            if (self->gssi_of[u] != r.ssi) { self->party_of[u] = 0; self->enc_of[u] = 0; self->priv_of[u] = 0; }
            self->gssi_of[u] = r.ssi;
        }
        // basic service information: circuit mode type (0 = speech), end-to-end encryption, communication type
        // (0 = point to point)
        const bool any_setup = r.cmce == dv::CMCE_D_SETUP;   // clear, or decrypted
        const bool setup = any_setup && um;
        const bool p2p = any_setup && ((r.basic_service >> 2) & 3U) == 0U;
        const bool data = any_setup && (r.basic_service >> 5) != 0U;
        // a private call set up in two steps: D-SETUP to the called party's SSI alone (it rings, no channel yet),
        // then D-CONNECT / D-CONNECT-ACK with the channel (usage marker), matched by the call identifier
        if (any_setup && p2p && !um) {
            auto& pc = self->pend[self->pend_w++ % 4U];
            pc = {r.call_id, r.ssi, r.party, (uint8_t)(data ? 1U : 0U)};
            self->status.priv_last_a = r.party; self->status.priv_last_b = r.ssi;
            self->status.priv_last_data = data ? 1U : 0U;
            self->status.priv_seen++;
        }
        if (um && (r.cmce == dv::CMCE_D_CONNECT || r.cmce == 3U || r.cmce == dv::CMCE_D_TX_GRANTED) && !self->priv_of[u])
            for (auto& pc : self->pend)
                if (pc.called && pc.call_id == r.call_id) {
                    self->priv_of[u] = 1U;
                    self->priv_a[u] = pc.calling; self->priv_b[u] = pc.called;
                    self->gssi_of[u] = pc.called;
                    self->enc_of[u] = pc.data ? 2U : 0U;
                    pc.called = 0;
                }
        if (setup) {
            self->priv_of[u] = p2p ? 1U : 0U;
            if (p2p) {
                for (auto& pc : self->pend) if (pc.call_id == r.call_id) pc.called = 0;   // set up here already
                self->priv_b[u] = r.ssi;
                self->priv_a[u] = r.party;
                self->status.priv_last_a = r.party;
                self->status.priv_last_b = r.ssi;
                self->status.priv_last_data = data ? 1U : 0U;
                self->status.priv_seen++;
            }
        }
        // a group call's channel: for the M0 to follow it to another carrier
        if (um && r.has_alloc && !r.alloc_unread && (r.up_down & 1U) && r.timeslots &&
            (r.cmce == dv::CMCE_D_SETUP || r.cmce == dv::CMCE_D_CONNECT)) {
            self->status.alloc_hz = self->mac.carrier_hz(r.carrier);
            self->status.alloc_gssi = self->gssi_of[u] ? self->gssi_of[u] : r.ssi;
            self->status.alloc_um = r.usage_marker;
            self->status.alloc_ts = r.timeslots;
            // 0 said to be clear, 1 not to be heard, 2 nothing says it is encrypted (a D-CONNECT)
            const bool enc = setup ? (r.basic_service & 0x10U) || data : self->enc_of[u] != 0U;
            self->status.alloc_enc = enc ? 1U : (setup || r.air_dec) ? 0U : 2U;
            self->status.alloc_priv = self->priv_of[u];
            self->status.alloc_a = self->priv_of[u] ? self->priv_a[u] : 0U;
            if (self->priv_of[u]) self->status.alloc_gssi = self->priv_b[u];
            self->status.alloc_seq++;
        }
        if (r.cmce == dv::CMCE_D_SETUP && um) {
            // not played: 1 end-to-end encrypted, 2 a data call (3: air interface encrypted, above)
            self->enc_of[r.usage_marker] = (r.basic_service & 0x10U) ? 1U : data ? 2U : 0U;
            if (r.party) self->party_of[r.usage_marker] = r.party;
        } else if (r.cmce == dv::CMCE_D_TX_GRANTED && r.party) {
            if (um) self->party_of[r.usage_marker] = r.party;
            else if (r.addr_type == 1U)
                for (int m = 4; m < 64; m++) if (self->gssi_of[m] == r.ssi) self->party_of[m] = r.party;
        }
    }

    // voice thread: a short data / status message for the M0 (packed MSB first, 384 bits at most)
    static void on_sds(void* ctx, uint32_t from, uint32_t to, uint8_t type, const uint8_t* bits, unsigned n) {
        auto* self = static_cast<TetraDvProcessor*>(ctx);
        auto& e = self->status.sds[self->status.sds_w & 3U];
        e.from = from; e.to = to; e.type = type; e.nbits = (uint16_t)n;
        std::memset(e.data, 0, sizeof(e.data));
        for (unsigned i = 0; i < n && i < sizeof(e.data) * 8U; i++) if (bits[i]) e.data[i >> 3] |= (uint8_t)(0x80U >> (i & 7U));
        __atomic_thread_fence(__ATOMIC_RELEASE);
        self->status.sds_w++;
    }

    void on_traffic() {
        const uint8_t m = traffic.usage_marker();
        note_marker(m);
        bool reset = false;
        if (!playing) {                                  // follow a new call (of the chosen group)
            if (!call_wanted(m) || enc_of[m & 63U]) return;   // chosen groups (or private), in clear
            if (status.follow_um >= 4U && m != status.follow_um) return;      // following a call: that one only
            playing = 1;
            marker = m;
            call_tn = traffic.traffic_tn();
            reset = true;
        }
        if (m != marker) return;
        last_call_burst = traffic.bursts();
#if TETRA_DV_STAGE >= 2
        // hand the slot to the voice thread (drop it if the thread is 4 slots behind)
        const uint32_t w = job_w.load(std::memory_order_relaxed);
        if (w - job_r.load(std::memory_order_acquire) >= JOBS) { dropped_slots++; tetra_dv_dbg[7]++; return; }
        Job& j = jobs[w % JOBS];
        std::memcpy(j.bits, traffic.traffic(), 432);
        j.kind = JOB_VOICE; j.control = false; j.gen = (uint8_t)retune_seen;
        j.stolen = traffic.stolen();
        j.tn = traffic.traffic_tn(); j.fn = traffic.traffic_fn(); j.mn = traffic.traffic_mn();
        j.nsig = air_of[m & 63U];                    // its speech is to be decrypted
        j.slot = traffic.bursts();
        j.reset = reset;
        job_w.store(w + 1U, std::memory_order_release);
        chBSemSignal(&job_sem);
#endif
    }

    // voice thread: one slot -> two speech frames -> 480 samples into the 8 kHz ring
    void decode_job(const Job& j) {
        if (j.gen != (uint8_t)status.retune_seq) return;     // of the frequency before: not this cell's calls
        if (j.kind == JOB_BSCH) {
            if (bsch_res_ready.load(std::memory_order_acquire)) return;
            if (!dv::TetraTraffic::decode_bsch(j.bits, bsch_surv, bsch_res)) return;
            bsch_res_slot = j.slot;
            bsch_res_retune = j.nsig;
            bsch_res_ready.store(true, std::memory_order_release);
            return;
        }
        if (j.gen != gen_seen) {
            const uint8_t c = cell_gen;
            mac.retuned(c != cell_seen);
            gen_seen = j.gen; cell_seen = c;
        }
        job_control = j.control;
        mac.set_key(cell_key(), status.colour_code, j.control ? status.dual_ctrl_hz : status.rx_hz);
        if (j.kind == JOB_SIG) {
            const uint32_t bad = mac.crc_bad();
            if (mac.block(j.bits, j.nsig, j.tn, j.fn, j.mn, j.half) && j.stolen && mac.second_half_stolen()) {
                both_stolen_at = j.slot;
                mac.block(j.bits + 216, 216, j.tn, j.fn, j.mn, 1);
            }
            if (j.guess && mac.crc_bad() != bad) mac.forgive();
            status.sig_good = mac.crc_good();
            status.sig_bad = mac.crc_bad();
            status.decrypted = mac.decrypted();
            status.key_state = !cell_key() ? 0U : mac.key_wrong() ? 2U : 1U;
            return;
        }
        if (j.reset) ring_reset_request = true;
        // a new call, or 250 ms (about 18 bursts) without speech (someone else talks, or the same again): the decoder
        // afresh, and nothing plays before its first good frame. Concealing a bad one from the decoder's last state
        // replayed the end of the over before, an echo after the pause (as M17Forge, core/tetra/tetra_rx.c speak)
        if (j.reset || j.slot - last_voice_burst > 18U) {
            bad_run = 0;
            good_seen = false;
            tetra_acelp_reset(&acelp);
            tone.talker();
        }
        last_voice_burst = j.slot;
        uint8_t frames[274], bfi[2];
        dv::tetra_speech_decode(j.bits, j.stolen, frames, bfi);
        // both halves signalling: no speech there (its 4-bit CRC let one in 16 through, a burst of noise)
        if (j.stolen && j.slot == both_stolen_at) bfi[1] = 1;
        // air interface encryption: the speech frames' bits with the timeslot's key stream (as M17Forge's
        // tetra_speech_decrypt: frame f from key stream bit 137 f, a stolen slot's second frame from bit 216)
        if (j.nsig) {
            const uint8_t* ks = mac.slot_keystream(j.tn, j.fn, j.mn);
            if (ks) {
                for (unsigned f = j.stolen ? 1U : 0U; f < 2U; f++)
                    for (unsigned i = 0, k = j.stolen ? 216U : f * 137U; i < 137U; i++, k++)
                        frames[f * 137U + i] ^= (uint8_t)((ks[k >> 3] >> (7U - (k & 7U))) & 1U);
                status.dec_slots++;
            } else {
                bfi[0] = bfi[1] = 1;                  // no key stream (key wrong, time not known yet): not played as noise
            }
        }
        status.bad_frames += bfi[0] + bfi[1];
        status.good_frames += 2 - bfi[0] - bfi[1];
#if TETRA_DV_STAGE >= 3
        // One bad frame is carried over at half the level and the rest are silent: the network sends runs of them
        // where nobody's speech reaches it (start of an over, the talker's uplink lost), and two carried over are heard
        // as a stutter at the end of an over. But a run that begins in speech, not stolen (an over ends with its
        // signalling), fades out instead: its first two frames whole (the decoder's own fading), then half and a
        // quarter, then silence; silencing them was a blink in a call at a good level (as M17Forge)
        {
            const bool alone = !j.stolen && !bad_run && good_seen;   // the timeslot before had speech
            if (!bad_run) in_speech = alone;
        }
        const bool alone = in_speech && !j.stolen;
        for (int f = 0; f < 2; f++) {
            int16_t pcm[240];
            if (bfi[f] && !good_seen) continue;              // before the first good frame: nothing
            if (status.lsp_loaded != 1U) {
                std::memset(pcm, 0, sizeof(pcm));             // no codebooks yet: silence
            } else if (!bfi[f]) {
                tetra_frame_params fp;
                tetra_acelp_unpack(frames + 137 * f, &fp);
                tetra_acelp_decode(&acelp, &fp, pcm);
                bad_run = 0;
                good_seen = true;
            } else {
                tetra_acelp_decode(&acelp, nullptr, pcm);    // concealment (ETSI: the last good frame, decaying)
                if (bad_run < 255U) bad_run++;
                // the level as a shift: whole, half, a quarter; 16 silence
                const unsigned sh = alone ? (bad_run <= 2U ? 0U : bad_run <= 4U ? bad_run - 2U : 16U) : (bad_run == 1U ? 1U : 16U);
                for (int k = 0; sh && k < 240; k++) pcm[k] = (int16_t)(sh >= 16U ? 0 : pcm[k] >> sh);
            }
            tone.run(pcm);                                    // for the small speaker, every talker as loud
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
#endif
    }

   public:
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
    // n samples at 24 kHz from the 8 kHz buffer: polyphase x3 interpolation with a 24-tap low-pass (3.6 kHz,
    // Kaiser 6; images of the voice band -19 dB at 4.6 kHz, < -28 dB above 5 kHz). Holding each sample three
    // times instead left images up to 12 kHz that made the voice sound shrill.
    static constexpr float interp_h[24] = {-0.001219f, -0.001940f, 0.004531f, 0.019322f, 0.024417f, -0.008898f,
        -0.079751f, -0.122373f, -0.032926f, 0.236878f, 0.599782f, 0.862174f, 0.862174f, 0.599782f, 0.236878f,
        -0.032926f, -0.122373f, -0.079751f, -0.008898f, 0.024417f, 0.019322f, 0.004531f, -0.001940f, -0.001219f};
    float interp_x[8];

    void play_audio(unsigned n) {
        if (ring_reset_request.exchange(false)) {        // new call: drop what is left of the previous one
            ring_r.store(ring_w.load(std::memory_order_acquire), std::memory_order_release);
            started = false;
        }
        if (!started && ring_fill() >= PREFILL) started = true;
        for (unsigned i = 0; i < n; i++) {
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
            audio24[audio_n] = (int16_t)(y > 32767.0f ? 32767.0f : (y < -32768.0f ? -32768.0f : y));
            if (++audio_n < audio24.size()) continue;
            audio_n = 0;
            const auto out = audio::dma::tx_empty_buffer();
            for (size_t k = 0; k < out.count && k < audio24.size(); k++) out.p[k].left = out.p[k].right = audio24[k];
        }
    }

    // 256-point FFT of the first samples of each buffer (Hann window), 64 of them averaged (43 ms), after 16
    // buffers to let the tuner settle
    std::array<std::complex<float>, 256> fft_buf{};
    std::array<float, 256> fft_acc{};
    std::array<float, 256> hann{};
    uint32_t fft_skip = 16, fft_n;
    void spectrum(const buffer_c8_t& b) {
        if (fft_skip) { fft_skip--; return; }
        if (b.count < 256) return;
        if (hann[128] == 0.0f)
        {   // Hann window; cos(2 pi i / 256) by rotation (no libm)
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
    }

    void report(size_t samples48) {
        since_report += samples48;
        if (since_report < 48000U / 5U) return;
        since_report = 0;
        status.afc_hz = (int32_t)demod.offset_hz();
        status.locked = demod.locked();
        status.time_valid = traffic.hearing();
        status.mcc = traffic.mcc(); status.mnc = traffic.mnc(); status.colour_code = traffic.colour_code();
        status.playing = playing; status.usage_marker = playing ? marker : 0; status.call_tn = call_tn;
        status.bursts = traffic.bursts(); status.bsch = traffic.bsch_count();
        status.audio_level = peak; peak = 0;
        const uint32_t now = traffic.bursts();
        for (int i = 0; i < 8; i++) {
            status.markers_active[i] = (markers[i] && now - marker_seen[i] < 71U) ? markers[i] : 0;
            status.active_gssi[i] = status.markers_active[i] ? gssi_of[status.markers_active[i] & 63U] : 0;
        }
        status.call_gssi = playing ? gssi_of[marker & 63U] : 0;
        status.call_party = playing ? party_of[marker & 63U] : 0;
        status.call_priv = playing ? priv_of[marker & 63U] : 0U;
        status.cell_la = mac.la(); status.cell_services = mac.bs_services();
        status.cell_rxlev_min = mac.rxlev_min(); status.cell_txpwr_max = mac.ms_txpwr_max(); status.cell_cck = mac.cck_broadcast();
        status.res_enc = mac.res_encrypted(); status.res_clear = mac.res_clear();
        status.cell_syscode = traffic.system_code(); status.cell_opt_flag = mac.opt_flag();
        status.cell_hyper_cck = mac.hyper_or_cck(); status.cell_subclass = mac.subscriber_class();
        status.cell_opt_val = mac.opt_value();
        status.resel = (uint16_t)mac.reselect_params();
        status.net_time = mac.net_time(); status.net_zone = mac.net_zone();
        for (unsigned t = 0; t < 4; t++) {
            const uint8_t st = traffic.slot_state(t + 1U);
            status.slot_state[t] = st;
            const uint8_t u = (st != 0xFFU && st >= 4U) ? (st & 63U) : 0U;
            status.slot_gssi[t] = u ? gssi_of[u] : 0U;
            status.slot_party[t] = u ? party_of[u] : 0U;
            status.slot_priv[t] = u ? priv_of[u] : 0U;
        }
        status.call_a = status.call_priv ? priv_a[marker & 63U] : 0U;
        status.call_b = status.call_priv ? priv_b[marker & 63U] : 0U;
        status.main_hz = mac.sysinfo_count() != sysinfo_at_retune ? mac.main_carrier_hz() : 0;
        if (mac.nwrk_count() != status.nb_seq && mac.nwrk_count() != nwrk_at_retune && mac.sysinfo_count() != sysinfo_at_retune) {
            const unsigned n = mac.neighbours() < 7U ? mac.neighbours() : 7U;
            for (unsigned i = 0; i < n; i++) { status.nb_hz[i] = mac.neighbour_hz(i); status.nb_la[i] = mac.neighbour(i).la; status.nb_id[i] = mac.neighbour(i).cell_id; }
            status.nb_count = (uint8_t)n;
            status.nb_seq = mac.nwrk_count();
        }
        for (int i = 0; i < 8; i++) {
            const uint8_t m = status.markers_active[i] & 63U;
            status.active_party[i] = m ? party_of[m] : 0;
            status.active_flags[i] = (uint8_t)((m && enc_of[m]) ? 1U : 0U) | (uint8_t)((m && playing && m == marker) ? 2U : 0U) |
                                     (uint8_t)((m && priv_of[m]) ? 8U : 0U) |
                                     (uint8_t)((m && (enc_of[m] == 1U || enc_of[m] == 3U)) ? 16U : 0U);
        }
        // power in 0.1 dB: log2 from the float's exponent and a short mantissa polynomial
        {
            float p = power_avg > 1e-3f ? power_avg : 1e-3f;
            union { float f; uint32_t u; } v{p};
            const float e = (float)((int)((v.u >> 23) & 0xFFU) - 127);
            v.u = (v.u & 0x007FFFFFU) | 0x3F800000U;          // mantissa in [1, 2)
            const float m = v.f;
            const float l2 = e + (-0.34484843f * m + 2.02466578f) * m - 0.67487759f;
            // full scale: complex16 amplitude 32768 -> power 2^31
            status.power_db10 = (int16_t)((l2 - 31.0f) * 30.103f);
        }
        {
            const int q = 100 - ((int)demod.phase_error_deg() - 3) * 4;
            status.quality = (uint8_t)(!demod.locked() ? 0 : q > 100 ? 100 : q < 0 ? 0 : q);
        }
        const FIFODataMessage message{reinterpret_cast<const int8_t*>(&status)};
        shared_memory.application_queue.push(message);
    }

    /* NB: Threads should be the last members in the class definition. */
    // no RSSIThread, channel or audio statistics, nor AudioOutput: Mayhem's, some 2.5 KB of the image, for nothing here
    BasebandThread baseband_thread{baseband_fs, this, baseband::Direction::Receive, false};
};

static msg_t voice_thread_fn(void* arg) {
    static_cast<TetraDvProcessor*>(arg)->voice_thread_run();
    return 0;
}

int main() {
#if TETRA_DV_STAGE >= 3
    audio::dma::init_audio_out();
#endif
    EventDispatcher event_dispatcher{std::make_unique<TetraDvProcessor>()};
    event_dispatcher.run();
    return 0;
}
