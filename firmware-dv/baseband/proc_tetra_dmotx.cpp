// Tetra DMO TX baseband (M4, image PTDT): sends the slots the M0 queued (TETRA direct mode bursts, made by
// dv::TetraDmoTx on the M0) with dv::TetraDmoMod: pi/4-DQPSK at 2.304 MS/s, fs/4 (576 kHz) above the tuner's LO
// (the M0 tunes the transmitter 576 kHz below the channel). Silence between transmissions.
// SPDX-License-Identifier: GPL-3.0-or-later

#include "baseband_processor.hpp"
#include "baseband_thread.hpp"
#include "event_m4.hpp"
#include "message.hpp"
#include "portapack_shared_memory.hpp"

#include "tetra_dmo_mod.hpp"
#include "tetra_dmotx_status.hpp"

#include <cstring>

// Debug counters (read_memory; address from the .map): [0] executes [1] max execute cycles [2] samples a buffer
// [3] executes over 80 % of a buffer's time
extern "C" { volatile uint32_t tetra_dmotx_dbg[8] __attribute__((used)); }
static inline uint32_t cyc() { return *(volatile uint32_t*)0xE0001004U; }   // DWT->CYCCNT

class TetraDmoTxProcessor : public BasebandProcessor {
   public:
    TetraDmoTxProcessor() {
        std::memset(&status, 0, sizeof(status));
        status.magic = TETRA_DMOTX_MAGIC;
        status.slots = &queue[0][0];
        status.empty = empty;
        status.capacity = CAPACITY;
        mod.set_source(&TetraDmoTxProcessor::next_slot, this);
        *(volatile uint32_t*)0xE000EDFCU |= 1U << 24;      // CoreDebug DEMCR.TRCENA
        *(volatile uint32_t*)0xE0001000U |= 1U;            // DWT CYCCNTENA
        baseband_thread.start();
    }

    void execute(const buffer_c8_t& buffer) override {
        const uint32_t t0 = cyc();
        if (status.start_seq != started) {
            started = status.start_seq;
            idx = 0;
            status.sent = 0;
            status.busy = 1;
        }
        mod.set_level(status.level ? (float)status.level : 90.0f);
        mod.run(reinterpret_cast<int8_t*>(buffer.p), buffer.count);
        const uint32_t dt = cyc() - t0;
        tetra_dmotx_dbg[0]++;
        if (dt > tetra_dmotx_dbg[1]) tetra_dmotx_dbg[1] = dt;
        tetra_dmotx_dbg[2] = buffer.count;
        if (dt > buffer.count * (204000000U / 2304000U) * 8U / 10U) tetra_dmotx_dbg[3]++;
        since += buffer.count;
        if (since >= 2304000U / 10U) {
            since = 0;
            status.seq++;
            const FIFODataMessage message{reinterpret_cast<const int8_t*>(&status)};
            shared_memory.application_queue.push(message);
        }
    }

    void on_message(const Message* const) override {}

   private:
    static constexpr uint16_t CAPACITY = 96;       // 1.3 multiframes
    uint8_t queue[CAPACITY][64] = {};
    uint8_t empty[CAPACITY] = {};
    tetra_dmotx_status_t status{};
    dv::TetraDmoMod mod{};
    uint32_t started = 0, since = 0;
    uint16_t idx = 0;

    static const uint8_t* next_slot(void* ctx) {
        auto* self = static_cast<TetraDmoTxProcessor*>(ctx);
        auto& s = self->status;
        if (!s.busy) return nullptr;
        if (self->idx >= s.n_slots || self->idx >= CAPACITY) {
            s.busy = 0;
            s.done_seq = self->started;
            return nullptr;
        }
        const uint16_t i = self->idx++;
        s.sent = self->idx;
        return self->empty[i] ? nullptr : self->queue[i];
    }

    /* NB: Threads should be the last members in the class definition. */
    BasebandThread baseband_thread{dv::TetraDmoMod::FS, this, baseband::Direction::Transmit};
};

int main() {
    EventDispatcher event_dispatcher{std::make_unique<TetraDmoTxProcessor>()};
    event_dispatcher.run();
    return 0;
}
