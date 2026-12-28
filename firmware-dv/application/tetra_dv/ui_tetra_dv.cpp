/*
 * Tetra DV view (M0). SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "ui_tetra_dv.hpp"
#include "tetra_tables_room.hpp"
#include "../../../../../firmware-dv/common/tetra_tea_tables.h"
#include "../../../../../firmware-dv/common/tetra_nettime.hpp"
#include <cstring>
#include <algorithm>
#include "baseband_api.hpp"
#include "audio.hpp"
#include "portapack.hpp"
#include "event_m0.hpp"

extern ui::SystemView* system_view_ptr;
#include "string_format.hpp"
#include "file.hpp"
#include "rtc_time.hpp"
#include "ui/ui_font_fixed_8x16.hpp"
#include "ui/ui_font_fixed_5x8.hpp"

using namespace portapack;

namespace ui::external_app::tetra_dv {

// ---------------------------------------------------------------------------------------------------------------
// Drawing

namespace {
const Color BG{0, 0, 0}, CARD{24, 28, 36}, EDGE{60, 70, 90}, TXT{230, 230, 230}, DIM{130, 140, 155};
const Color GREEN{40, 210, 90}, YEL{250, 210, 40}, RED{240, 60, 50}, CYAN{60, 200, 240}, ORANGE{255, 140, 0};
const Color OFF{50, 55, 65}, CALL_BG{10, 45, 22}, CHIP{70, 80, 100}, CHIP_DIM{45, 45, 45}, CHIP_ENC{110, 30, 30};
const Color PRIV{230, 130, 255}, CHIP_PRIV{90, 50, 120};   // private calls

int text(Painter& p, int x, int y, const std::string& s, Color fg, Color bg) {
    return p.draw_string({x, y}, font::fixed_8x16, fg, bg, s);
}
int small(Painter& p, int x, int y, const std::string& s, Color fg, Color bg) {
    return p.draw_string({x, y}, font::fixed_5x8, fg, bg, s);
}
void card(Painter& p, Rect r, const char* title, Color bg = CARD, Color edge = EDGE, Color tcol = DIM) {
    p.fill_rectangle(r, bg);
    p.draw_rectangle(r, edge);
    if (title) small(p, r.left() + 6, r.top() + 3, title, tcol, bg);
}
// n segments, the first "on" ones lit: green / yellow / red, or one colour
void bar(Painter& p, int x, int y, int w, int h, int on, int n, const Color* one = nullptr) {
    const int sw = (w - (n - 1) * 2) / n;
    for (int i = 0; i < n; i++) {
        Color c = one ? *one : (i < n * 6 / 10 ? GREEN : i < n * 85 / 100 ? YEL : RED);
        if (i >= on) c = OFF;
        p.fill_rectangle({x + i * (sw + 2), y, sw, h}, c);
    }
}
// padlock (encrypted), 7 x 9 units of u pixels, top left at x, y
void lock_icon(Painter& p, int x, int y, int u, Color c) {
    p.fill_rectangle({x + 2 * u, y, 3 * u, u}, c);              // shackle
    p.fill_rectangle({x + u, y + u, u, 3 * u}, c);
    p.fill_rectangle({x + 5 * u, y + u, u, 3 * u}, c);
    p.fill_rectangle({x, y + 4 * u, 7 * u, 5 * u}, c);          // body
}
// seven-segment digit: w x h, stroke t
void seg_digit(Painter& p, char d, int x, int y, int w, int h, int t, Color c) {
    static const uint8_t SEG[10] = {0x3F, 0x06, 0x5B, 0x4F, 0x66, 0x6D, 0x7D, 0x07, 0x7F, 0x6F};   // gfedcba
    if (d < '0' || d > '9') return;
    const uint8_t s = SEG[d - '0'];
    const int m = h / 2;
    if (s & 0x01) p.fill_rectangle({x + t, y, w - 2 * t, t}, c);                  // a
    if (s & 0x02) p.fill_rectangle({x + w - t, y + t, t, m - t}, c);              // b
    if (s & 0x04) p.fill_rectangle({x + w - t, y + m + 1, t, h - m - t - 1}, c);  // c
    if (s & 0x08) p.fill_rectangle({x + t, y + h - t, w - 2 * t, t}, c);          // d
    if (s & 0x10) p.fill_rectangle({x, y + m + 1, t, h - m - t - 1}, c);          // e
    if (s & 0x20) p.fill_rectangle({x, y + t, t, m - t}, c);                      // f
    if (s & 0x40) p.fill_rectangle({x + t, y + m - t / 2, w - 2 * t, t}, c);      // g
}
std::string mmss(uint32_t s) {
    return to_string_dec_uint(s / 60) + ":" + to_string_dec_uint(s % 60, 2, '0');
}
std::string mhz(uint32_t f) {
    return to_string_dec_uint(f / 1000000) + "." + to_string_dec_uint((f / 1000) % 1000, 3, '0');
}
std::string now_str() {
    rtc::RTC dt;
    rtc_time::now(dt);
    return to_string_dec_uint(dt.day(), 2, '0') + "/" + to_string_dec_uint(dt.month(), 2, '0') + " " +
           to_string_dec_uint(dt.hour(), 2, '0') + ":" + to_string_dec_uint(dt.minute(), 2, '0') + ":" +
           to_string_dec_uint(dt.second(), 2, '0');
}
// a line to a log on the SD card, at most 256 KB: then it becomes <name>.old (the previous .old is deleted), so a
// log never takes more than 512 KB. Without a card nothing happens.
void log_line(const std::filesystem::path& path, const std::filesystem::path& old, const std::string& s) {
    File f;
    if (f.append(path)) return;
    if (f.size() > 256U * 1024U) {
        f.close();
        delete_file(old);
        rename_file(path, old);
        if (f.create(path)) return;
    }
    f.write_line(s);
}
// 10 log10 of a power (the float's exponent and a short polynomial, as the M4's), relative to full scale, in dB
int db_of(float p) {
    union { float f; uint32_t u; } v{p > 1e-3f ? p : 1e-3f};
    const float e = (float)((int)(v.u >> 23) - 127);
    v.u = (v.u & 0x007FFFFFU) | 0x3F800000U;
    return (int)((e + (-0.34484843f * v.f + 2.02466578f) * v.f - 0.67487759f - 31.0f) * 3.0103f - 0.5f);
}
// signed micro-degrees as "-3.123456"
std::string deg6(int32_t v) {
    const uint32_t a = v < 0 ? (uint32_t)-v : (uint32_t)v;
    return std::string(v < 0 ? "-" : "") + to_string_dec_uint(a / 1000000U) + "." + to_string_dec_uint(a % 1000000U, 6, '0');
}
// bits of a packed (MSB first) buffer
uint32_t getb(const uint8_t* d, unsigned pos, unsigned n) {
    uint32_t v = 0;
    for (unsigned i = 0; i < n; i++) v = (v << 1) | ((d[(pos + i) >> 3] >> (7U - ((pos + i) & 7U))) & 1U);
    return v;
}
// LIP short location report (ETSI TS 100 392-18-1, 6.2.1): protocol identifier 0x0A, PDU type 0
bool lip_short(const uint8_t* d, unsigned n, TetraInfo::Pos& o) {
    if (n < 84U || getb(d, 0, 8) != 0x0AU || getb(d, 8, 2) != 0U) return false;
    int32_t lon = (int32_t)getb(d, 12, 25), lat = (int32_t)getb(d, 37, 24);
    if (lon & 0x1000000) lon -= 0x2000000;
    if (lat & 0x800000) lat -= 0x1000000;
    o.lon = (int32_t)((int64_t)lon * 360000000LL / 33554432LL);
    o.lat = (int32_t)((int64_t)lat * 180000000LL / 16777216LL);
    o.err = (uint8_t)getb(d, 61, 3);
    o.vel = (uint8_t)getb(d, 64, 7);
    o.dir = (uint8_t)getb(d, 71, 4);
    return o.lat >= -90000000 && o.lat <= 90000000;
}
}  // namespace

const char* TetraCard::name_of(uint32_t g) const {
    for (int i = 0; i < n_names_; i++)
        if (names_[i].gssi == g) return names_[i].name;
    return nullptr;
}

void TopStatus::paint(Painter& p) {
    const Rect r = screen_rect();
    p.fill_rectangle(r, BG);
    const Color c = m_.searching ? ORANGE : m_.synced ? GREEN : RED;
    p.fill_rectangle({r.left() + 2, r.top() + 5, 7, 7}, c);
    small(p, r.left() + 13, r.top() + 4, m_.searching ? "BUSCANDO" : m_.synced ? "SINCRO" : "SIN SENAL", c, BG);
    if (m_.enc_on) lock_icon(p, r.right() - 12, r.top() + 2, 1, RED);   // an encrypted call on the air
}

uint32_t CellCard::key() const {
    uint32_t h = mix(2166136261U, m_.searching ? 1U : 0U);
    h = mix(h, m_.mcc); h = mix(h, m_.mnc); h = mix(h, m_.cc); h = mix(h, m_.freq / 1000); h = mix(h, m_.la);
    h = mix(h, (uint32_t)(uintptr_t)m_.cell_name); h = mix(h, (uint32_t)(m_.cell_id + 1));
    h = mix(h, (uint32_t)(m_.afc_hz / 100)); h = mix(h, m_.search_pct); h = mix(h, m_.n_nb);
    for (char c : m_.search_text) h = mix(h, (uint8_t)c);
    return h;
}
void CellCard::paint(Painter& p) {
    const Rect r = screen_rect();
    const int x = r.left(), y = r.top();
    card(p, r, "CELULA");
    if (m_.searching) {
        text(p, x + 6, y + 12, "Buscando celula...", ORANGE, CARD);
        small(p, x + 6, y + 29, m_.search_text, DIM, CARD);
        bar(p, x + 146, y + 29, 84, 6, (m_.search_pct + 5) / 10, 10, &ORANGE);
    } else if (m_.mcc || m_.mnc) {
        int w = text(p, x + 6, y + 12, to_string_dec_uint(m_.mcc) + "/" + to_string_dec_uint(m_.mnc), TXT, CARD);
        w += 6 + 12;
        w += text(p, x + w, y + 12, "CC" + to_string_dec_uint(m_.cc), CYAN, CARD) + 12;
        if (m_.la) {
            w += text(p, x + w, y + 12, "LA" + to_string_dec_uint(m_.la), YEL, CARD) + 8;
            std::string extra = m_.cell_id >= 0 ? "celula " + to_string_dec_uint(m_.cell_id) : std::string("");
            if (m_.cell_name) extra += (extra.empty() ? "" : " ") + std::string(m_.cell_name);
            if (!extra.empty()) small(p, x + w, y + 16, extra, TXT, CARD);
        }
        const int32_t a = m_.afc_hz;
        small(p, x + 6, y + 29, "Control " + mhz(m_.freq) + "  AFC " + (a < 0 ? "-" : "+") + to_string_dec_uint((a < 0 ? -a : a) / 1000) +
                                    "." + to_string_dec_uint(((a < 0 ? -a : a) / 100) % 10) + " kHz" +
                                    (m_.n_nb ? "  " + to_string_dec_uint(m_.n_nb) + " vecinas" : ""),
              DIM, CARD);
    } else {
        text(p, x + 6, y + 12, "Sin celula", DIM, CARD);
        small(p, x + 6, y + 29, mhz(m_.freq) + " MHz", DIM, CARD);
    }
}

uint32_t SignalCard::key() const {
    return mix(mix(2166136261U, (uint32_t)(m_.power_db10 / 10)), m_.quality / 5);
}
void SignalCard::paint(Painter& p) {
    const Rect r = screen_rect();
    const int x = r.left(), y = r.top();
    card(p, r, nullptr);
    small(p, x + 6, y + 6, "SENAL", DIM, CARD);
    // -100 dB (noise) .. -30 dB (strong)
    const int db = m_.power_db10 / 10;
    int on = (db + 100) * 12 / 70;
    bar(p, x + 46, y + 3, 140, 12, on < 0 ? 0 : on > 12 ? 12 : on, 12);
    const int w = text(p, x + 192, y + 1, to_string_dec_int(db), TXT, CARD);
    small(p, x + 194 + w, y + 6, "dB", DIM, CARD);
    small(p, x + 6, y + 23, "CALIDAD", DIM, CARD);
    bar(p, x + 46, y + 22, 140, 10, (m_.quality * 12 + 50) / 100, 12, &CYAN);
    text(p, x + 192, y + 18, to_string_dec_uint(m_.quality) + "%", TXT, CARD);
}

uint32_t CallCard::key() const {
    uint32_t h = mix(2166136261U, m_.playing ? 1U : 0U);
    h = mix(h, m_.gssi); h = mix(h, m_.party); h = mix(h, m_.marker); h = mix(h, m_.tn); h = mix(h, m_.secs);
    h = mix(h, m_.voice / 1500); h = mix(h, m_.follow_hz);
    h = mix(h, m_.priv ? 1U : 0U); h = mix(h, m_.priv_a); h = mix(h, m_.priv_b);
    h = mix(h, m_.enc_on ? 1U : 0U); h = mix(h, m_.enc_gssi); h = mix(h, m_.enc_party); h = mix(h, m_.enc_marker); h = mix(h, m_.enc_count);
    for (char c : m_.filter_text) h = mix(h, (uint8_t)c);
    return h;
}
void CallCard::paint(Painter& p) {
    const Rect r = screen_rect();
    const int x = r.left(), y = r.top();
    if (!m_.playing && m_.enc_on) {
        // an encrypted call on the air: who, but no voice
        card(p, r, "LLAMADA CIFRADA", CARD, RED, RED);
        lock_icon(p, x + 12, y + 20, 5, RED);
        const int cx = x + 60;
        small(p, cx, y + 16, m_.enc_gssi ? "GRUPO" : "CANAL", DIM, CARD);
        const char* nm = name_of(m_.enc_gssi);
        text(p, cx, y + 28, m_.enc_gssi ? to_string_dec_uint(m_.enc_gssi) + (nm ? " " + std::string(nm) : std::string(""))
                                        : "m" + to_string_dec_uint(m_.enc_marker), TXT, CARD);
        if (m_.enc_party) small(p, cx, y + 50, "habla " + to_string_dec_uint(m_.enc_party), DIM, CARD);
        small(p, cx, y + 64, "No se puede escuchar", RED, CARD);
        if (m_.enc_count > 1) small(p, cx, y + 78, "y " + to_string_dec_uint(m_.enc_count - 1) + " cifrada(s) mas", DIM, CARD);
        return;
    }
    if (!m_.playing) {
        card(p, r, "LLAMADA");
        if (tetra_tables::get()) text(p, x + 70, y + 30, "Sin llamadas", DIM, CARD);
        else text(p, x + 18, y + 30, "Sin voz: faltan tablas", RED, CARD);
        small(p, x + 118 - (int)m_.filter_text.size() * 5 / 2, y + 52, m_.filter_text, DIM, CARD);
        return;
    }
    if (m_.priv) {
        // private: caller in big digits, then whom it calls
        card(p, r, "LLAMADA PRIVADA", CALL_BG, PRIV, PRIV);
        if (m_.follow_hz) small(p, x + 104, y + 3, "en " + mhz(m_.follow_hz), PRIV, CALL_BG);
        const std::string a = m_.priv_a ? to_string_dec_uint(m_.priv_a) : "?";
        const int n = (int)a.size();
        int dw = n <= 3 ? 30 : 118 / n - 8;
        if (dw < 10) dw = 10;
        const int t = dw >= 24 ? 6 : dw >= 16 ? 4 : 3;
        for (int i = 0; i < n; i++) seg_digit(p, a[i], x + 10 + i * (dw + 8), y + 16, dw, 54, t, PRIV);
        const int cx = x + 136;
        small(p, cx, y + 14, "LLAMA A", DIM, CALL_BG);
        const char* nb = name_of(m_.priv_b);
        text(p, cx, y + 26, m_.priv_b ? to_string_dec_uint(m_.priv_b) : "?", TXT, CALL_BG);
        if (nb) small(p, cx + 60, y + 30, nb, DIM, CALL_BG);
        text(p, cx, y + 46, "TS " + to_string_dec_uint(m_.tn) + "  " + mmss(m_.secs), TXT, CALL_BG);
        if (m_.party) small(p, cx, y + 66, "habla " + to_string_dec_uint(m_.party), DIM, CALL_BG);
        small(p, x + 6, y + 80, "VOZ", DIM, CALL_BG);
        int on = 0;
        for (uint32_t v = m_.voice; v > 0 && on < 20; v >>= 1) on++;
        on = on * 20 / 15;
        bar(p, x + 28, y + 79, 202, 9, on > 20 ? 20 : on, 20);
        return;
    }
    card(p, r, "EN EL AIRE", CALL_BG, GREEN, GREEN);
    if (m_.follow_hz) small(p, x + 70, y + 3, "en " + mhz(m_.follow_hz) + " MHz", GREEN, CALL_BG);
    // group in big digits (or the usage marker while the group is not known)
    const std::string g = m_.gssi ? to_string_dec_uint(m_.gssi) : "";
    if (!g.empty()) {
        const int n = (int)g.size();
        int dw = n <= 3 ? 30 : 118 / n - 8;
        if (dw < 10) dw = 10;
        const int t = dw >= 24 ? 6 : dw >= 16 ? 4 : 3;
        for (int i = 0; i < n; i++) seg_digit(p, g[i], x + 10 + i * (dw + 8), y + 16, dw, 54, t, GREEN);
    } else {
        p.draw_char({x + 10, y + 22}, Style{font::fixed_8x16, CALL_BG, GREEN}, 'm', 3);
        const std::string ms = to_string_dec_uint(m_.marker);
        for (size_t i = 0; i < ms.size(); i++) p.draw_char({x + 34 + (int)i * 24, y + 22}, Style{font::fixed_8x16, CALL_BG, GREEN}, ms[i], 3);
    }
    const int cx = x + 136;
    small(p, cx, y + 14, "GRUPO", DIM, CALL_BG);
    const char* nm = name_of(m_.gssi);
    text(p, cx, y + 26, nm ? std::string(nm) : (m_.gssi ? to_string_dec_uint(m_.gssi) : "?"), TXT, CALL_BG);
    text(p, cx, y + 46, "TS " + to_string_dec_uint(m_.tn) + "  " + mmss(m_.secs), TXT, CALL_BG);
    if (m_.party) small(p, cx, y + 66, "habla " + to_string_dec_uint(m_.party), DIM, CALL_BG);
    small(p, x + 6, y + 80, "VOZ", DIM, CALL_BG);
    // voice level: about 6 dB a segment
    int on = 0;
    for (uint32_t v = m_.voice; v > 0 && on < 20; v >>= 1) on++;
    on = on * 20 / 15;
    bar(p, x + 28, y + 79, 202, 9, on > 20 ? 20 : on, 20);
}

uint32_t ActiveCard::key() const {
    uint32_t h = 2166136261U;
    for (int i = 0; i < 8; i++) { h = mix(h, m_.act_gssi[i]); h = mix(h, m_.act_marker[i]); h = mix(h, m_.act_flags[i]); }
    return h;
}
void ActiveCard::paint(Painter& p) {
    const Rect r = screen_rect();
    const int x = r.left(), y = r.top();
    card(p, r, "GRUPOS ACTIVOS");
    int cx = x + 6;
    bool any = false;
    for (int i = 0; i < 8; i++) {
        if (!m_.act_marker[i]) continue;
        const uint8_t f = m_.act_flags[i];
        const bool pv = (f & 8) != 0;
        const std::string t = (pv ? std::string("P") : std::string("")) +
                              (m_.act_gssi[i] ? to_string_dec_uint(m_.act_gssi[i]) : "m" + to_string_dec_uint(m_.act_marker[i]));
        const bool enc = (f & 16) != 0;
        const int w = (int)t.size() * 8 + 10 + (enc ? 10 : 0);
        if (cx + w > x + 230) break;
        const Color bg = (f & 2) ? (pv ? PRIV : GREEN) : (f & 1) ? CHIP_ENC : pv ? CHIP_PRIV : (!m_.act_gssi[i] || (f & 4)) ? CHIP_DIM : CHIP;
        const Color fg = (f & 2) ? Color{0, 0, 0} : pv ? TXT : (!m_.act_gssi[i] || (f & 4)) ? DIM : TXT;
        p.fill_rectangle({cx, y + 15, w, 19}, bg);
        if (enc) lock_icon(p, cx + 4, y + 20, 1, TXT);
        text(p, cx + 5 + (enc ? 10 : 0), y + 17, t, fg, bg);
        cx += w + 5;
        any = true;
    }
    if (!any) small(p, x + 6, y + 20, "ninguno", DIM, CARD);
}

uint32_t HistoryCard::key() const {
    uint32_t h = mix(2166136261U, (uint32_t)m_.n_past);
    for (int i = 0; i < m_.n_past; i++) { h = mix(h, m_.past[i].gssi); h = mix(h, m_.past[i].secs); h = mix(h, m_.past[i].mm); }
    return h;
}
void HistoryCard::paint(Painter& p) {
    const Rect r = screen_rect();
    p.fill_rectangle(r, BG);
    for (int i = 0; i < m_.n_past; i++) {
        const auto& c = m_.past[i];
        const char* nm = name_of(c.gssi);
        std::string s = to_string_dec_uint(c.hh, 2, '0') + ":" + to_string_dec_uint(c.mm, 2, '0') + "  " +
                        (c.priv ? std::string("privada de ") : std::string("")) +
                        (c.gssi ? to_string_dec_uint(c.gssi) : std::string("?"));
        if (nm && !c.priv) s += std::string(" ") + nm;
        while (s.size() < 34) s += ' ';
        small(p, r.left() + 4, r.top() + 2 + i * 11, s + mmss(c.secs), DIM, BG);
    }
}

// ---------------------------------------------------------------------------------------------------------------
// INFO screen: page 0 the cell's control data, page 1 the positions heard

void InfoPanel::paint(Painter& p) {
    const Rect r = screen_rect();
    const int x = r.left(), y = r.top();
    p.fill_rectangle(r, BG);
    auto row = [&](int yy, const std::string& k, const std::string& v) {
        small(p, x + 4, yy + 4, k, DIM, BG);
        text(p, x + 96, yy, v, TXT, BG);
    };
    if (page_ == 0) {
        if (!i_.synced) { text(p, x + 8, y + 8, "Sin celula", DIM, BG); return; }
        row(y + 2, "RED (MCC/MNC)", to_string_dec_uint(i_.mcc) + "/" + to_string_dec_uint(i_.mnc) + "  CC " + to_string_dec_uint(i_.cc));
        row(y + 20, "ZONA (LA)", to_string_dec_uint(i_.la));
        row(y + 38, "PRINCIPAL", i_.main_hz ? mhz(i_.main_hz) + " MHz" : std::string("?"));
        row(y + 56, "SENAL", to_string_dec_int(i_.power_db10 / 10) + " dB  " + to_string_dec_uint(i_.quality) + "%");
        {
            const int32_t c = i_.cal_ppb < 0 ? -i_.cal_ppb : i_.cal_ppb;
            row(y + 74, "AFC", to_string_dec_int(i_.afc_hz) + " Hz  cal " + (i_.cal_ppb < 0 ? "-" : "+") +
                                   to_string_dec_uint(c / 1000) + "." + to_string_dec_uint((c % 1000) / 100) + " ppm");
        }
        const bool aie = (i_.services >> 1) & 1U;
        row(y + 92, "CIFRADO AIRE", aie ? (i_.res_enc ? "SI" : "ofrecido") : "no");
        const uint32_t tot = i_.res_enc + i_.res_clear;
        row(y + 110, "MSG CIFRADOS", to_string_dec_uint(i_.res_enc) + " de " + to_string_dec_uint(tot));
        const uint32_t sg = i_.sig_good + i_.sig_bad;
        row(y + 128, "SENALIZ. OK", sg ? to_string_dec_uint(i_.sig_good * 100U / sg) + "% de " + to_string_dec_uint(sg) : std::string("-"));
        row(y + 146, "ACCESO MIN", to_string_dec_int(-125 + 5 * (int)i_.rxlev_min) + " dBm");
        row(y + 164, "PRIV/SDS/POS", to_string_dec_uint(i_.priv_seen) + " / " + to_string_dec_uint(i_.sds_count) + " / " + to_string_dec_uint(i_.lip_count));
        // services: voice, circuit data, packet data, priority cell
        const uint16_t sv = i_.services;
        std::string s;
        if (sv & (1U << 5)) s += "voz ";
        if (sv & (1U << 4)) s += "datos ";
        if (sv & (1U << 2)) s += "paquetes ";
        if (sv & (1U << 9)) s += "prioritaria";
        row(y + 182, "SERVICIOS", s);
        small(p, x + 4, y + 204, "VECINAS (MHz, celula, LA)", DIM, BG);
        for (int k = 0; k < i_.n_nb && k < 6; k++)
            small(p, x + 4 + (k % 2) * 118, y + 216 + (k / 2) * 11,
                  mhz(i_.nb[k].hz) + " c" + to_string_dec_uint(i_.nb[k].id) + " LA" + to_string_dec_uint(i_.nb[k].la), TXT, BG);
        return;
    }
    if (page_ == 3) {
        if (!i_.synced) { text(p, x + 8, y + 8, "Sin celula", DIM, BG); return; }
        small(p, x + 4, y + 4, "ESTA PORTADORA " + mhz(i_.map_hz) + " MHz (AACH, en vivo)", DIM, BG);
        for (int t = 0; t < 4; t++) {
            const int yy = y + 18 + t * 22;
            const uint8_t st = i_.slot_state[t];
            text(p, x + 4, yy, "TS" + to_string_dec_uint(t + 1), DIM, BG);
            std::string s;
            Color col = TXT;
            if (st == 0xFFU || st == 0U) { s = "libre"; col = DIM; }
            else if (st == 1U || st == 2U) { s = "control"; col = CYAN; }
            else if (st == 3U) { s = "reservado"; col = DIM; }
            else {
                s = i_.slot_gssi[t] ? (i_.slot_priv[t] ? "privada " : "") + to_string_dec_uint(i_.slot_gssi[t]) : "m" + to_string_dec_uint(st);
                if (i_.slot_party[t]) s += "  habla " + to_string_dec_uint(i_.slot_party[t]);
                col = i_.slot_priv[t] ? PRIV : GREEN;
            }
            text(p, x + 44, yy, s, col, BG);
        }
        small(p, x + 4, y + 110, "LLAMADAS EN OTRAS PORTADORAS (asignaciones)", DIM, BG);
        if (!i_.n_alloc) small(p, x + 4, y + 124, "ninguna", DIM, BG);
        for (int k = 0; k < i_.n_alloc && k < 6; k++) {
            const auto& a = i_.alloc[k];
            std::string ts;
            for (int b = 0; b < 4; b++) if (a.ts & (8U >> b)) ts += to_string_dec_uint(b + 1);
            small(p, x + 4, y + 124 + k * 12, mhz(a.hz) + " TS" + ts + "  " + (a.priv ? "privada " : "") +
                                                  to_string_dec_uint(a.gssi) + "  hace " + to_string_dec_uint(a.age_s) + " s",
                  a.priv ? PRIV : TXT, BG);
        }
        // the network's own cell re-selection parameters (2 dB steps)
        const uint16_t r = i_.resel;
        small(p, x + 4, y + 206, "RESELECCION DE LA RED (dB)", DIM, BG);
        small(p, x + 4, y + 218, "umbral rapido " + to_string_dec_uint(((r >> 8) & 15U) * 2U) + "  lento +" +
                                     to_string_dec_uint(((r >> 12) & 15U) * 2U), TXT, BG);
        small(p, x + 4, y + 230, "histeresis rapida " + to_string_dec_uint((r & 15U) * 2U) + "  lenta " +
                                     to_string_dec_uint(((r >> 4) & 15U) * 2U), TXT, BG);
        return;
    }
    if (page_ == 2) {
        if (!i_.synced) { text(p, x + 8, y + 8, "Sin celula", DIM, BG); return; }
        const bool aie = (i_.services >> 1) & 1U;
        row(y + 2, "CIFRADO AIRE", aie ? "ofrecido" : "no");
        row(y + 20, "CLAVE (CCK)", i_.cck ? to_string_dec_uint(i_.hyper_cck) : std::string("no (hiperframe)"));
        if (i_.opt_val & 0x100000U) {
            // extended services: section 0 = security information (8 bits)
            const uint32_t sec = (i_.opt_val >> 10) & 0xFFU;
            row(y + 38, "AUTENTICACION", (sec & 0x80U) ? "obligatoria" : "no");
            row(y + 56, "CLASE 1 (claro)", (sec & 0x40U) ? "si" : "no");
            row(y + 74, "CLASE 2/3", (sec & 0x20U) ? "si" : "no");
        } else {
            row(y + 38, "SEGURIDAD", "sin datos");
        }
        const uint32_t tot = i_.res_enc + i_.res_clear;
        row(y + 98, "MSG CIFRADOS", to_string_dec_uint(i_.res_enc) + " de " + to_string_dec_uint(tot));
        row(y + 122, "COD. SISTEMA", to_string_dec_uint(i_.syscode));
        row(y + 140, "CLASE ABONADO", to_string_hex(i_.subclass, 4));
        row(y + 158, "COLOR (CC)", to_string_dec_uint(i_.cc));
        // the user's key for this network (/TETRA/claves.txt)
        row(y + 176, "TU CLAVE", !i_.n_keys ? std::string("ninguna") : i_.key_state == 1U ? std::string("descifrando")
                                 : i_.key_state == 2U ? std::string("NO VALE") : std::string("no para esta red"));
        if (i_.key_state)
            small(p, x + 4, y + 196, to_string_dec_uint(i_.decrypted) + " msg y " + to_string_dec_uint(i_.dec_slots) +
                                         " tramas de voz descifradas", DIM, BG);
        small(p, x + 4, y + 208, "Claves en /TETRA/claves.txt de la SD", DIM, BG);
        return;
    }
    small(p, x + 4, y + 4, "POSICIONES (LIP)   POSIC otra vez: MAPA", DIM, BG);
    if (!i_.n_pos) { text(p, x + 8, y + 24, "Ninguna todavia", DIM, BG); return; }
    for (int k = 0; k < i_.n_pos && k < 7; k++) {
        const auto& q = i_.pos[k];
        const int yy = y + 18 + k * 30;
        text(p, x + 4, yy, to_string_dec_uint(q.issi), CYAN, BG);
        small(p, x + 150, yy + 4, to_string_dec_uint(q.hh, 2, '0') + ":" + to_string_dec_uint(q.mm, 2, '0'), DIM, BG);
        small(p, x + 4, yy + 18, deg6(q.lat) + ", " + deg6(q.lon), TXT, BG);
    }
}

TetraInfoView::TetraInfoView(NavigationView& nav, const TetraInfo& info, uint8_t* map_zoom, int32_t* map_filter,
                             uint32_t* map_age)
    : nav_{nav}, info_{info}, panel_{{0, 0, 240, 242}, info}, map_zoom_{map_zoom}, map_filter_saved_{map_filter},
      map_age_saved_{map_age} {
    add_children({&panel_, &button_cell, &button_map, &button_sec, &button_pos, &text_map, &field_map, &field_age});
    map_max_age_ = (*map_age_saved_ == 600U || *map_age_saved_ == 3600U || *map_age_saved_ == 0U) ? *map_age_saved_ : 3600U;
    field_age.set_by_value((int32_t)map_max_age_);
    field_age.on_change = [this](size_t, OptionsField::value_t v) {
        map_max_age_ = (uint32_t)v;
        *map_age_saved_ = (uint32_t)v;
        if (map_) update_map();
    };
    // map filter: all, the marked groups, or one of them
    {
        OptionsField::options_t opts{{"todos", 0}, {"mis grupos", 1}};
        for (int k = 0; k < MAX_GROUPS; k++)
            if (info.chosen[k]) opts.emplace_back("grupo " + to_string_dec_uint(info.chosen[k]), (int32_t)info.chosen[k]);
        field_map.set_options(opts);
        // as left (a group no longer marked: all)
        int32_t f = *map_filter_saved_;
        bool known = f == 0 || f == 1;
        for (const auto& o : opts) known |= o.second == f;
        if (!known) f = 0;
        map_filter_ = f;
        field_map.set_by_value(f);
        field_map.on_change = [this](size_t, OptionsField::value_t v) {
            map_filter_ = v;
            *map_filter_saved_ = v;
            if (map_) update_map();
        };
    }
    button_map.on_select = [this](Button&) { panel_.set_page(3); };
    button_cell.on_select = [this](Button&) { panel_.set_page(0); };
    button_sec.on_select = [this](Button&) { panel_.set_page(2); };
    // POSIC: the list; POSIC again: the map
    button_pos.on_select = [this](Button&) {
        if (panel_.page() == 1) open_map();
        else panel_.set_page(1);
    };
}

bool TetraInfoView::shown(uint32_t issi) const {
    if (map_filter_ == 0) return true;
    const uint32_t g = info_.group_of(issi);
    if (!g) return false;
    if (map_filter_ == 1) {
        for (int k = 0; k < MAX_GROUPS; k++) if (info_.chosen[k] == g) return true;
        return false;
    }
    return g == (uint32_t)map_filter_;
}

// Mayhem's map (OSM tiles from /OSM/z/x/y.bmp when on the SD card): the terminals heard, kept up to date while open
void TetraInfoView::open_map() {
    int k0 = 0;
    while (k0 < info_.n_pos && !shown(info_.pos[k0].issi)) k0++;
    // centred on the newest terminal shown (any; the whole world when none is known yet)
    float lat = 0.0f, lon = 0.0f;
    std::string tag = "TETRA";
    if (info_.n_pos) {
        const auto& q0 = info_.pos[k0 < info_.n_pos ? k0 : 0];
        lat = q0.lat / 1e6f; lon = q0.lon / 1e6f; tag = to_string_dec_uint(q0.issi);
    }
    map_ = nav_.push<GeoMapView>(tag, 0, GeoPos::alt_unit::METERS, GeoPos::spd_unit::HIDDEN, lat, lon, 0);
    if (info_.n_pos)
        map_->set_osm_zoom(*map_zoom_ >= 3U && *map_zoom_ <= 20U ? *map_zoom_ : 12U);   // the last detail used
    else
        map_->set_osm_zoom(3U);
    nav_.set_on_pop([this]() { map_ = nullptr; });
    update_map();
}

// markers: red heard in the last minute, blue in the last 10, grey older
void TetraInfoView::update_map() {
    if (!map_) return;
    map_lip_ = info_.lip_count;
    map_age_ = info_.now_s / 30U;
    map_->clear_markers();
    int n = 0;
    for (int k = 0; k < info_.n_pos && n < 30; k++) {
        const auto& q = info_.pos[k];
        if (!shown(q.issi)) continue;
        const uint32_t age = q.at_s == 0xFFFFFFFFU ? 0xFFFFFFFFU : info_.now_s - q.at_s;
        if (map_max_age_ && age > map_max_age_) continue;
        GeoMarker m;
        m.lat = q.lat / 1e6f;
        m.lon = q.lon / 1e6f;
        m.angle = 0;
        m.tag = to_string_dec_uint(q.issi);
        m.color = age < 60U ? Color::red() : age < 600U ? Color::blue() : Color::grey();
        map_->store_marker(m);
        n++;
    }
    map_->set_dirty();
}

// ---------------------------------------------------------------------------------------------------------------
// Groups screen

TetraGroupsView::TetraGroupsView(NavigationView& nav, const uint32_t* known, int n_known, const uint32_t* chosen,
                                 const GroupName* names, int n_names, bool filter_on, std::function<void(const uint32_t*, bool)> on_done)
    : nav_{nav}, on_done_{on_done} {
    // chosen groups first, then the others seen
    for (int i = 0; i < MAX_GROUPS && n_ < LIST_GROUPS; i++)
        if (chosen[i]) groups_[n_++] = chosen[i];
    for (int i = 0; i < n_known && n_ < LIST_GROUPS; i++) {
        bool dup = !known[i];
        for (int j = 0; j < n_ && !dup; j++) dup = groups_[j] == known[i];
        if (!dup) groups_[n_++] = known[i];
    }
    add_children({&text_help, &button_all, &button_ok});
    for (int i = 0; i < n_; i++) {
        labels_[i] = to_string_dec_uint(groups_[i]);
        for (int k = 0; k < n_names; k++)
            if (names[k].gssi == groups_[i]) labels_[i] += std::string(" ") + names[k].name;
        for (int j = 0; j < MAX_GROUPS; j++) on_[i] |= chosen[j] == groups_[i];
    }
    for (int i = 0; i < PAGE_GROUPS; i++) {
        checks_[i].set_parent_rect({8, 20 + i * 24, 26 * 8 + 24, 24});
        checks_[i].on_select = [this](Checkbox&, bool) { keep_page(); };
        add_child(&checks_[i]);
    }
    if (n_ > PAGE_GROUPS) add_children({&text_page, &button_prev, &button_next});
    if (!n_) {
        text_none.set("Aun no se ha visto ningun grupo");
        add_child(&text_none);
    }
    // the current mode: the marks are kept either way
    {
        int marked = 0;
        for (int i = 0; i < n_; i++) marked += on_[i];
        text_help.set(filter_on && marked ? "Filtro ACTIVO: solo los marcados" : "Oyes TODOS (marcas guardadas)");
    }
    button_all.on_select = [this](Button&) { finish(true); };
    button_ok.on_select = [this](Button&) { finish(false); };
    button_prev.on_select = [this](Button&) { show_page(page_ - 1); };
    button_next.on_select = [this](Button&) { show_page(page_ + 1); };
    show_page(0);
}

void TetraGroupsView::keep_page() {
    if (filling_) return;
    for (int i = 0; i < PAGE_GROUPS; i++) {
        const int g = page_ * PAGE_GROUPS + i;
        if (g < n_) on_[g] = checks_[i].value();
    }
    int sel = 0;
    for (int i = 0; i < n_; i++) sel += on_[i];
    const int pages = (n_ + PAGE_GROUPS - 1) / PAGE_GROUPS;
    if (sel > MAX_GROUPS)
        text_page.set("Maximo " + to_string_dec_uint(MAX_GROUPS) + " grupos (" + to_string_dec_uint(sel) + ")");
    else
        text_page.set("Pagina " + to_string_dec_uint(page_ + 1) + "/" + to_string_dec_uint(pages) +
                      "  marcados: " + to_string_dec_uint(sel));
}

void TetraGroupsView::show_page(int page) {
    const int pages = (n_ + PAGE_GROUPS - 1) / PAGE_GROUPS;
    if (pages < 1) {
        for (auto& ch : checks_) ch.hidden(true);
        return;
    }
    if (page < 0) page = pages - 1;
    if (page >= pages) page = 0;
    page_ = page;
    filling_ = true;
    for (int i = 0; i < PAGE_GROUPS; i++) {
        const int g = page * PAGE_GROUPS + i;
        if (g < n_) {
            checks_[i].set_text(labels_[g]);
            checks_[i].set_value(on_[g]);
            checks_[i].hidden(false);
        } else
            checks_[i].hidden(true);
    }
    filling_ = false;
    keep_page();
    set_dirty();
}

void TetraGroupsView::focus() {
    if (n_) checks_[0].focus();
    else button_ok.focus();
}

// "Todos": every group heard, the marks kept (Aceptar later filters with them again)
void TetraGroupsView::finish(bool all) {
    uint32_t out[MAX_GROUPS]{};
    int k = 0;
    for (int i = 0; i < n_ && k < MAX_GROUPS; i++)
        if (on_[i]) out[k++] = groups_[i];
    auto done = on_done_;
    nav_.pop();
    if (done) done(out, !all);
}

// ---------------------------------------------------------------------------------------------------------------
// Settings screen

TetraSettingsView::TetraSettingsView(NavigationView& nav, uint8_t cell_mode, uint32_t lo, uint32_t hi,
                                     uint8_t* priv_mode, uint8_t* wake, std::function<void(uint8_t, uint32_t, uint32_t)> on_done,
                                     std::function<void()> on_dmo, uint8_t* orient, std::function<void()> on_keys)
    : nav_{nav}, on_done_{on_done}, on_dmo_{on_dmo}, on_keys_{on_keys} {
    add_children({&text_amp, &text_lna, &text_vga, &text_band, &text_to, &text_mhz, &field_rf_amp, &field_lna,
                  &field_vga, &text_cell, &field_cell, &field_plan, &field_lo, &field_hi, &text_screen, &field_screen,
                  &text_bright, &text_priv, &field_priv, &text_wake, &field_wake, &button_ok});
    if (orient) {
        add_children({&text_orient, &field_orient});
        field_orient.set_by_value(*orient);
        field_orient.on_change = [orient](size_t, OptionsField::value_t v) { *orient = (uint8_t)v; };
    } else {
        add_child(&text_info);
    }
    field_wake.set_by_value(*wake ? 1 : 0);
    field_wake.on_change = [wake](size_t, OptionsField::value_t v) { *wake = (uint8_t)v; };
    field_priv.set_by_value(*priv_mode);
    field_priv.on_change = [priv_mode](size_t, OptionsField::value_t v) { *priv_mode = (uint8_t)v; };
    // screen: applied at once (the main view keeps them on the SD card)
    {
        const auto bl = persistent_memory::config_backlight_timer();
        field_screen.set_by_value(bl.timeout_enabled() ? (int32_t)bl.timeout_enum() + 1 : 0);
        field_screen.on_change = [](size_t, OptionsField::value_t v) {
            using persistent_memory::backlight_timeout_t;
            persistent_memory::set_config_backlight_timer(
                persistent_memory::backlight_config_t((backlight_timeout_t)(v ? v - 1 : 6), v != 0));
        };
        auto* b = portapack::backlight();
        if (b && b->levels() > 1) {
            field_bright.set_range(1, (int32_t)b->levels() - 1);
            field_bright.set_value(b->level() ? b->level() : 1);
            field_bright.on_change = [](int32_t v) { portapack::backlight()->set_level((Backlight::value_t)v); };
            add_child(&field_bright);
        } else
            add_child(&text_bright_fixed);
    }
    field_cell.set_by_value(cell_mode);
    field_lo.set_value(lo / 1000000);
    field_hi.set_value(hi / 1000000);
    // the plan entry matching the band, else "Personalizada"
    const int32_t v = (int32_t)(lo / 1000000) * 1000 + (int32_t)(hi / 1000000);
    setting_plan_ = true;
    field_plan.set_by_value(0);
    field_plan.set_by_value(v);
    setting_plan_ = false;
    field_plan.on_change = [this](size_t, OptionsField::value_t val) {
        if (setting_plan_ || !val) return;
        setting_plan_ = true;
        field_lo.set_value(val / 1000);
        field_hi.set_value(val % 1000);
        setting_plan_ = false;
    };
    // typed by hand: "Personalizada"
    auto typed = [this](int32_t) {
        if (setting_plan_) return;
        setting_plan_ = true;
        const int32_t v = field_lo.value() * 1000 + field_hi.value();
        field_plan.set_by_value(0);
        field_plan.set_by_value(v);
        setting_plan_ = false;
    };
    field_lo.on_change = typed;
    field_hi.on_change = typed;
    if (on_keys_) {
        add_child(&button_keys);
        button_keys.on_select = [this](Button&) { on_keys_(); };
    }
    if (on_dmo_) {
        add_child(&button_dmo);
        button_dmo.on_select = [this](Button&) {
            auto dmo = on_dmo_;
            nav_.pop();
            dmo();
        };
    }
    button_ok.on_select = [this](Button&) {
        auto done = on_done_;
        const uint8_t a = (uint8_t)field_cell.selected_index_value();
        uint32_t l = field_lo.value() * 1000000U, h = field_hi.value() * 1000000U;
        if (h <= l) h = l + 1000000U;
        nav_.pop();
        if (done) done(a, l, h);
    };
}

void TetraSettingsView::focus() {
    button_ok.focus();
}

// ---------------------------------------------------------------------------------------------------------------
// The user's TEA keys

static const char HEX[] = "0123456789ABCDEF";

static std::string key_hex(const tetra_dv_status_t::Key& k) {
    std::string h;
    for (int b = 0; b < 10; b++) { h += HEX[k.ck[b] >> 4]; h += HEX[k.ck[b] & 15]; }
    return h;
}

// the keys to /TETRA/claves.txt, as load_keys reads them
static void write_keys(const tetra_dv_status_t::Key* keys, int n) {
    File f;
    if (f.create(u"/TETRA/claves.txt")) return;
    f.write_line("# Claves TEA: MCC MNC TEA1|TEA2|TEA3 clave (20 cifras hex). Solo claves que tengas tu.");
    for (int i = 0; i < n; i++)
        f.write_line(to_string_dec_uint(keys[i].mcc) + " " + to_string_dec_uint(keys[i].mnc) + " TEA" +
                     to_string_dec_uint(keys[i].alg) + " " + key_hex(keys[i]));
}

TetraKeysView::TetraKeysView(NavigationView& nav, tetra_dv_status_t::Key* keys, uint8_t* n, std::function<void()> changed)
    : nav_{nav}, keys_{keys}, n_{n}, changed_{changed} {
    add_children({&text_head, &text_none, &button_new, &button_back});
    for (int i = 0; i < tetra_dv_status_t::KEYS; i++) {
        add_child(rows_[i]);
        rows_[i]->on_select = [this, i](Button&) { edit(i); };
    }
    button_new.on_select = [this](Button&) { if (*n_ < tetra_dv_status_t::KEYS) edit(*n_); };
    button_back.on_select = [this](Button&) { nav_.pop(); };
    refresh();
}

void TetraKeysView::refresh() {
    for (int i = 0; i < tetra_dv_status_t::KEYS; i++) {
        const bool on = i < *n_;
        rows_[i]->hidden(!on);
        if (on) {
            const std::string h = key_hex(keys_[i]);
            // the key's ends only: the rest stays off the screen
            rows_[i]->set_text(to_string_dec_uint(keys_[i].mcc) + "/" + to_string_dec_uint(keys_[i].mnc) + " TEA" +
                              to_string_dec_uint(keys_[i].alg) + " " + h.substr(0, 4) + "..." + h.substr(16));
        }
    }
    text_none.hidden(*n_ != 0);
    button_new.set_text(*n_ < tetra_dv_status_t::KEYS ? "NUEVA" : "(llena)");
    set_dirty();
}

void TetraKeysView::edit(int i) {
    nav_.push<TetraKeyEditView>(keys_, n_, i, changed_);
}

void TetraKeysView::focus() {
    if (*n_) rows_[0]->focus(); else button_new.focus();
}

TetraKeyEditView::TetraKeyEditView(NavigationView& nav, tetra_dv_status_t::Key* keys, uint8_t* n, int i,
                                   std::function<void()> changed)
    : nav_{nav}, keys_{keys}, n_{n}, i_{i}, changed_{changed} {
    add_children({&text_mcc, &field_mcc, &text_mnc, &field_mnc, &text_alg, &field_alg, &text_key, &field_key,
                  &text_state, &text_note1, &text_note2, &button_save, &button_cancel});
    if (i_ < *n_) {
        add_child(&button_del);
        field_mcc.set_value(keys_[i_].mcc);
        field_mnc.set_value(keys_[i_].mnc);
        field_alg.set_by_value(keys_[i_].alg);
        hex_ = key_hex(keys_[i_]);
    } else {
        field_alg.set_by_value(2);
    }
    field_key.set_text(hex_);
    field_key.on_select = [this](TextField&) {
        edit_ = hex_;
        text_prompt(nav_, edit_, 20, ENTER_KEYBOARD_MODE_ALPHA, [this](std::string& v) {
            hex_.clear();
            for (char c : v) if (c != ' ') hex_ += (c >= 'a' && c <= 'f') ? (char)(c - 32) : c;
            field_key.set_text(hex_);
        });
    };
    button_save.on_select = [this](Button&) { save(); };
    button_cancel.on_select = [this](Button&) { nav_.pop(); };
    button_del.on_select = [this](Button&) {
        for (int k = i_; k + 1 < *n_; k++) keys_[k] = keys_[k + 1];
        (*n_)--;
        write_keys(keys_, *n_);
        if (changed_) changed_();
        nav_.pop();
    };
}

void TetraKeyEditView::save() {
    tetra_dv_status_t::Key k{};
    if (hex_.size() != 20) { text_state.set("Faltan cifras: son 20"); return; }
    for (int b = 0; b < 20; b++) {
        const char c = hex_[b];
        const int v = c >= '0' && c <= '9' ? c - '0' : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
        if (v < 0) { text_state.set("Solo 0-9 y A-F"); return; }
        k.ck[b / 2] = (uint8_t)(k.ck[b / 2] << 4 | v);
    }
    k.mcc = (uint16_t)field_mcc.value();
    k.mnc = (uint16_t)field_mnc.value();
    k.alg = (uint8_t)field_alg.selected_index_value();
    // one key per network: another entry of the same network is replaced (and the one edited, if it was one, goes)
    const bool existed = i_ < *n_;
    int same = -1;
    for (int j = 0; j < *n_; j++) if (j != i_ && keys_[j].mcc == k.mcc && keys_[j].mnc == k.mnc) same = j;
    if (same >= 0) {
        keys_[same] = k;
        if (existed) {
            for (int j = i_; j + 1 < *n_; j++) keys_[j] = keys_[j + 1];
            (*n_)--;
        }
    } else if (existed) {
        keys_[i_] = k;
    } else {
        if (*n_ >= tetra_dv_status_t::KEYS) { text_state.set("No caben mas"); return; }
        keys_[(*n_)++] = k;
    }
    write_keys(keys_, *n_);
    if (changed_) changed_();
    nav_.pop();
}

void TetraKeyEditView::focus() {
    field_key.focus();
}

// ---------------------------------------------------------------------------------------------------------------
// Main view

TetraDvView::TetraDvView(NavigationView& nav)
    : nav_{nav} {
    baseband::run_image(portapack::spi_flash::image_tag_t{'P', 'T', 'D', 'V'});

    add_children({&field_frequency, &field_volume, &top_, &cell_, &signal_, &call_, &active_, &history_,
                  &button_groups, &button_search, &button_info, &button_settings});

    // groups kept on the SD card: "1001,1002"
    {
        auto parse = [](const std::string& str, uint32_t* out, int max) {
            int k = 0;
            uint32_t v = 0;
            bool have = false;
            for (char c : str + ",") {
                if (c >= '0' && c <= '9') { v = v * 10 + (uint32_t)(c - '0'); have = true; }
                else {
                    if (have && v && k < max) out[k++] = v;
                    v = 0; have = false;
                }
            }
        };
        parse(saved_seen_, seen_, LIST_GROUPS);
        // "hz:n,hz:n"
        {
            int k = 0;
            uint32_t v = 0, hz = 0;
            for (char ch : saved_cells_ + ",") {
                if (ch >= '0' && ch <= '9') v = v * 10 + (uint32_t)(ch - '0');
                else if (ch == ':') { hz = v; v = 0; }
                else { if (hz && k < MAX_USED) used_[k++] = {hz, v ? v : 1U}; hz = v = 0; }
            }
        }
        parse(saved_groups_, chosen_, MAX_GROUPS);
        parse(saved_members_, members_, MAX_MEMBERS);
        {
            int k = 0;
            uint32_t v = 0, hz = 0;
            for (char ch : saved_cellids_ + ",") {
                if (ch >= '0' && ch <= '9') v = v * 10 + (uint32_t)(ch - '0');
                else if (ch == ':') { hz = v; v = 0; }
                else { if (hz && k < MAX_IDS) ids_[k++] = {hz, (uint8_t)v}; hz = v = 0; }
            }
        }
        // the chosen ones are always in the list
        for (int i = MAX_GROUPS - 1; i >= 0; i--)
            if (chosen_[i]) note_group(chosen_[i]);
        seen_dirty_ = false;
    }
    load_names();
    load_positions();

    field_frequency.on_edit_shown = [this]() { set_orientation(false); };   // the keypad is portrait
    // any frequency change (search, keypad, USB shell): the M4 starts over
    field_frequency.updated = [this](rf::Frequency) {
        retune_seq_++;
        if (m4_status_) m4_status_->retune_seq = retune_seq_;
    };
    field_frequency.set_step(6250);
    if (saved_freq_) field_frequency.set_value(saved_freq_);

    button_groups.on_select = [this](Button&) {
        set_orientation(false);
        nav_.push<TetraGroupsView>(seen_, LIST_GROUPS, chosen_, names_, n_names_, filter_on_, [this](const uint32_t* g, bool filter) {
            for (int i = 0; i < MAX_GROUPS; i++) chosen_[i] = g[i];
            filter_on_ = filter;
            apply_filter();
            save();
            update_cards();
        });
    };
    button_search.on_select = [this](Button&) { start_search(); };
    button_info.on_select = [this](Button&) {
        set_orientation(false);
        info_view_ = nav_.push<TetraInfoView>(info_, &map_zoom_, &map_filter_, &map_age_);
        nav_.set_on_pop([this]() { info_view_ = nullptr; });
    };
    button_settings.on_select = [this](Button&) {
        set_orientation(false);
        nav_.push<TetraSettingsView>(!auto_search_ ? 2 : stay_ ? 1 : 0, search_lo_, search_hi_, &priv_mode_, &wake_call_, [this](uint8_t a, uint32_t l, uint32_t h) {
            auto_search_ = a != 2U; stay_ = a == 1U; search_lo_ = l; search_hi_ = h;
            save();
        }, [this]() {
            // to the direct mode: this view goes (its baseband with it), the DMO view starts its own
            save();
            auto& nav = nav_;
            nav.replace<TetraDmoView>();
        }, &orient_, [this]() {
            nav_.push<TetraKeysView>(keys_, &n_keys_, [this]() { keys_seq_ += 2U; });   // the M4 gets them again
        });
    };

    // filter and sampling rate always the receiver's own: Mayhem's app settings (rx_tetra_dv.ini) keep the ones in use
    // when the view closes, the search's 2.5 MHz filter included (closed during a search to go to the direct mode)
    receiver_model.set_sampling_rate(3072000);
    receiver_model.set_baseband_bandwidth(1750000);
    // gains and volume as they were left
    if (saved_lna_ != 0xFF) receiver_model.set_lna(saved_lna_);
    if (saved_vga_ != 0xFF) receiver_model.set_vga(saved_vga_);
    if (saved_amp_ != 0xFF) receiver_model.set_rf_amp(saved_amp_ != 0);
    if (saved_volume_ != 0xFF) field_volume.set_value(saved_volume_);
    // screen as it was left
    if (saved_screen_ != 0xFF) {
        using persistent_memory::backlight_timeout_t;
        persistent_memory::set_config_backlight_timer(persistent_memory::backlight_config_t(
            (backlight_timeout_t)(saved_screen_ ? saved_screen_ - 1 : 6), saved_screen_ != 0));
    }
    if (saved_bright_ != 0xFF && backlight() && backlight()->levels() > 1) backlight()->set_level(saved_bright_);

    model_.freq = receiver_model.target_frequency();
    update_cards();

    audio::set_rate(audio::Rate::Hz_24000);
    audio::output::start();
    receiver_model.enable();
}

TetraDvView::~TetraDvView() {
    set_orientation(false);
    receiver_model.set_baseband_bandwidth(1750000);   // not the search's filter into rx_tetra_dv.ini
    audio::output::stop();
    receiver_model.disable();
    baseband::shutdown();
}

void TetraDvView::focus() {
    set_orientation(true);
    // from the start, as when the screen comes back on: the wheel sets the volume
    field_volume.focus();
}

// the main screen turned (orient_) or back to portrait; the touch points and the D-pad turn with it (ui_landscape_input)
void TetraDvView::set_orientation(bool on) {
    on = on && orient_ != 0U;
    if (!on && !land_) return;
    if (on) {
        if (!land_ || ui_landscape_input != orient_) {
            if (!portapack::display.set_landscape(true, orient_ == 2U)) return;   // a panel already wide
            ui_landscape_input = orient_;
            system_view_ptr->set_app_fullscreen(true);
            land_ = true;
        }
        nav_.set_parent_rect({0, 0, 320, 240});
        set_parent_rect({0, 0, 320, 240});
        field_volume.set_parent_rect({320 - 2 * 8, 0, 2 * 8, 16});
        top_.set_parent_rect({104, 0, 196, 16});
        // the cards keep their width on the left, without the history; the buttons in a column on the right
        history_.hidden(true);
        button_groups.set_parent_rect({242, 18, 76, 50});
        button_search.set_parent_rect({242, 72, 76, 50});
        button_info.set_parent_rect({242, 126, 76, 50});
        button_settings.set_parent_rect({242, 180, 76, 50});
    } else {
        ui_landscape_input = 0;
        portapack::display.set_landscape(false);
        land_ = false;
        system_view_ptr->set_app_fullscreen(false);
        field_volume.set_parent_rect({240 - 2 * 8, 0, 2 * 8, 16});
        top_.set_parent_rect({104, 0, 104, 16});
        history_.hidden(false);
        button_groups.set_parent_rect({2, 266, 57, 36});
        button_search.set_parent_rect({61, 266, 57, 36});
        button_info.set_parent_rect({120, 266, 58, 36});
        button_settings.set_parent_rect({180, 266, 58, 36});
    }
    portapack::display.fill_rectangle(portapack::display.screen_rect(), Color::black());
    system_view_ptr->set_dirty();
}

void TetraDvView::save() {
    std::string g;
    for (int i = 0; i < MAX_GROUPS; i++)
        if (chosen_[i]) g += (g.empty() ? "" : ",") + to_string_dec_uint(chosen_[i]);
    saved_groups_ = g;
    std::string sn;
    for (int i = 0; i < LIST_GROUPS; i++)
        if (seen_[i]) sn += (sn.empty() ? "" : ",") + to_string_dec_uint(seen_[i]);
    saved_seen_ = sn;
    std::string cl;
    for (int i = 0; i < MAX_USED; i++)
        if (used_[i].hz) cl += (cl.empty() ? "" : ",") + to_string_dec_uint(used_[i].hz) + ":" + to_string_dec_uint(used_[i].n);
    saved_cells_ = cl;
    std::string mb;
    for (int i = 0; i < MAX_MEMBERS; i++)
        if (members_[i]) mb += (mb.empty() ? "" : ",") + to_string_dec_uint(members_[i]);
    saved_members_ = mb;
    members_dirty_ = false;
    std::string ci;
    for (int i = 0; i < MAX_IDS; i++)
        if (ids_[i].hz) ci += (ci.empty() ? "" : ",") + to_string_dec_uint(ids_[i].hz) + ":" + to_string_dec_uint(ids_[i].id);
    saved_cellids_ = ci;
    ids_dirty_ = false;
    seen_dirty_ = false;
    frames_since_save_ = 0;
    store_.save();
}

// gains or volume changed: to the SD card once they stay still for 2 s
void TetraDvView::check_radio() {
    if (++radio_check_ % 15U) return;
    const uint8_t lna = receiver_model.lna(), vga = receiver_model.vga();
    const uint8_t amp = receiver_model.rf_amp() ? 1 : 0;
    const uint8_t vol = receiver_model.normalized_headphone_volume();
    if (field_volume.value() != vol) field_volume.set_value(vol);   // set by the wheel with the screen off
    const auto bl = persistent_memory::config_backlight_timer();
    const uint8_t scr = bl.timeout_enabled() ? (uint8_t)bl.timeout_enum() + 1U : 0U;
    const uint8_t bri = (backlight() && backlight()->levels() > 1) ? (uint8_t)backlight()->level() : saved_bright_;
    if (lna != saved_lna_ || vga != saved_vga_ || amp != saved_amp_ || vol != saved_volume_ || scr != saved_screen_ ||
        bri != saved_bright_) {
        if (lna != saved_lna_ || vga != saved_vga_ || amp != saved_amp_) {   // other gains: other levels
            floor_p_ = 0.0f;
            for (auto& k : poor_) k = {};
        }
        saved_lna_ = lna; saved_vga_ = vga; saved_amp_ = amp; saved_volume_ = vol;
        saved_screen_ = scr; saved_bright_ = bri;
        radio_dirty_ = 1;
    } else if (radio_dirty_ && ++radio_dirty_ > 8U) {
        radio_dirty_ = 0;
        save();
    }
}

void TetraDvView::apply_filter() {
    if (!m4_status_) return;
    for (int i = 0; i < MAX_GROUPS; i++) {
        const uint32_t g = filter_on_ ? chosen_[i] : 0U;
        if (i < 8) m4_status_->filter_gssi[i] = g;
        else m4_status_->filter_more[i - 8] = g;
    }
}

// /TETRA/grupos.txt: "1001=Grupo A" per line ('#' comments)
void TetraDvView::load_names() {
    n_names_ = load_name_file(u"/TETRA/grupos.txt", names_, MAX_NAMES);
    n_cell_names_ = load_name_file(u"/TETRA/celulas.txt", cell_names_, MAX_CELL_NAMES);
    load_keys();
}

// /TETRA/claves.txt: a network's cipher key the user has, one per line: "214 1 TEA2 0123456789ABCDEF0123" (MCC, MNC,
// cipher, the static or common cipher key in 20 hex digits; '#' comments). Nothing here finds a key
void TetraDvView::load_keys() {
    n_keys_ = 0;
    File f;
    if (!f.open(u"/TETRA/claves.txt")) {
        std::string line;
        char buf[64];
        bool eof = false;
        while (!eof && n_keys_ < tetra_dv_status_t::KEYS) {
            auto r = f.read(buf, sizeof(buf));
            if (r.is_error() || *r == 0) { eof = true; buf[0] = '\n'; }
            const size_t n = (r.is_error() || *r == 0) ? 1 : *r;
            for (size_t i = 0; i < n && n_keys_ < tetra_dv_status_t::KEYS; i++) {
                const char ch = buf[i];
                if (ch != '\n' && ch != '\r') { if (line.size() < 80) line += ch; continue; }
                // four words: MCC, MNC, TEAn, the key
                std::string w[4];
                int nw = 0;
                for (size_t k = 0; k < line.size() && line[0] != '#'; k++) {
                    const char c = line[k];
                    if (c == ' ' || c == '\t' || c == ',' || c == ';') { if (nw < 4 && !w[nw].empty()) nw++; continue; }
                    if (nw < 4) w[nw] += c;
                }
                if (nw < 4 && !w[nw].empty()) nw++;
                line.clear();
                if (nw != 4 || w[3].size() != 20 || w[2].size() != 4 || (w[2][0] != 'T' && w[2][0] != 't')) continue;
                const char a = w[2][3];
                if (a < '1' || a > '3') continue;
                tetra_dv_status_t::Key k{};
                bool ok = true;
                for (char c : w[0]) { if (c < '0' || c > '9') ok = false; k.mcc = (uint16_t)(k.mcc * 10 + (c - '0')); }
                for (char c : w[1]) { if (c < '0' || c > '9') ok = false; k.mnc = (uint16_t)(k.mnc * 10 + (c - '0')); }
                for (int b = 0; b < 20; b++) {
                    const char c = w[3][b];
                    const int v = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
                    if (v < 0) { ok = false; break; }
                    k.ck[b / 2] = (uint8_t)(k.ck[b / 2] << 4 | v);
                }
                if (!ok) continue;
                k.alg = (uint8_t)(a - '0');
                keys_[n_keys_++] = k;
            }
        }
    }
    keys_seq_ += 2U;   // odd values never: 0 is the M4's "none sent yet"
}

// the keys to the M4: again whenever its copy is not this one (a new key file, or the M4 started again)
void TetraDvView::send_keys(tetra_dv_status_t* s) {
    if (s->keys_seq == keys_seq_) return;
    for (int i = 0; i < tetra_dv_status_t::KEYS; i++) {
        const tetra_dv_status_t::Key k = i < n_keys_ ? keys_[i] : tetra_dv_status_t::Key{};
        s->keys[i].mcc = k.mcc; s->keys[i].mnc = k.mnc; s->keys[i].alg = k.alg;
        for (int b = 0; b < 10; b++) s->keys[i].ck[b] = k.ck[b];
    }
    s->keys_seq = keys_seq_;
}

void TetraDvView::note_id(uint32_t hz, uint8_t id) {
    if (!hz) return;
    int i = 0;
    while (i < MAX_IDS && ids_[i].hz && ids_[i].hz != hz) i++;
    if (i == MAX_IDS) i = MAX_IDS - 1;
    if (ids_[i].hz == hz && ids_[i].id == id) return;
    ids_[i] = {hz, id};
    ids_dirty_ = true;
}

int TetraDvView::cell_id_of(uint32_t hz) const {
    for (int i = 0; i < MAX_IDS; i++)
        if (ids_[i].hz && (ids_[i].hz > hz ? ids_[i].hz - hz : hz - ids_[i].hz) <= 3000U) return ids_[i].id;
    return -1;
}

const char* TetraDvView::cell_name(uint16_t la) const {
    for (int i = 0; i < n_cell_names_; i++)
        if (cell_names_[i].gssi == la) return cell_names_[i].name;
    return nullptr;
}

// "number=name" per line ('#' comments)
int TetraDvView::load_name_file(const std::filesystem::path& path, GroupName* out, int max) {
    File f;
    if (f.open(path)) return 0;
    int n_out = 0;
    std::string line;
    char buf[64];
    bool eof = false;
    while (!eof && n_out < max) {
        auto r = f.read(buf, sizeof(buf));
        if (r.is_error() || *r == 0) { eof = true; buf[0] = '\n'; }
        const size_t n = (r.is_error() || *r == 0) ? 1 : *r;
        for (size_t i = 0; i < n && n_out < max; i++) {
            const char ch = buf[i];
            if (ch != '\n' && ch != '\r') { if (line.size() < 40) line += ch; continue; }
            const size_t eq = line.find('=');
            if (!line.empty() && line[0] != '#' && eq != std::string::npos && eq > 0) {
                uint32_t g = 0;
                bool digit = false;
                for (size_t k = 0; k < eq; k++)
                    if (line[k] >= '0' && line[k] <= '9') { g = g * 10 + (uint32_t)(line[k] - '0'); digit = true; }
                if (digit) {
                    GroupName& gn = out[n_out++];
                    gn.gssi = g;
                    size_t k = 0;
                    for (size_t j = eq + 1; j < line.size() && k < sizeof(gn.name) - 1; j++)
                        if (k || line[j] != ' ') gn.name[k++] = line[j];
                    gn.name[k] = 0;
                }
            }
            line.clear();
        }
    }
    return n_out;
}

// the speech codebooks from the firmware's room into the M4's RAM (once); false: the user has not put them in
static bool copy_tables(int16_t* const lsp[3], int16_t* gain) {
    static const uint32_t sizes[3] = {768, 1536, 2048};
    const int16_t* src = tetra_tables::get();
    if (!src) return false;
    for (int t = 0; t < 3; t++) { std::memcpy(lsp[t], src, sizes[t] * sizeof(int16_t)); src += sizes[t]; }
    std::memcpy(gain, src, tetra_tables::GAIN * sizeof(int16_t));
    return true;
}

void TetraDvView::load_lsp(tetra_dv_status_t& s) {
    const bool ok = copy_tables(s.lsp_cb, s.gain_cb);
    if (s.tea_tab) std::memcpy(s.tea_tab, tetra_tea_tables, sizeof(tetra_tea_tables));   // and the ciphers' tables
    __atomic_thread_fence(__ATOMIC_RELEASE);
    s.lsp_loaded = ok ? 1 : 2;
}

// a talker heard in a chosen group, most recent first
void TetraDvView::note_member(uint32_t ssi) {
    if (!ssi || members_[0] == ssi) return;
    bool known = false;
    for (int i = 0; i < MAX_MEMBERS; i++) known |= members_[i] == ssi;
    if (!known) members_dirty_ = true;
    int i = 0;
    while (i < MAX_MEMBERS - 1 && members_[i] != ssi) i++;
    for (; i > 0; i--) members_[i] = members_[i - 1];
    members_[0] = ssi;
    push_members();
}

void TetraDvView::log_private(const tetra_dv_status_t& s) {
    if (s.priv_seen == priv_seen_) return;
    priv_seen_ = s.priv_seen;
    if (s.priv_last_a == priv_log_a_ && s.priv_last_b == priv_log_b_ && frames_running_ - priv_log_frames_ < 20U * 60U) return;
    priv_log_a_ = s.priv_last_a; priv_log_b_ = s.priv_last_b; priv_log_frames_ = frames_running_;
    log_line(u"/TETRA/privadas.txt", u"/TETRA/privadas.old", now_str() + "  " + to_string_dec_uint(s.priv_last_a) + " -> " +
             to_string_dec_uint(s.priv_last_b) + "  " + mhz(receiver_model.target_frequency()) +
             (s.priv_last_data ? "  datos" : "  voz"));
}

// a short data / status message: to /TETRA/sds.txt; a LIP short location report also to the positions
void TetraDvView::on_sds(const tetra_dv_status_t::Sds& e) {
    info_.sds_count++;
    info_.seq++;
    std::string hex;
    const unsigned nb = e.nbits > 384U ? 384U : e.nbits;
    for (unsigned i = 0; i < (nb + 7U) / 8U; i++) hex += to_string_hex(e.data[i], 2);
    static const char* const TYPE[5] = {"datos-1", "datos-2", "datos-3", "datos-4", "estado"};
    std::string line = now_str() + "  " + to_string_dec_uint(e.from) + " -> " + to_string_dec_uint(e.to) + "  " +
                       TYPE[e.type < 5 ? e.type : 4] + "  " + to_string_dec_uint(e.nbits) + " bits  " + hex;
    TetraInfo::Pos q{};
    if (e.type == 3U && lip_short(e.data, nb, q) && (q.lat || q.lon)) {   // 0,0: no fix
        rtc::RTC dt;
        rtc_time::now(dt);
        q.issi = e.from ? e.from : e.to;
        q.at_s = info_.now_s;
        q.hh = dt.hour(); q.mm = dt.minute();
        // newest first, one per terminal
        int i = 0;
        while (i < info_.n_pos && info_.pos[i].issi != q.issi) i++;
        if (i == info_.n_pos && info_.n_pos < TetraInfo::MAX_POS) info_.n_pos++;
        if (i >= TetraInfo::MAX_POS) i = TetraInfo::MAX_POS - 1;
        for (; i > 0; i--) info_.pos[i] = info_.pos[i - 1];
        info_.pos[0] = q;
        info_.lip_count++;
        const std::string pos = deg6(q.lat) + "," + deg6(q.lon);
        line += "  LIP " + pos;
        log_line(u"/TETRA/posiciones.txt", u"/TETRA/posiciones.old",
                 now_str() + "  " + to_string_dec_uint(q.issi) + "  " + pos + "  error " + to_string_dec_uint(q.err) +
                     "  vel " + to_string_dec_uint(q.vel) + "  rumbo " + to_string_dec_uint(q.dir * 225U / 10U));
    }
    log_line(u"/TETRA/sds.txt", u"/TETRA/sds.old", line);
}

// the last positions logged (end of /TETRA/posiciones.txt), as old ones: the map is not empty after a restart.
// Line: "dd/mm hh:mm:ss  ISSI  lat,lon  error e  vel v  rumbo r"
void TetraDvView::load_positions() {
    File f;
    if (f.open(u"/TETRA/posiciones.txt")) return;
    const uint64_t size = f.size();
    const uint64_t from = size > 12288U ? size - 12288U : 0U;
    f.seek(from);
    std::string line;
    char buf[128];
    bool first = from != 0;   // a cut line at the start
    while (true) {
        auto r = f.read(buf, sizeof(buf));
        if (r.is_error() || *r == 0) break;
        for (size_t i = 0; i < *r; i++) {
            const char ch = buf[i];
            if (ch != '\n') { if (line.size() < 100) line += ch; continue; }
            if (first) { first = false; line.clear(); continue; }
            // fields: date, time, ISSI, "lat,lon"
            uint32_t issi = 0;
            int32_t v[2] = {0, 0};
            int field = 0, sgn = 1, k = 0;
            bool frac = false;
            uint32_t ip = 0, fp = 0, fd = 0;
            size_t j = 0;
            while (j < line.size() && field < 3) {   // skip date and time, read the ISSI
                while (j < line.size() && line[j] == ' ') j++;
                const size_t s0 = j;
                while (j < line.size() && line[j] != ' ') j++;
                if (field == 2) for (size_t t = s0; t < j; t++) if (line[t] >= '0' && line[t] <= '9') issi = issi * 10 + (uint32_t)(line[t] - '0');
                field++;
            }
            while (j < line.size() && line[j] == ' ') j++;
            for (; j < line.size() && k < 2; j++) {
                const char d = line[j];
                if (d == '-') sgn = -1;
                else if (d == '.') frac = true;
                else if (d >= '0' && d <= '9') { if (frac) { if (fd < 6) { fp = fp * 10 + (uint32_t)(d - '0'); fd++; } } else ip = ip * 10 + (uint32_t)(d - '0'); }
                else {
                    while (fd < 6) { fp *= 10; fd++; }
                    v[k++] = sgn * (int32_t)(ip * 1000000U + fp);
                    sgn = 1; frac = false; ip = fp = fd = 0;
                    if (d == ' ') break;
                }
            }
            uint8_t hh = 0, mm = 0;
            if (line.size() > 11 && line[8] == ':') {
                hh = (uint8_t)((line[6] - '0') * 10 + (line[7] - '0'));
                mm = (uint8_t)((line[9] - '0') * 10 + (line[10] - '0'));
            }
            line.clear();
            if (!issi || k < 2 || (!v[0] && !v[1])) continue;
            TetraInfo::Pos q{};
            q.issi = issi; q.lat = v[0]; q.lon = v[1]; q.hh = hh; q.mm = mm;
            q.at_s = 0xFFFFFFFFU;   // before this start: old
            int n = 0;
            while (n < info_.n_pos && info_.pos[n].issi != issi) n++;
            if (n == info_.n_pos && info_.n_pos < TetraInfo::MAX_POS) info_.n_pos++;
            if (n >= TetraInfo::MAX_POS) n = TetraInfo::MAX_POS - 1;
            for (; n > 0; n--) info_.pos[n] = info_.pos[n - 1];
            info_.pos[0] = q;
        }
    }
}

// the INFO screen's data from the status
void TetraDvView::fill_info(const tetra_dv_status_t& s) {
    TetraInfo& i = info_;
    uint32_t h = 0;
    auto set = [&h](auto& dst, auto v) { if (dst != (decltype(dst))v) { dst = v; h++; } };
    set(i.synced, model_.synced);
    set(i.mcc, s.mcc); set(i.mnc, s.mnc); set(i.cc, s.colour_code);
    set(i.la, s.cell_la); set(i.services, s.cell_services); set(i.rxlev_min, s.cell_rxlev_min);
    set(i.txpwr_max, s.cell_txpwr_max); set(i.cck, s.cell_cck);
    set(i.main_hz, s.main_hz); set(i.freq, receiver_model.target_frequency());
    set(i.power_db10, (int16_t)(s.power_db10 / 10 * 10)); set(i.quality, (uint8_t)(s.quality / 5 * 5));
    set(i.afc_hz, s.afc_hz / 10 * 10);
    set(i.res_enc, s.res_enc); set(i.res_clear, s.res_clear / 50 * 50);
    set(i.sig_good, s.sig_good / 50 * 50); set(i.sig_bad, s.sig_bad);
    set(i.priv_seen, s.priv_seen);
    set(i.cal_ppb, persistent_memory::correction_ppb());
    set(i.n_keys, n_keys_); set(i.key_state, s.key_state); set(i.decrypted, s.decrypted); set(i.dec_slots, s.dec_slots / 10 * 10);
    i.now_s = frames_running_ / 60U;
    for (int k = 0; k < MAX_GROUPS; k++) i.chosen[k] = chosen_[k];
    // who talks in which group: the terminal -> group map (newest first)
    for (int t = 0; t < 8; t++) {
        const uint32_t g = s.active_gssi[t], who = s.active_party[t];
        if (!g || !who || (s.active_flags[t] & 8U)) continue;
        int k = 0;
        while (k < i.n_ig && i.ig[k].issi != who) k++;
        if (k < i.n_ig && i.ig[k].gssi == g) continue;
        if (k == i.n_ig && i.n_ig < TetraInfo::MAX_IG) i.n_ig++;
        if (k >= TetraInfo::MAX_IG) k = TetraInfo::MAX_IG - 1;
        for (; k > 0; k--) i.ig[k] = i.ig[k - 1];
        i.ig[0] = {who, g};
    }
    set(i.syscode, s.cell_syscode); set(i.opt_flag, s.cell_opt_flag); set(i.hyper_cck, s.cell_cck ? s.cell_hyper_cck : (uint16_t)0);
    set(i.subclass, s.cell_subclass); set(i.opt_val, s.cell_opt_val);
    set(i.map_hz, receiver_model.target_frequency()); set(i.resel, s.resel);
    for (int t = 0; t < 4; t++) {
        set(i.slot_state[t], s.slot_state[t]); set(i.slot_gssi[t], s.slot_gssi[t]);
        set(i.slot_party[t], s.slot_party[t]); set(i.slot_priv[t], s.slot_priv[t]);
    }
    // allocations on other carriers: newest first, one per carrier + group, forgotten after 60 s
    if (s.alloc_seq != alloc_map_seen_) {
        alloc_map_seen_ = s.alloc_seq;
        const uint32_t f = receiver_model.target_frequency();
        if (s.alloc_hz && (s.alloc_hz > f ? s.alloc_hz - f : f - s.alloc_hz) > 3000U) {
            int k = 0;
            while (k < i.n_alloc && !(i.alloc[k].hz == s.alloc_hz && i.alloc[k].gssi == s.alloc_gssi)) k++;
            if (k == i.n_alloc && i.n_alloc < 6) i.n_alloc++;
            if (k >= 6) k = 5;
            for (; k > 0; k--) i.alloc[k] = i.alloc[k - 1];
            i.alloc[0] = {s.alloc_hz, s.alloc_gssi, s.alloc_ts, s.alloc_priv, 0};
            h++;
        }
    }
    if (++alloc_tick_ >= 5U) {   // status at 5 Hz: a second
        alloc_tick_ = 0;
        for (int k = 0; k < i.n_alloc; k++) if (i.alloc[k].age_s < 255U) { i.alloc[k].age_s++; h++; }
        while (i.n_alloc > 0 && i.alloc[i.n_alloc - 1].age_s > 60U) i.n_alloc--;
    }
    const int n = n_nb_ < 8 ? n_nb_ : 8;
    set(i.n_nb, n);
    for (int k = 0; k < n; k++) { set(i.nb[k].hz, nb_[k].hz); set(i.nb[k].la, nb_[k].la); set(i.nb[k].id, nb_[k].id); }
    if (h) i.seq++;
    // short data
    if (!sds_r_set_) { sds_r_ = s.sds_w; sds_r_set_ = true; }
    if (s.sds_w - sds_r_ > 4U) sds_r_ = s.sds_w - 4U;
    while (sds_r_ != s.sds_w) on_sds(s.sds[sds_r_++ & 3U]);
}

void TetraDvView::push_members() {
    if (!m4_status_) return;
    for (int i = 0; i < MAX_MEMBERS && i < 32; i++) m4_status_->members[i] = members_[i];
    m4_status_->priv_mode = priv_mode_;
}

void TetraDvView::note_group(uint32_t g) {
    if (!g || seen_[0] == g) return;
    {
        bool known = false;
        for (int i = 0; i < LIST_GROUPS; i++) known |= seen_[i] == g;
        if (!known) seen_dirty_ = true;   // a new group: to the SD card (the order alone is not worth a write)
    }
    int i = 0;
    while (i < LIST_GROUPS - 1 && seen_[i] != g) i++;
    for (; i > 0; i--) seen_[i] = seen_[i - 1];
    seen_[0] = g;
}

void TetraDvView::update_cards() {
    int n = 0;
    std::string f;
    for (int i = 0; i < MAX_GROUPS; i++)
        if (chosen_[i]) { f += (n ? ", " : "") + to_string_dec_uint(chosen_[i]); n++; }
    model_.filter_text = !n ? "escuchando todos los grupos"
                         : filter_on_ ? "filtro: " + f
                                      : "todos los grupos (guardado: " + f + ")";
    if (model_.filter_text.size() > 44) model_.filter_text = model_.filter_text.substr(0, 41) + "...";
    top_.update(); cell_.update(); signal_.update(); call_.update(); active_.update(); history_.update();
}

// a call ended: to the history (if it lasted)
void TetraDvView::end_call() {
    trip("LLAMADA " + (model_.gssi ? to_string_dec_uint(model_.gssi) : "m" + to_string_dec_uint(model_.marker)) + "  " +
         to_string_dec_uint(model_.secs) + " s" + (voice_quiet_ == 0xFFFFU ? "  sin voz" : "") + "  calidad " + to_string_dec_uint(model_.quality));
    if (model_.secs >= 1) {
        for (int i = HISTORY - 1; i > 0; i--) model_.past[i] = model_.past[i - 1];
        rtc::RTC dt;
        rtc_time::now(dt);
        model_.past[0] = {dt.hour(), dt.minute(), model_.priv ? model_.priv_a : model_.gssi, model_.secs, model_.priv};
        if (model_.n_past < HISTORY) model_.n_past++;
    }
    model_.playing = false;
    model_.secs = 0;
    call_frames_ = 0;
}

// ---------------------------------------------------------------------------------------------------------------
// Cell search, 60 times a second: keep the carrier while it gives BSCHs; after 6 s without, sweep the band's power
// in 12.5 kHz steps (1 MHz a shot), then try the strongest carriers until one gives a BSCH (3 s each).

// The HackRF's crystal is off by up to some 20 ppm and drifts with temperature; a TETRA cell's main carrier is where it
// says (SYSINFO). Tuned exactly there, in a good signal and no call, the demodulator's frequency offset (AFC) is the
// HackRF's own error: averaged 10 s, it corrects Mayhem's clock (ppb, kept) by 70 % of it, at most 2 ppm a step (the demodulator follows it), so
// the next carrier is found at once. A step every 30 s while off, every 5 minutes once within 300 Hz. The sign is found
// by the first step (an error that grew: the other way), and a correction that changes nothing (a board on an
// external reference) is given up after three steps.
void TetraDvView::calibrate(const tetra_dv_status_t* s, uint32_t f) {
    if (cal_off_ || model_.playing || s->quality < 80U || !s->locked) { cal_n_ = 0; cal_sum_ = 0; return; }
    if (cal_wait_) { cal_wait_--; return; }
    cal_sum_ += s->afc_hz;
    if (++cal_n_ < 10U * 60U) return;
    const int32_t err = (int32_t)(cal_sum_ / (int64_t)cal_n_);
    cal_sum_ = 0; cal_n_ = 0;
    const int32_t a = err < 0 ? -err : err;
    const int32_t was = cal_last_err_ < 0 ? -cal_last_err_ : cal_last_err_;
    // only after a step: from a small error, a drift says nothing of the sign
    if (cal_steps_ && was > 300) {
        if (a > was + was / 4) {                         // grew: the wrong way, back and the other way round
            cal_sign_ = (int8_t)-cal_sign_;
        } else if (a > (was * 9) / 10) {    // no change: the correction does not reach this clock
            if (cal_steps_ >= 3U) {                      // given up: Mayhem's correction as it was
                cal_off_ = true;
                persistent_memory::set_correction_ppb(cal_start_ppb_);
                portapack::clock_manager.set_reference_ppb(cal_start_ppb_);
                return;
            }
        }
    }
    if (a <= 300) { cal_wait_ = 5U * 60U * 60U; cal_last_err_ = err; return; }
    // ppb of the error at this frequency, 70 % of it, at most 2 ppm a step and 30 ppm in all
    int64_t step = (int64_t)err * 1000000000LL / (int64_t)f * 7 / 10 * cal_sign_;
    if (step > 2000) step = 2000;
    if (step < -2000) step = -2000;
    if (!cal_steps_) cal_start_ppb_ = persistent_memory::correction_ppb();
    int32_t ppb = persistent_memory::correction_ppb() + (int32_t)step;
    if (ppb > 30000) ppb = 30000;
    if (ppb < -30000) ppb = -30000;
    persistent_memory::set_correction_ppb(ppb);
    portapack::clock_manager.set_reference_ppb(ppb);
    cal_last_err_ = err;
    cal_steps_++;
    cal_wait_ = 30U * 60U;
}

// keep_cell: another carrier of the same cell (trunking): the M4 keeps its scrambling code
void TetraDvView::tune(uint32_t f, bool keep_cell) {
    if (m4_status_) {
        m4_status_->retune_keep_cell = keep_cell ? 1 : 0;
        sig_good_at_ = m4_status_->sig_good; sig_bad_at_ = m4_status_->sig_bad;   // a new carrier: judged from now
    }
    fail_frames_ = 0; fail_secs_ = 0;
    field_frequency.set_value(f);
}

// search state for the USB shell (read_memory; address from application.map): frames, state, shot, candidates,
// candidate tried, verify frames, frames without a cell, spectra received
extern "C" { volatile uint32_t tetra_ui_dbg[8] __attribute__((used)); }

void TetraDvView::start_search() {
    if (search_lo_ >= search_hi_) return;
    follow_clear();
    search_ = Search::Power;
    n_cand_ = 0;
    power_min_ = 1e30f;
    shot_lo_ = search_lo_;
    shot_wait_ = 0;
    receiver_model.set_baseband_bandwidth(2500000);   // the shot uses +-1 MHz around the tuner's LO
    if (m4_status_) { m4_status_->fft_mode = 1; shot_seq_ = m4_status_->fft_seq; }
    tune(shot_lo_ + 768000U);                         // the LO is 768 kHz below the target frequency
    model_.searching = true;
}

// keep the 8 strongest; a carrier also shows in the channels next to it: of two candidates less than 50 kHz apart
// only the stronger is kept
void TetraDvView::add_cand(uint32_t f, float p) {
    if (p < power_min_) power_min_ = p;
    int near = -1;
    for (int i = 0; i < n_cand_; i++)
        if ((f > cand_[i].f ? f - cand_[i].f : cand_[i].f - f) < 50000U) near = i;
    if (near >= 0) {
        // the 25 kHz grid first: a carrier half a channel off it only when clearly (1 dB) stronger there
        const bool grid = (f - search_lo_) % 25000U == 0U, was_grid = (cand_[near].f - search_lo_) % 25000U == 0U;
        const float w = grid == was_grid ? 1.0f : grid ? 1.26f : 1.0f / 1.26f;
        if (p * w > cand_[near].p) {         // replace it, then move it up
            int i = near;
            while (i > 0 && cand_[i - 1].p < p) { cand_[i] = cand_[i - 1]; i--; }
            cand_[i] = {f, p};
        }
    } else if (n_cand_ < 8 || p > cand_[7].p) {
        int i = n_cand_ < 8 ? n_cand_++ : 7;
        while (i > 0 && cand_[i - 1].p < p) { cand_[i] = cand_[i - 1]; i--; }
        cand_[i] = {f, p};
    }
}

// spectrum done: the carriers clearly above the noise (8 dB), cells used before first, then tried one by one
void TetraDvView::end_spectrum() {
    if (m4_status_) m4_status_->fft_mode = 0;
    receiver_model.set_baseband_bandwidth(1750000);
    while (n_cand_ > 0 && cand_[n_cand_ - 1].p < power_min_ * 6.3f) n_cand_--;
    int k = 0;
    for (int i = 0; i < n_cand_; i++) {
        bool used = false;
        for (int u = 0; u < MAX_USED; u++)
            if (used_[u].hz && (used_[u].hz > cand_[i].f ? used_[u].hz - cand_[i].f : cand_[i].f - used_[u].hz) <= 12500U) {
                used = true;
                cand_[i].f = used_[u].hz;      // its exact carrier
            }
        if (used) { const Cand t = cand_[i]; for (int j = i; j > k; j--) cand_[j] = cand_[j - 1]; cand_[k++] = t; }
    }
    i_cand_ = 0;
    if (!n_cand_) { search_ = Search::Track; frames_no_cell_ = 0; model_.searching = false; return; }
    search_ = Search::Verify;
    verify_frames_ = 0;
    tune(cand_[0].f);
}

// a cell held for 30 s: one more use (once per stay), the most used first, the least used replaced
void TetraDvView::note_cell(uint32_t hz) {
    if (!hz || hz == used_noted_f_) return;
    used_noted_f_ = hz;
    int i = 0;
    while (i < MAX_USED && used_[i].hz && used_[i].hz != hz) i++;
    if (i == MAX_USED) i = MAX_USED - 1;
    if (used_[i].hz != hz) used_[i] = {hz, 0};
    if (used_[i].n < 9999U) used_[i].n++;
    while (i > 0 && used_[i - 1].n <= used_[i].n) { std::swap(used_[i - 1], used_[i]); i--; }
    save();
}

// quick search: the neighbours of the last cell (signal lost) and the cells used before, 3 s each; the whole band
// after them
void TetraDvView::search_known(bool with_neighbours) {
    follow_clear();
    n_cand_ = 0;
    auto add = [this](uint32_t hz, float p) {
        if (!hz || n_cand_ >= 8) return;
        for (int k = 0; k < n_cand_; k++) if (cand_[k].f == hz) return;
        if (hz < search_lo_ || hz > search_hi_) return;   // only the band chosen in AJUSTES
        cand_[n_cand_++] = {hz, p};
    };
    // the 4 neighbours heard strongest when last measured first (not measured yet: in the network's order, after)
    if (with_neighbours) {
        bool taken[MAX_NB] = {};
        for (int c = 0; c < 4 && c < n_nb_; c++) {
            int best = -1;
            for (int i = 0; i < n_nb_; i++)
                if (!taken[i] && (best < 0 || nb_[i].p > nb_[best].p)) best = i;
            taken[best] = true;
            add(nb_[best].hz, nb_[best].p);
        }
    }
    for (int i = 0; i < MAX_USED; i++) add(used_[i].hz, 0.0f);
    add(saved_freq_, 0.0f);
    if (!n_cand_) { start_search(); return; }
    i_cand_ = 0;
    verify_frames_ = 0;
    sweep_after_verify_ = true;
    search_ = Search::Verify;
    model_.searching = true;
    tune(cand_[0].f);
}

void TetraDvView::on_frame() {
    tetra_dv_status_t* s = m4_status_;
    tetra_ui_dbg[0]++;
    if (!s) return;
    send_keys(s);
    s->rx_hz = follow_rx_ ? follow_rx_ : receiver_model.target_frequency();
    tetra_ui_dbg[1] = (uint32_t)search_;
    tetra_ui_dbg[2] = shot_lo_;
    tetra_ui_dbg[3] = (uint32_t)n_cand_;
    tetra_ui_dbg[4] = (uint32_t)i_cand_;
    tetra_ui_dbg[5] = verify_frames_;
    tetra_ui_dbg[6] = frames_no_cell_;
    if (model_.playing && ++call_frames_ % 60U == 0) { model_.secs++; call_.update(); }
    // a new group seen: kept on the SD card (at most every 10 s)
    if (++frames_since_save_ > 600U && (seen_dirty_ || members_dirty_ || ids_dirty_)) save();
    if (priv_sent_ != priv_mode_) { priv_sent_ = priv_mode_; if (s) s->priv_mode = priv_mode_; save(); }
    if (wake_saved_ != wake_call_) { if (wake_saved_ != 0xFF) save(); wake_saved_ = wake_call_; }
    // speech in the last half second: some good frames, not the few a 4-bit CRC lets through
    if (!model_.playing) voice_quiet_ = 0xFFFFU;
    if (++voice_frames_ >= 30U) {
        const uint32_t dg = s->good_frames - voice_good_, db = s->bad_frames - voice_bad_;
        voice_good_ = s->good_frames; voice_bad_ = s->bad_frames; voice_frames_ = 0;
        if (model_.playing && dg >= 3U && dg * 3U > db) voice_quiet_ = 0;
        else if (voice_quiet_ < 0xFFFFU) voice_quiet_++;
    }
    // a call being played, or a cell search / a change to a better cell (not the short measurements of the
    // neighbours): the screen on (when chosen) and its off timer held until it ends
    if (wake_call_ && (talking() || (model_.searching && search_ != Search::Neigh))) {
        if (EventDispatcher::is_display_sleep()) EventDispatcher::set_display_sleep(false);
        portapack::bl_tick_counter = 0;
    }
    check_radio();
    if (info_view_ && (frames_since_save_ % 30U) == 0U) info_view_->refresh();
    if (info_view_ && info_view_->map_open()) portapack::bl_tick_counter = 0;   // the map: the screen stays on
    if (map_zoom_saved_ != map_zoom_ || map_filter_sent_ != map_filter_ || map_age_sent_ != map_age_) {
        if (map_zoom_saved_ != 0xFF) save();
        map_zoom_saved_ = map_zoom_; map_filter_sent_ = map_filter_; map_age_sent_ = map_age_;
    }
    // the screen back on: the wheel goes on setting the volume (other fields by touch)
    {
        const bool asleep = EventDispatcher::is_display_sleep();
        if (was_asleep_ && !asleep && parent()) field_volume.focus();
        was_asleep_ = asleep;
    }
#if TETRA_FIRMWARE
    // started fine: the next boot may come straight here again (see NavigationView::handle_autostart)
    if (++frames_running_ == 300U) delete_file(u"/TETRA/arranque.flag");
#endif
    if (back_frames_ < 0xFFFFFFF0U) back_frames_++;
    switch (search_) {
        case Search::Track:
            if (s->time_valid && (s->mcc || s->mnc)) {
                frames_no_cell_ = 0;
                trip_track();
                network_clock();
                sweep_after_verify_ = false;
                // neighbour cells: a new serving cell starts a new table
                if (s->main_hz && s->main_hz != nb_cell_hz_) { nb_cell_hz_ = s->main_hz; n_nb_ = 0; }
                if (s->nb_seq != nb_seq_seen_) {
                    nb_seq_seen_ = s->nb_seq;
                    for (int i = 0; i < s->nb_count && i < 7; i++) {
                        const uint32_t hz = s->nb_hz[i];
                        if (!hz) continue;
                        int k = 0;
                        while (k < n_nb_ && nb_[k].hz != hz) k++;
                        if (k == n_nb_ && n_nb_ < MAX_NB) nb_[n_nb_++] = {hz, s->nb_la[i], 0.0f, s->nb_id[i]};
                        note_id(hz, s->nb_id[i]);
                    }
                    model_.n_nb = (uint8_t)n_nb_;
                }
                // trunking: a call of a chosen group (any, without a filter) allocated on another carrier
                if (s->alloc_seq != alloc_seen_) {
                    alloc_seen_ = s->alloc_seq;
                    const uint32_t f = receiver_model.target_frequency(), ah = s->alloc_hz;
                    const uint32_t d = ah > f ? ah - f : f - ah;
                    bool wanted = true, any = false;
                    for (int k = 0; k < MAX_GROUPS; k++)
                        if (filter_on_ && chosen_[k]) { if (!any) wanted = false; any = true; if (chosen_[k] == s->alloc_gssi) wanted = true; }
                    if (s->alloc_priv) {      // a private call: as AJUSTES says
                        bool member = false;
                        for (int k = 0; k < MAX_MEMBERS; k++)
                            member |= members_[k] && (members_[k] == s->alloc_a || members_[k] == s->alloc_gssi);
                        wanted = priv_mode_ == 2 || (priv_mode_ == 1 && (!any || member));
                    }
                    // left as encrypted: 30 s, unless it is said to be clear now
                    const bool just_left = s->alloc_gssi == back_gssi_ &&
                                           (back_enc_ ? back_frames_ < 30U * 60U && s->alloc_enc : back_frames_ < 8U * 60U);
                    if (ah && d > 3000U && s->alloc_enc != 1U && wanted && !s->playing && !just_left) {
                        control_f_ = f;
                        follow_to({ah, s->alloc_gssi, s->alloc_priv ? s->alloc_a : 0U, s->alloc_um, s->alloc_ts});
                        break;
                    }
                }
                // a cell failing: its bursts still come (so it is never lost) but its signalling is mostly CRC errors,
                // 5 s in a row: lost, as without bursts. A carrier with no signalling to judge (traffic) never fails
                if (++fail_frames_ >= 60U) {
                    const uint32_t good = s->sig_good - sig_good_at_, bad = s->sig_bad - sig_bad_at_;
                    sig_good_at_ = s->sig_good; sig_bad_at_ = s->sig_bad;
                    const bool failing = bad >= 3U && good * 4U < bad;
                    fail_frames_ = 0;
                    fail_secs_ = failing && !talking() ? fail_secs_ + 1U : 0U;
                    if (fail_secs_ >= 5U && auto_search_) {
                        fail_secs_ = 0;
                        synced_frames_ = 0;
                        used_noted_f_ = 0;
                        cell_lost();
                        break;
                    }
                }
                // measure the neighbours (about 70 ms each, ~1 s in all): when the serving cell gets weak (3 s), at most
                // every 20 s (10 s when poor); during a call only when the cell is about to be lost; and every 3 min
                // anyway (no call) to find a clearly better cell before this one fails
                {
                    const uint32_t f = receiver_model.target_frequency();
                    if (f != q_from_) { q_from_ = f; q_frames_ = 0; }
                    if (q_frames_ < 60U) { q_frames_++; q_avg_ = s->quality; }   // the first ones: the carrier's before still
                    q_avg_ += ((float)s->quality - q_avg_) / 120.0f;
                    // taken for its level: 8 s later its quality is known too. Worse than the one left (that this one
                    // may not have among its neighbours): back to it, and not here again for 20 min
                    if (came_f_ && (f != came_to_ || stay_ || !auto_search_)) came_f_ = 0;
                    if (came_f_ && ++came_frames_ > 8U * 60U && !talking()) {
                        const uint32_t back = came_f_;
                        came_f_ = 0;
                        const float here = judge(f, s->chan_power);
                        if (here * 1.58f < came_p_) {
                            trip("VUELVE a " + mhz(back) + ": " + mhz(f) + " " + to_string_dec_int(db_of(s->chan_power)) + " dB calidad " +
                                 to_string_dec_uint((uint32_t)q_avg_) + " (como " + to_string_dec_int(db_of(here)) + ")");
                            serving_f_ = 0;              // neither noted as bad nor as come from
                            cand_[0] = {back, came_p_};
                            cand_[1] = {f, here};
                            n_cand_ = 2;
                            i_cand_ = 0;
                            verify_frames_ = 0;
                            sweep_after_verify_ = false;
                            since_nscan_ = 0;
                            weak_frames_ = 0;
                            search_ = Search::Verify;
                            model_.searching = true;
                            tune(back);
                            break;
                        }
                    }
                }
                const bool poor = s->quality < 50U || s->power_db10 < -700;
                const bool weak = poor || s->quality < 80U || s->power_db10 < -550;
                weak_frames_ = (weak && (!talking() || s->quality < 30U)) ? weak_frames_ + 1U : 0U;
                ++since_nscan_;
                const bool due = (weak_frames_ > 3U * 60U && since_nscan_ > (poor ? 10U : 20U) * 60U) ||
                                 (!talking() && since_nscan_ > 3U * 60U * 60U);
                if (due && n_nb_ > 0 && auto_search_ && !stay_) {
                    lost_ = false;
                    since_nscan_ = 0;
                    weak_frames_ = 0;
                    serving_f_ = receiver_model.target_frequency();
                    serving_p_ = s->chan_power;
                    i_nb_ = 0;
                    search_ = Search::Neigh;
                    model_.searching = true;
                    tune(nb_[0].hz);
                    wait_ = 4;
                    break;
                }
                // a secondary (traffic) carrier: go to the cell's main carrier, where the calls are announced
                {
                    const uint32_t f = receiver_model.target_frequency(), mh = s->main_hz;
                    const uint32_t d = mh > f ? mh - f : f - mh;
                    // not in a call nor in its pauses between turns (10 s); a main carrier that didn't answer, again a
                    // minute later (it used to be given up for good: a night deaf on a secondary carrier)
                    quiet_frames_ = model_.playing ? 0U : quiet_frames_ + 1U;
                    if (redirect_failed_ && ++redirect_wait_ > 60U * 60U) redirect_failed_ = 0;
                    if (mh && d > 3000U && mh != redirect_failed_ && mh != redirect_to_ && quiet_frames_ > 10U * 60U) {
                        redirect_to_ = mh;
                        tune(mh);
                        break;
                    }
                    if (mh && d <= 3000U) redirect_to_ = 0;   // on the main carrier
                }
                const uint32_t f = receiver_model.target_frequency();
                if (f != saved_freq_) { saved_freq_ = f; save(); }
                {
                    const uint32_t mh = s->main_hz, d = mh > f ? mh - f : f - mh;
                    if (mh && d <= 3000U) { if (++synced_frames_ == 30U * 60U) note_cell(f); }
                    else synced_frames_ = 0;
                    if (mh && mh == f) calibrate(s, f);
                    else cal_n_ = 0, cal_sum_ = 0;
                }
            } else {
                synced_frames_ = 0;
                used_noted_f_ = 0;   // back to a cell later: one more use
                // with neighbours known, 2 s (on the move the cell does not come back); else 6 s
                if (auto_search_ && ++frames_no_cell_ > (n_nb_ > 0 && !sweep_after_verify_ ? 2U : 6U) * 60U) {
                    frames_no_cell_ = 0;
                    if (redirect_to_) { redirect_failed_ = redirect_to_; redirect_to_ = 0; redirect_wait_ = 0; }   // the main carrier did not answer
                    // signal lost: the known neighbours first, then the whole band
                    if (!sweep_after_verify_) {
                        cell_lost();
                    } else {
                        sweep_after_verify_ = false;
                        start_search();
                    }
                }
            }
            break;

        case Search::Power: {
            // wait for a spectrum measured at this frequency (retuned again if none comes in 1 s)
            if (s->fft_seq == shot_seq_ || s->fft_retune != retune_seq_) {
                if (++shot_wait_ > 60U) { shot_wait_ = 0; s->fft_mode = 1; retune_seq_++; s->retune_seq = retune_seq_; }
                break;
            }
            shot_seq_ = s->fft_seq;
            shot_wait_ = 0;
            tetra_ui_dbg[7]++;
            {
                const int32_t span = 1000000;
                // 12.5 kHz steps: a carrier half a channel off the 25 kHz grid (band offsets +-6.25 and +-12.5 kHz) is
                // otherwise tried 12.5 kHz away, past what the demodulator's frequency hops (+-9 kHz) reach
                for (uint32_t f = search_lo_; f <= search_hi_; f += 12500U) {
                    const int32_t off = (int32_t)(f - shot_lo_);
                    if (off < -span) continue;
                    if (off > span) break;
                    if (off > -40000 && off < 40000) continue;      // the tuner's DC offset
                    const int i0 = 128 + (off >= 0 ? (off + 6000) / 12000 : -((-off + 6000) / 12000));
                    if (i0 < 1 || i0 > 254) continue;
                    add_cand(f, s->fft_bins[i0 - 1] + s->fft_bins[i0] + s->fft_bins[i0 + 1]);
                }
            }
            model_.search_text = "espectro " + mhz(shot_lo_) + " MHz";
            model_.search_pct = (uint8_t)((uint64_t)(shot_lo_ - search_lo_) * 100U / (search_hi_ - search_lo_));
            cell_.update();
            shot_lo_ += 1000000U;
            if (shot_lo_ <= search_hi_) { tune(shot_lo_ + 768000U); break; }
            end_spectrum();
            break;
        }

        case Search::Verify:
            verify_frames_++;
            // the status is copied five times a second: let the old one go by before the BSCH count is taken
            if (verify_frames_ == 20) bsch_base_ = s->bsch;
            model_.search_text = "probando " + mhz(cand_[i_cand_].f) + " (" + to_string_dec_uint(i_cand_ + 1) + "/" +
                                 to_string_dec_uint(n_cand_) + ")";
            model_.search_pct = 100;
            cell_.update();
            if (verify_frames_ > 20 && s->bsch != bsch_base_ && s->time_valid && (s->mcc || s->mnc)) {
                came_f_ = 0;
                if (!sweep_after_verify_ && i_cand_ == 0 && n_cand_ == 2 && serving_f_ && cand_[1].f == serving_f_) {
                    came_f_ = serving_f_; came_p_ = cand_[1].p; came_to_ = cand_[0].f; came_frames_ = 0;
                }
                search_ = Search::Track;
                frames_no_cell_ = 0;
                model_.searching = false;
                break;
            }
            // no TETRA bursts there after 1.6 s (enough for the demodulator's frequency hops): the next one
            if (verify_frames_ > 3U * 60U || (verify_frames_ > 96U && !s->locked)) {
                // a better one than the serving cell by its level, and nothing to be read there: not again for 20 min
                if (!sweep_after_verify_ && i_cand_ == 0 && n_cand_ == 2 && cand_[1].f == serving_f_) {
                    trip("NO VALE " + mhz(cand_[0].f) + ": nivel " + to_string_dec_int(db_of(cand_[0].p)) + " dB sin senal legible");
                    note_poor(cand_[0].f, cand_[0].p, floor_p_);
                }
                if (++i_cand_ >= n_cand_) {        // nothing: start again (the track state waits 6 s first)
                    if (sweep_after_verify_) { sweep_after_verify_ = false; start_search(); break; }
                    search_ = Search::Track;
                    frames_no_cell_ = 0;
                    model_.searching = false;
                    break;
                }
                verify_frames_ = 0;
                tune(cand_[i_cand_].f);
            }
            break;

        case Search::Follow: {
            // stay while the call shows: played, or its usage marker on the carrier's AACH (also between overs);
            // back to the control carrier after 3 s without it (or 2 s after tuning if it never showed)
            follow_frames_++;
            // the control carrier heard meanwhile: the last call of a chosen group it announces (on any carrier, its own
            // too) waits for this one to end or pause, 20 s at most
            if (s->alloc_seq != alloc_seen_) {
                alloc_seen_ = s->alloc_seq;
                bool wanted = true;
                for (int k = 0; k < MAX_GROUPS; k++)
                    if (filter_on_ && chosen_[k]) { wanted = chosen_[k] == s->alloc_gssi; if (wanted) break; }
                if (s->dual && wanted && s->alloc_hz && s->alloc_enc != 1U && s->alloc_gssi != s->follow_gssi) {
                    next_ = {s->alloc_hz, s->alloc_gssi, 0U, s->alloc_um, s->alloc_ts};
                    next_frames_ = follow_frames_;
                }
            }
            if (next_.hz && follow_frames_ - next_frames_ > 20U * 60U) next_.hz = 0;
            if (next_.hz && !s->playing && follow_frames_ > 60U) {
                const Followed n = next_;
                follow_to(n);
                break;
            }
            bool alive = s->playing != 0U, enc = false;
            for (int i = 0; i < 8 && !alive && follow_um_; i++)
                if (s->markers_active[i] == follow_um_) { alive = true; enc = (s->active_flags[i] & 1U) != 0U; }
            // known only here to be encrypted (or data): waiting for its end would miss the clear ones. The first half
            // second may still be the status from before the change of frequency
            enc_frames_ = enc && follow_frames_ > 30U ? enc_frames_ + 1U : 0U;
            if (enc_frames_ > 30U) {
                follow_end();
                back_enc_ = true;
                break;
            }
            if (alive) follow_alive_ = follow_frames_;
            const uint32_t quiet = follow_frames_ - follow_alive_;
            if ((follow_alive_ == 0 && follow_frames_ > 2U * 60U + 60U) || (follow_alive_ && quiet > 3U * 60U) ||
                follow_frames_ > 15U * 60U * 60U)
                follow_end();
            break;
        }

        case Search::Neigh: {
            // power of each neighbour's main carrier, 100 ms each; then the best one if it beats the serving cell by
            // 6 dB (checked for a BSCH, the serving cell as the fallback), else back
            model_.search_text = "midiendo vecina " + mhz(nb_[i_nb_].hz) + " (" + to_string_dec_uint(i_nb_ + 1) + "/" +
                                 to_string_dec_uint(n_nb_) + ")";
            model_.search_pct = (uint8_t)(i_nb_ * 100 / n_nb_);
            cell_.update();
            if (--wait_ > 0) break;
            nb_[i_nb_].p = s->chan_power;
            if (nb_[i_nb_].p > 0.0f && (floor_p_ == 0.0f || nb_[i_nb_].p < floor_p_)) floor_p_ = nb_[i_nb_].p;
            if (++i_nb_ < n_nb_) { tune(nb_[i_nb_].hz); wait_ = 4; break; }
            if (lost_) {
                lost_ = false;
                for (int i = 0; i < n_nb_; i++) nb_[i].p = worth_of(nb_[i].hz, nb_[i].p);
                search_known(true);
                break;
            }
            int best = 0;
            for (int i = 0; i < n_nb_; i++) nb_[i].p = nb_[i].hz == serving_f_ ? 0.0f : worth_of(nb_[i].hz, nb_[i].p);
            for (int i = 1; i < n_nb_; i++) if (nb_[i].p > nb_[best].p) best = i;
            const float level = serving_p_;
            serving_p_ = judge(serving_f_, serving_p_);
            // the network's hysteresis (D-NWRK-BROADCAST): fast one when the serving cell is weak, slow otherwise
            // (2 dB steps; 6 dB when not known)
            float factor = 4.0f;
            if (m4_status_ && m4_status_->resel) {
                const uint16_t r = m4_status_->resel;
                const bool weak_cell = m4_status_->quality < 50U || m4_status_->power_db10 < -700;
                unsigned db = (weak_cell ? (r & 15U) : ((r >> 4) & 15U)) * 2U;
                if (db < 2U) db = 2U;
                static const float F[16] = {1.0f, 1.58f, 2.51f, 3.98f, 6.31f, 10.0f, 15.8f, 25.1f, 39.8f, 63.1f,
                                            100.0f, 158.0f, 251.0f, 398.0f, 631.0f, 1000.0f};   // 10^(2n/10)
                factor = F[db / 2U > 15U ? 15U : db / 2U];
            }
            trip("VECINAS " + mhz(serving_f_) + " " + to_string_dec_int(db_of(level)) + " dB calidad " +
                 to_string_dec_uint((uint32_t)q_avg_) + (serving_p_ < level ? " (como " + to_string_dec_int(db_of(serving_p_)) + ")" : std::string("")) + ", mejor " + mhz(nb_[best].hz) + " " +
                 to_string_dec_int(db_of(nb_[best].p)) + " dB: " + (nb_[best].p > serving_p_ * factor ? "cambia" : "sigue"));
            if (nb_[best].p > serving_p_ * factor) {
                cand_[0] = {nb_[best].hz, nb_[best].p};
                cand_[1] = {serving_f_, serving_p_};
                n_cand_ = 2;
                i_cand_ = 0;
                verify_frames_ = 0;
                search_ = Search::Verify;
                tune(cand_[0].f);
            } else {
                tune(serving_f_);
                search_ = Search::Track;
                frames_no_cell_ = 0;
                model_.searching = false;
            }
            break;
        }
    }
}

// A call on another carrier of the cell (or, after one, on the control carrier). When both fit in what the HackRF
// receives at once, the M4 goes on hearing the control one (tetra_dual.hpp): the higher of the two at the tuned place,
// 768 kHz above the tuner's LO, the other up to 1.66 MHz below, but not on the LO itself (DC)
void TetraDvView::follow_to(const Followed& c) {
    tetra_dv_status_t* s = m4_status_;
    follow_um_ = c.um;
    s->follow_um = c.um;
    s->follow_gssi = c.gssi;
    s->follow_a = c.a;
    follow_frames_ = 0;
    follow_alive_ = 0;
    next_.hz = 0;
    search_ = Search::Follow;
    const int32_t d = (int32_t)(c.hz - control_f_), a = d < 0 ? -d : d;
    const bool same = a <= 3000, both = !same && a <= 1660000 && (a < 718000 || a > 818000);
    model_.follow_hz = same ? 0U : c.hz;
    follow_rx_ = same ? 0U : c.hz;
    s->dual = !both ? 0U : d > 0 ? 1U : 2U;
    s->dual_off = -a;
    s->dual_ts = c.ts;
    s->dual_ctrl_hz = control_f_;
    retune(both && d < 0 ? control_f_ : same ? control_f_ : c.hz);
}

float TetraDvView::worth_of(uint32_t hz, float p) const {
    for (const auto& k : poor_)      // much stronger now: another matter
        if (k.hz == hz && frames_running_ - k.at < 20U * 3600U && k.worth < p && p < k.p * 10.0f) return k.worth;
    return p;
}

// the serving cell's level as its quality says (one seen on the road at -29 dB, quality 48 and 15 % of its
// signalling bad, was kept 39 minutes while another at -34 dB had 100)
float TetraDvView::judge(uint32_t hz, float p) {
    if (p > 0.0f && (floor_p_ == 0.0f || p < floor_p_)) floor_p_ = p;
    // quality -> signal over the noise that gives it: 3, 5, 7, 10, 14 and 20 dB
    static const float OVER[6] = {2.0f, 3.2f, 5.0f, 10.0f, 25.0f, 100.0f};
    const int q = (int)q_avg_;
    const float worth = q >= 90 ? p : floor_p_ * OVER[q < 40 ? 0 : q / 10 - 3];
    if (worth * 2.0f < p) { note_poor(hz, p, worth); return worth; }
    for (auto& k : poor_) if (k.hz == hz) k = {};
    return p;
}

void TetraDvView::note_poor(uint32_t hz, float p, float worth) {
    int at = 0;
    for (int i = 0; i < 6; i++) {
        if (poor_[i].hz == hz) { at = i; break; }
        if (poor_[i].at < poor_[at].at) at = i;
    }
    poor_[at] = {hz, frames_running_, p, worth};
}

void TetraDvView::trip(const std::string& what) {
    log_line(u"/TETRA/viaje.txt", u"/TETRA/viaje.old", now_str() + "  " + what);
}

void TetraDvView::network_clock() {
    const uint32_t t = m4_status_->net_time, z = m4_status_->net_zone;
    if (t == net_seen_) return;
    net_seen_ = t;
    const uint32_t s = dv::net_time_seconds(t, z);
    if (!s) return;
    rtc::RTC dt;
    rtc_time::now(dt);
    const int32_t diff = (int32_t)(s - dv::net_seconds({dt.year(), dt.month(), dt.day(), dt.hour(), dt.minute(), dt.second()}));
    const int32_t change = diff - net_diff_;
    const bool first = net_diff_ == 0x7FFFFFFF;
    net_diff_ = diff;
    if (first || change > 4 || change < -4 || (diff <= 20 && diff >= -20)) return;   // the RTC loses some 5 s when it is set: not again for that
    const dv::NetTime n = dv::net_date(s);
    trip("HORA de la red: el reloj cambia ahora");
    rtc::RTC set{n.year, n.month, n.day, n.hour, n.minute, n.second};
    rtc_time::set(set);
    net_diff_ = 0;
    trip("HORA puesta");
}

// on a cell: the change of cell once its SYSINFO is read, then the signal when it moved 6 dB (5 s at least) or a minute
void TetraDvView::trip_track() {
    const tetra_dv_status_t& s = *m4_status_;
    if (!s.main_hz) return;                              // its SYSINFO not yet
    const uint32_t f = receiver_model.target_frequency(), now = frames_running_;
    const int16_t d = (int16_t)(s.power_db10 - trip_db10_);
    const bool fresh = f != trip_from_ || trip_lost_at_;
    if (!fresh && (now - trip_at_ < 5U * 60U || (d < 60 && d > -60 && now - trip_at_ < 60U * 60U))) return;
    std::string l = fresh ? "CELULA " : "senal  ";
    l += mhz(f) + " LA " + to_string_dec_uint(s.cell_la) + "  " + to_string_dec_int(s.power_db10 / 10) + " dB  calidad " +
         to_string_dec_uint(s.quality) + "  mal " + to_string_dec_uint(s.sig_bad) + "/" + to_string_dec_uint(s.sig_good + s.sig_bad);
    if (fresh && trip_lost_at_) l += "  tras " + to_string_dec_uint((now - trip_lost_at_) / 60U) + " s sin celula";
    trip(l);
    trip_from_ = f; trip_lost_at_ = 0; trip_at_ = now; trip_db10_ = s.power_db10;
}

// The cell lost: its neighbours measured again (70 ms each), to try the strongest now first; then the cells used before
void TetraDvView::cell_lost() {
    // lost with a good level: interference, not distance; not taken again for its level
    if (m4_status_->quality < q_avg_) q_avg_ = m4_status_->quality;
    if (q_avg_ < 60.0f) judge(receiver_model.target_frequency(), m4_status_->chan_power);
    q_from_ = 0;
    if (!trip_lost_at_) {
        trip_lost_at_ = frames_running_ ? frames_running_ : 1U;
        trip("PERDIDA " + mhz(receiver_model.target_frequency()) + "  " + to_string_dec_int(m4_status_->power_db10 / 10) + " dB  calidad " +
             to_string_dec_uint(m4_status_->quality));
    }
    if (n_nb_ <= 0) { search_known(true); return; }
    follow_clear();
    lost_ = true;
    since_nscan_ = 0;
    weak_frames_ = 0;
    serving_f_ = receiver_model.target_frequency();
    serving_p_ = m4_status_->chan_power;
    i_nb_ = 0;
    search_ = Search::Neigh;
    model_.searching = true;
    tune(nb_[0].hz);
    wait_ = 4;
}

// To another carrier of the cell. The M4 is told before the tuner moves (and again by the change itself): it takes the
// control carrier's cadence and time then, and they would be lost by the time the new frequency is set
void TetraDvView::retune(uint32_t f) {
    if (m4_status_) {
        m4_status_->retune_keep_cell = 1;
        m4_status_->retune_seq = ++retune_seq_;
        chThdSleepMilliseconds(2);
    }
    if (f != receiver_model.target_frequency()) tune(f, true);
}

// a search while following a call: the M4 must play any call again
void TetraDvView::follow_clear() {
    if (m4_status_) {
        m4_status_->follow_um = 0;
        m4_status_->follow_gssi = 0;
        m4_status_->follow_a = 0;
        m4_status_->dual = 0;
    }
    follow_um_ = 0;
    follow_rx_ = 0;
    model_.follow_hz = 0;
}

void TetraDvView::follow_end() {
    back_gssi_ = m4_status_ ? m4_status_->follow_gssi : 0;
    back_frames_ = 0;
    back_enc_ = false;
    enc_frames_ = 0;
    if (m4_status_) {
        m4_status_->follow_um = 0;
        m4_status_->follow_gssi = 0;
        m4_status_->follow_a = 0;
        m4_status_->dual = 0;
    }
    follow_um_ = 0;
    follow_rx_ = 0;
    model_.follow_hz = 0;
    search_ = Search::Track;
    frames_no_cell_ = 0;
    retune(control_f_);
}

void TetraDvView::on_status(tetra_dv_status_t& s) {
    if (m4_status_ != &s) {
        m4_status_ = &s;
        apply_filter();
        push_members();
        s.retune_seq = retune_seq_;
    }
    if (s.lsp_loaded == 0) load_lsp(s);
    model_.synced = s.time_valid && (s.mcc || s.mnc);
    model_.mcc = s.mcc; model_.mnc = s.mnc; model_.cc = s.colour_code;
    model_.la = s.main_hz ? s.cell_la : 0;   // SYSINFO of this cell seen
    model_.cell_name = model_.la ? cell_name(model_.la) : nullptr;
    model_.cell_id = (int16_t)((model_.mcc || model_.mnc) ? cell_id_of(s.main_hz ? s.main_hz : model_.freq) : -1);
    model_.freq = receiver_model.target_frequency();
    model_.afc_hz = s.afc_hz;
    model_.power_db10 = s.power_db10;
    model_.quality = s.quality;
    // the call: start, change of group, end
    const uint32_t g = s.playing ? s.call_gssi : 0;
    if (model_.playing && (!s.playing || (g && model_.gssi && g != model_.gssi))) end_call();
    if (s.playing) {
        model_.playing = true;
        model_.gssi = s.call_gssi; model_.party = s.call_party; model_.marker = s.usage_marker; model_.tn = s.call_tn;
        model_.priv = s.call_priv != 0; model_.priv_a = s.call_a; model_.priv_b = s.call_b;
        model_.voice = s.audio_level;
    }
    // encrypted calls on the air: the first of a chosen group if any, else the first
    model_.enc_on = false; model_.enc_count = 0;
    for (int pass = 0; pass < 2 && !model_.enc_on; pass++)
        for (int i = 0; i < 8; i++) {
            if (!s.markers_active[i] || !(s.active_flags[i] & 16U)) continue;
            if (pass == 0) model_.enc_count++;
            bool in = !filter_on_;
            for (int k = 0; k < MAX_GROUPS; k++) in |= chosen_[k] && chosen_[k] == s.active_gssi[i];
            if ((pass == 0 && !in) || model_.enc_on) continue;
            model_.enc_on = true;
            model_.enc_gssi = s.active_gssi[i]; model_.enc_party = s.active_party[i]; model_.enc_marker = s.markers_active[i];
        }
    for (int i = 0; i < 8; i++) {
        model_.act_gssi[i] = s.active_gssi[i];
        model_.act_marker[i] = s.markers_active[i];
        uint8_t f = s.active_flags[i];
        bool chosen = true;
        if (s.active_gssi[i]) {
            bool any = false, in = false;
            for (int k = 0; k < MAX_GROUPS; k++) if (filter_on_ && chosen_[k]) { any = true; in |= chosen_[k] == s.active_gssi[i]; }
            chosen = !any || in;
        }
        if (!chosen) f |= 4;
        model_.act_flags[i] = f;
        const bool priv = (f & 8U) != 0;
        if (s.markers_active[i] && !priv) {
            note_group(s.active_gssi[i]);
            // a talker in a chosen group (filter on): a member
            bool in = false;
            for (int k = 0; k < MAX_GROUPS; k++) in |= chosen_[k] && chosen_[k] == s.active_gssi[i];
            if (in) note_member(s.active_party[i]);
        }
    }
    log_private(s);
    fill_info(s);
    update_cards();
}

// ---------------------------------------------------------------------------------------------------------------
// Direct mode (DMO)

const char* DmoCard::name_of(uint32_t g) const {
    for (int i = 0; i < n_names_; i++)
        if (names_[i].gssi == g) return names_[i].name;
    return nullptr;
}

uint32_t DmoTop::key() const {
    return (m_.tracking ? 1U : 0U) | (m_.enc && m_.in_call ? 2U : 0U) | (m_.scanning ? 4U : 0U);
}
void DmoTop::paint(Painter& p) {
    const Rect r = screen_rect();
    p.fill_rectangle(r, BG);
    const Color c = m_.tracking ? GREEN : m_.scanning ? ORANGE : RED;
    p.fill_rectangle({r.left() + 2, r.top() + 5, 7, 7}, c);
    small(p, r.left() + 13, r.top() + 4, m_.tracking ? "DMO SINCRO" : m_.scanning ? "DMO SCAN" : "DMO SIN SENAL", c, BG);
    if (m_.enc && m_.in_call) lock_icon(p, r.right() - 12, r.top() + 2, 1, RED);
}

uint32_t DmoSignal::key() const {
    uint32_t h = mix(2166136261U, (uint32_t)(m_.power_db10 / 10));
    h = mix(h, m_.quality / 5); h = mix(h, (uint32_t)(m_.afc_hz / 100)); h = mix(h, m_.crc_good); h = mix(h, m_.crc_bad);
    return h;
}
void DmoSignal::paint(Painter& p) {
    const Rect r = screen_rect();
    const int x = r.left(), y = r.top();
    card(p, r, nullptr);
    small(p, x + 6, y + 6, "SENAL", DIM, CARD);
    const int db = m_.power_db10 / 10;
    int on = (db + 100) * 12 / 70;
    bar(p, x + 46, y + 3, 120, 10, on < 0 ? 0 : on > 12 ? 12 : on, 12);
    small(p, x + 172, y + 5, to_string_dec_int(db) + " dB", TXT, CARD);
    small(p, x + 6, y + 18, "CALIDAD", DIM, CARD);
    bar(p, x + 46, y + 17, 120, 7, (m_.quality * 12 + 50) / 100, 12, &CYAN);
    small(p, x + 172, y + 18, to_string_dec_uint(m_.quality) + "%", TXT, CARD);
    const int32_t a = m_.afc_hz < 0 ? -m_.afc_hz : m_.afc_hz;
    small(p, x + 6, y + 28, "AFC " + std::string(m_.afc_hz < 0 ? "-" : "+") + to_string_dec_uint(a / 1000) + "." +
                                to_string_dec_uint((a / 100) % 10) + " kHz  senalizacion " + to_string_dec_uint(m_.crc_good) +
                                " ok / " + to_string_dec_uint(m_.crc_bad) + " mal",
          DIM, CARD);
}

uint32_t DmoCall::key() const {
    uint32_t h = mix(2166136261U, (m_.in_call ? 1U : 0U) | (m_.traffic ? 2U : 0U) | (m_.group ? 4U : 0U) | (m_.enc ? 8U : 0U) |
                                      (m_.tracking ? 16U : 0U));
    h = mix(h, m_.comm); h = mix(h, m_.relay); h = mix(h, m_.dst); h = mix(h, m_.talker); h = mix(h, m_.last_talker);
    h = mix(h, m_.secs); h = mix(h, m_.voice / 1500);
    h = mix(h, m_.scanning ? 1U : 0U); h = mix(h, m_.scan_pct); h = mix(h, m_.n_excl);
    for (char c : m_.scan_text) h = mix(h, (uint8_t)c);
    return h;
}
void DmoCall::paint(Painter& p) {
    const Rect r = screen_rect();
    const int x = r.left(), y = r.top();
    if (!m_.in_call && m_.scanning) {
        card(p, r, "SCAN DMO", CARD, ORANGE, ORANGE);
        text(p, x + 6, y + 16, "Buscando llamadas...", ORANGE, CARD);
        small(p, x + 6, y + 38, m_.scan_text, TXT, CARD);
        bar(p, x + 6, y + 52, 224, 6, (m_.scan_pct + 5) / 10, 10, &ORANGE);
        if (m_.n_excl) small(p, x + 6, y + 66, to_string_dec_uint(m_.n_excl) + " canales descartados (red u otras senales)", DIM, CARD);
        small(p, x + 6, y + 80, "Para en la primera llamada DMO", DIM, CARD);
        return;
    }
    if (!m_.in_call) {
        card(p, r, "LLAMADA");
        text(p, x + 62, y + 34, !tetra_tables::get() ? "Sin voz: faltan tablas" : m_.tracking ? "Canal libre" : "Sin llamadas", DIM, CARD);
        small(p, x + 30, y + 58, "Terminales en directo, repetidor o pasarela", DIM, CARD);
        return;
    }
    static const char* const COMM[4] = {"DIRECTO", "REPETIDOR", "PASARELA", "REPETIDOR+PASARELA"};
    const bool enc = m_.enc;
    const Color edge = enc ? RED : m_.group ? GREEN : PRIV;
    const Color bg = enc ? CARD : CALL_BG;
    std::string title = enc ? "LLAMADA CIFRADA" : m_.group ? "EN EL AIRE" : "LLAMADA PRIVADA";
    card(p, r, title.c_str(), bg, edge, edge);
    std::string via = COMM[m_.comm & 3U];
    if (m_.comm && m_.relay) via += " " + to_string_dec_uint(m_.relay);
    small(p, x + 230 - (int)via.size() * 5, y + 3, via, DIM, bg);
    int cx;
    if (enc) {
        lock_icon(p, x + 12, y + 20, 5, RED);
        cx = x + 60;
    } else {
        // the called group (or party) in big digits
        const std::string g = m_.dst ? to_string_dec_uint(m_.dst) : "?";
        const int n = (int)g.size();
        int dw = n <= 3 ? 30 : 118 / n - 8;
        if (dw < 10) dw = 10;
        const int t = dw >= 24 ? 6 : dw >= 16 ? 4 : 3;
        for (int i = 0; i < n; i++) seg_digit(p, g[i], x + 10 + i * (dw + 8), y + 16, dw, 54, t, edge);
        cx = x + 136;
    }
    small(p, cx, y + 14, m_.group ? "GRUPO" : "LLAMA A", DIM, bg);
    const char* nm = name_of(m_.dst);
    if (enc) text(p, cx, y + 26, (m_.dst ? to_string_dec_uint(m_.dst) : std::string("?")) + (nm ? " " + std::string(nm) : std::string("")), TXT, bg);
    else text(p, cx, y + 26, nm ? std::string(nm) : (m_.dst ? to_string_dec_uint(m_.dst) : std::string("?")), TXT, bg);
    text(p, cx, y + 44, mmss(m_.secs), TXT, bg);
    if (m_.talker) small(p, cx, y + 64, "habla " + to_string_dec_uint(m_.talker), TXT, bg);
    else small(p, cx, y + 64, m_.last_talker ? "en espera (ult. " + to_string_dec_uint(m_.last_talker) + ")" : "en espera", DIM, bg);
    if (enc) {
        small(p, x + 6, y + 82, "No se puede escuchar", RED, bg);
        return;
    }
    small(p, x + 6, y + 82, "VOZ", DIM, bg);
    int on = 0;
    for (uint32_t v = m_.voice; v > 0 && on < 20; v >>= 1) on++;
    on = on * 20 / 15;
    bar(p, x + 28, y + 81, 202, 9, on > 20 ? 20 : on, 20);
}

uint32_t DmoLog::key() const {
    return m_.lines_seq;
}
void DmoLog::paint(Painter& p) {
    const Rect r = screen_rect();
    card(p, r, "ULTIMOS EVENTOS");
    bool any = false;
    for (int i = 0; i < DmoModel::LINES; i++) {
        if (m_.lines[i].empty()) continue;
        const Color c = m_.line_col[i] == 1 ? RED : m_.line_col[i] == 2 ? CYAN : (i == 0 ? TXT : DIM);
        small(p, r.left() + 5, r.top() + 13 + i * 10, m_.lines[i].substr(0, 45), c, CARD);
        any = true;
    }
    if (!any) small(p, r.left() + 6, r.top() + 16, "ninguno", DIM, CARD);
}

TetraDmoView::TetraDmoView(NavigationView& nav)
    : nav_{nav} {
    baseband::run_image(portapack::spi_flash::image_tag_t{'P', 'T', 'D', 'M'});
    add_children({&field_frequency, &field_volume, &top_, &signal_, &call_, &log_, &text_lna, &field_lna, &text_vga,
                  &field_vga, &text_amp, &field_rf_amp, &text_scan, &field_scan_src, &field_scan_lo, &text_scan_to,
                  &field_scan_hi, &text_scan_mhz, &button_scan, &button_mem, &button_tx, &button_net});
    button_tx.on_select = [this](Button&) {
        if (scan_ != Scan::Off) scan_stop();
        save();
        rx_stop();
        nav_.push<TetraDmoTxView>(receiver_model.target_frequency(), [this]() { rx_start(); });
    };
    {
        uint32_t v = 0;
        for (char c : saved_mem_ + ",") {
            if (c >= '0' && c <= '9') v = v * 10 + (uint32_t)(c - '0');
            else { if (v && n_mem_ < MAX_MEM && mem_find(v) < 0) mem_[n_mem_++] = v; v = 0; }
        }
    }
    field_scan_src.set_by_value(scan_src_);
    field_scan_src.on_change = [this](size_t, OptionsField::value_t v) {
        scan_src_ = (uint8_t)v;
        dirty_frames_ = 1;
        if (scan_ != Scan::Off) { scan_stop(); scan_start(); }
    };
    button_mem.on_select = [this](Button&) {
        const uint32_t f = receiver_model.target_frequency();
        if (mem_find(f) >= 0) { mem_remove(f); add_line("Memoria borrada " + mhz(f) + to_string_dec_uint((f / 100) % 10), 0); }
        else if (mem_add(f)) add_line("Memoria " + mhz(f) + to_string_dec_uint((f / 100) % 10) + " (" + to_string_dec_uint(n_mem_) + ")", 2);
        else add_line("Memorias llenas (" + to_string_dec_uint(MAX_MEM) + ")", 1);
        mem_button();
        save();
    };
    n_names_ = TetraDvView::load_name_file(u"/TETRA/grupos.txt", names_, MAX_NAMES);

    field_frequency.updated = [this](rf::Frequency f) {
        retune_seq_++;
        if (m4_) m4_->retune_seq = retune_seq_;
        model_.freq = f;
        if (scan_tuning_) return;
        if (scan_ != Scan::Off) scan_stop();   // typed by hand: the scan stops there
        saved_freq_ = f;
        dirty_frames_ = 1;
    };
    field_scan_lo.set_value(scan_lo_);
    field_scan_hi.set_value(scan_hi_);
    field_scan_lo.on_change = [this](int32_t v) { scan_lo_ = (uint32_t)v; dirty_frames_ = 1; };
    field_scan_hi.on_change = [this](int32_t v) { scan_hi_ = (uint32_t)v; dirty_frames_ = 1; };
    button_scan.on_select = [this](Button&) {
        if (scan_ == Scan::Off) scan_start();
        else scan_stop();
    };
    field_frequency.set_step(6250);
    if (saved_freq_) field_frequency.set_value(saved_freq_);
    receiver_model.set_sampling_rate(3072000);        // not the ones kept in rx_tetra_dmo.ini (the scan's 2.5 MHz filter)
    receiver_model.set_baseband_bandwidth(1750000);
    if (saved_lna_ != 0xFF) receiver_model.set_lna(saved_lna_);
    if (saved_vga_ != 0xFF) receiver_model.set_vga(saved_vga_);
    if (saved_amp_ != 0xFF) receiver_model.set_rf_amp(saved_amp_ != 0);
    if (saved_volume_ != 0xFF) field_volume.set_value(saved_volume_);

    button_net.on_select = [this](Button&) {
        save();
        auto& nav = nav_;
        nav.replace<TetraDvView>();
    };

    model_.freq = receiver_model.target_frequency();
    update_cards();
    audio::set_rate(audio::Rate::Hz_24000);
    audio::output::start();
    receiver_model.enable();
}

TetraDmoView::~TetraDmoView() {
    if (scan_ != Scan::Off) receiver_model.set_baseband_bandwidth(1750000);
    audio::output::stop();
    receiver_model.disable();
    baseband::shutdown();
}

void TetraDmoView::rx_stop() {
    audio::output::stop();
    receiver_model.disable();
    baseband::shutdown();
    m4_ = nullptr;
}

void TetraDmoView::rx_start() {
    baseband::run_image(portapack::spi_flash::image_tag_t{'P', 'T', 'D', 'M'});
    rings_set_ = false;
    audio::set_rate(audio::Rate::Hz_24000);
    audio::output::start();
    receiver_model.enable();
}

void TetraDmoView::focus() {
    button_net.focus();
}

void TetraDmoView::save() {
    if (scan_ == Scan::Off) saved_freq_ = receiver_model.target_frequency();
    saved_mem_.clear();
    for (int i = 0; i < n_mem_; i++) saved_mem_ += (i ? "," : "") + to_string_dec_uint(mem_[i]);
    saved_lna_ = receiver_model.lna();
    saved_vga_ = receiver_model.vga();
    saved_amp_ = receiver_model.rf_amp() ? 1 : 0;
    saved_volume_ = receiver_model.normalized_headphone_volume();
    store_.save();
    dirty_frames_ = 0;
}

void TetraDmoView::update_cards() {
    top_.update(); signal_.update(); call_.update(); log_.update();
}

std::string TetraDmoView::party(uint32_t ssi, bool group) const {
    if (!ssi) return "?";
    std::string s = (group ? "G" : "") + to_string_dec_uint(ssi);
    for (int i = 0; i < n_names_; i++)
        if (names_[i].gssi == ssi) { s += std::string(" ") + names_[i].name; break; }
    return s;
}

void TetraDmoView::add_line(const std::string& s, uint8_t col) {
    rtc::RTC dt;
    rtc_time::now(dt);
    for (int i = DmoModel::LINES - 1; i > 0; i--) { model_.lines[i] = model_.lines[i - 1]; model_.line_col[i] = model_.line_col[i - 1]; }
    model_.lines[0] = to_string_dec_uint(dt.hour(), 2, '0') + ":" + to_string_dec_uint(dt.minute(), 2, '0') + " " + s;
    model_.line_col[0] = col;
    model_.lines_seq++;
    log_line(u"/TETRA/dmo.txt", u"/TETRA/dmo.old", now_str() + "  " + to_string_dec_uint(model_.freq) + "  " + s);
}

void TetraDmoView::on_event(const tetra_dmo_status_t::Event& e) {
    const std::string to = party(e.dst, e.group), from = party(e.src, false);
    const std::string enc = e.encrypted ? " CIFRADA" : "";
    switch (e.type) {
        case 1: add_line((e.group ? "Llamada " + to : "Privada a " + to) + " de " + from + enc, e.encrypted ? 1 : 0); break;
        case 2: add_line("En curso " + to + (e.src ? " de " + from : std::string("")) + enc, e.encrypted ? 1 : 0); break;
        case 3: add_line("Habla " + from + " en " + to, e.encrypted ? 1 : 0); break;
        case 4: add_line("Suelta " + from, 0); break;
        case 5: add_line("Fin " + to, 0); break;
        case 7: add_line("Senalizacion cifrada (aire)", 1); break;
        default: break;
    }
}

void TetraDmoView::on_sds(const tetra_dmo_status_t::Sds& e) {
    std::string t;
    const unsigned nb = e.nbits > 384U ? 384U : e.nbits;
    if (e.type == 4U) t = "estado " + to_string_hex(((uint32_t)e.data[0] << 8) | e.data[1], 4);
    else if (e.type == 3U && nb >= 32U && (e.data[0] == 0x82U || e.data[0] == 0x02U)) {
        // text: SDS-TL (0x82) from bit 32, simple text (0x02) from bit 16
        t = "\"";
        for (unsigned i = e.data[0] == 0x82U ? 4U : 2U; i < nb / 8U; i++) t += (e.data[i] >= 32 && e.data[i] < 127) ? (char)e.data[i] : '.';
        t += "\"";
    } else {
        t = to_string_dec_uint(e.nbits) + " bits ";
        for (unsigned i = 0; i < (nb + 7U) / 8U && i < 8U; i++) t += to_string_hex(e.data[i], 2);
    }
    add_line("SDS " + to_string_dec_uint(e.from) + ">" + to_string_dec_uint(e.to) + " " + t, 2);
}

void TetraDmoView::on_status(tetra_dmo_status_t& s) {
    if (m4_ != &s) {
        m4_ = &s;
        s.retune_seq = retune_seq_;
    }
    if (s.lsp_loaded == 0) {
        const bool ok = copy_tables(s.lsp_cb, s.gain_cb);
        __atomic_thread_fence(__ATOMIC_RELEASE);
        s.lsp_loaded = ok ? 1 : 2;
    }
    if (!rings_set_) { ev_r_ = s.ev_w; sds_r_ = s.sds_w; rings_set_ = true; }
    if (s.ev_w - ev_r_ > 8U) ev_r_ = s.ev_w - 8U;
    while (ev_r_ != s.ev_w) on_event(s.ev[ev_r_++ & 7U]);
    if (s.sds_w - sds_r_ > 4U) sds_r_ = s.sds_w - 4U;
    while (sds_r_ != s.sds_w) on_sds(s.sds[sds_r_++ & 3U]);

    model_.tracking = s.tracking != 0;
    model_.afc_hz = s.afc_hz;
    model_.power_db10 = s.power_db10;
    model_.quality = s.quality;
    model_.crc_good = s.crc_good; model_.crc_bad = s.crc_bad; model_.bursts = s.bursts;
    if (s.in_call && !model_.in_call) { model_.secs = 0; call_frames_ = 0; model_.last_talker = 0; }
    model_.in_call = s.in_call != 0;
    model_.traffic = s.traffic != 0;
    model_.group = s.group != 0;
    model_.enc = s.encrypted != 0;
    model_.comm = s.comm; model_.relay = s.relay;
    model_.dst = s.dst;
    model_.talker = s.talker;
    if (s.talker) model_.last_talker = s.talker;
    model_.voice = s.playing ? s.audio_level : 0;
    if (scan_ == Scan::Shot) scan_shot(s);
    update_cards();
}

void TetraDmoView::on_frame() {
    frames_++;
    if (m4_ && scan_ != Scan::Off) scan_step(*m4_);
    if (frames_ % 20U == 0U) mem_button();
    if (model_.in_call && ++call_frames_ % 60U == 0) { model_.secs++; call_.update(); }
    // a call heard switches the screen on (as the network mode's default)
    if (model_.in_call && model_.talker) {
        if (EventDispatcher::is_display_sleep()) EventDispatcher::set_display_sleep(false);
        portapack::bl_tick_counter = 0;
    }
    // frequency, gains and volume kept on the SD card a few seconds after a change
    if (frames_ % 30U == 0U) {
        const uint8_t lna = receiver_model.lna(), vga = receiver_model.vga(), amp = receiver_model.rf_amp() ? 1 : 0;
        const uint8_t vol = receiver_model.normalized_headphone_volume();
        if (lna != saved_lna_ || vga != saved_vga_ || amp != saved_amp_ || vol != saved_volume_) {
            saved_lna_ = lna; saved_vga_ = vga; saved_amp_ = amp; saved_volume_ = vol;
            if (!dirty_frames_) dirty_frames_ = 1;
        }
    }
    if (dirty_frames_ && ++dirty_frames_ > 300U) save();
}

// ---- memories ----

int TetraDmoView::mem_find(uint32_t hz) const {
    for (int i = 0; i < n_mem_; i++)
        if ((mem_[i] > hz ? mem_[i] - hz : hz - mem_[i]) <= 3125U) return i;
    return -1;
}

bool TetraDmoView::mem_add(uint32_t hz) {
    if (mem_find(hz) >= 0) return false;
    if (n_mem_ >= MAX_MEM) return false;
    // in frequency order
    int i = n_mem_++;
    while (i > 0 && mem_[i - 1] > hz) { mem_[i] = mem_[i - 1]; i--; }
    mem_[i] = hz;
    return true;
}

void TetraDmoView::mem_remove(uint32_t hz) {
    const int k = mem_find(hz);
    if (k < 0) return;
    for (int i = k; i + 1 < n_mem_; i++) mem_[i] = mem_[i + 1];
    mem_[--n_mem_] = 0;
}

// MEM+ on a channel not kept, MEM- on one kept
void TetraDmoView::mem_button() {
    const bool kept = mem_find(receiver_model.target_frequency()) >= 0;
    const std::string t = kept ? "MEM-" : "MEM+";
    if (button_mem.text() != t) button_mem.set_text(t);
}

// ---- scan ----

bool TetraDmoView::excluded(uint32_t hz) const {
    const uint32_t now = frames_ / 60U;
    for (const auto& e : excl_)
        if (e.hz && e.until > now && (e.hz > hz ? e.hz - hz : hz - e.hz) <= 6250U) return true;
    return false;
}

void TetraDmoView::exclude(uint32_t hz, uint32_t secs) {
    const uint32_t now = frames_ / 60U;
    int k = 0;
    for (int i = 0; i < MAX_EXCL; i++) {
        if (excl_[i].hz == hz || excl_[i].until <= now) { k = i; break; }
        if (excl_[i].until < excl_[k].until) k = i;   // full: the one that ends first goes
    }
    excl_[k] = {hz, now + secs};
}

void TetraDmoView::scan_tune(uint32_t f) {
    scan_tuning_ = true;
    field_frequency.set_value(f);
    scan_tuning_ = false;
}

void TetraDmoView::scan_start() {
    if (!m4_) return;
    scan_mem_ = scan_src_ == 1;
    if (scan_mem_) {
        if (!n_mem_) { add_line("Sin memorias: MEM+ guarda el canal", 1); return; }
        model_.scanning = true;
        button_scan.set_text("PARAR");
        m4_->fft_mode = 0;
        n_cand_ = 0;
        for (int i = 0; i < n_mem_ && i < MAX_CAND; i++) cand_[n_cand_++] = {mem_[i], 0.0f};
        i_cand_ = -1;
        model_.scan_pct = 0;
        scan_next();
        return;
    }
    if (scan_hi_ <= scan_lo_) return;
    scan_ = Scan::Shot;
    model_.scanning = true;
    button_scan.set_text("PARAR");
    n_cand_ = 0;
    shot_lo_ = scan_lo_ * 1000000U;
    shot_wait_ = 0;
    receiver_model.set_baseband_bandwidth(2500000);   // the shot uses +-1 MHz around the tuner's LO
    m4_->fft_mode = 1;
    shot_seq_ = m4_->fft_seq;
    scan_tune(shot_lo_ + 768000U);                    // the LO is 768 kHz below the target frequency
    model_.scan_text = "espectro " + mhz(shot_lo_) + " MHz";
    model_.scan_pct = 0;
}

void TetraDmoView::scan_stop() {
    if (m4_) m4_->fft_mode = 0;
    receiver_model.set_baseband_bandwidth(1750000);
    const bool was_shot = scan_ == Scan::Shot;
    scan_ = Scan::Off;
    model_.scanning = false;
    button_scan.set_text("SCAN");
    // stopped during a spectrum shot: back to the channel kept on the SD card
    if (was_shot && saved_freq_) scan_tune(saved_freq_);
    update_cards();
}

// a spectrum measured at this shot: the channels (12.5 kHz grid) 8 dB above the shot's median, strongest kept
void TetraDmoView::scan_shot(const tetra_dmo_status_t& s) {
    if (s.fft_seq == shot_seq_ || s.fft_retune != retune_seq_) return;
    shot_seq_ = s.fft_seq;
    shot_wait_ = 0;
    // noise: the median of the bins used (+-1 MHz)
    float v[168];
    int n = 0;
    for (int i = 45; i <= 211 && n < 168; i++) v[n++] = s.fft_bins[i];
    std::nth_element(v, v + n / 2, v + n);
    const float floor3 = 3.0f * v[n / 2];
    const uint32_t lo = scan_lo_ * 1000000U, hi = scan_hi_ * 1000000U;
    float prev_p = 0.0f;
    uint32_t prev_f = 0;
    bool rising = false;
    for (uint32_t f = (shot_lo_ > 1000000U + lo ? shot_lo_ - 1000000U : lo); f <= hi; f += 12500U) {
        const int32_t off = (int32_t)(f - shot_lo_);
        if (off > 1000000) break;
        int p_ok = off > -40000 && off < 40000 ? 0 : 1;   // the tuner's DC offset
        const int i0 = 128 + (off >= 0 ? (off + 6000) / 12000 : -((-off + 6000) / 12000));
        if (i0 < 1 || i0 > 254) p_ok = 0;
        const float p = p_ok ? s.fft_bins[i0 - 1] + s.fft_bins[i0] + s.fft_bins[i0 + 1] : 0.0f;
        // a local maximum (a carrier shows in the channels next to it too) above the threshold
        if (rising && p < prev_p && prev_p > floor3 * 6.3f && !excluded(prev_f)) {
            const float snr = prev_p / floor3;
            int near = -1;
            for (int i = 0; i < n_cand_; i++)
                if ((prev_f > cand_[i].hz ? prev_f - cand_[i].hz : cand_[i].hz - prev_f) < 20000U) near = i;
            if (near >= 0) { if (snr > cand_[near].snr) cand_[near] = {prev_f, snr}; }
            else if (n_cand_ < MAX_CAND || snr > cand_[MAX_CAND - 1].snr) {
                int i = n_cand_ < MAX_CAND ? n_cand_++ : MAX_CAND - 1;
                while (i > 0 && cand_[i - 1].snr < snr) { cand_[i] = cand_[i - 1]; i--; }
                cand_[i] = {prev_f, snr};
            }
        }
        rising = p > prev_p;
        prev_p = p; prev_f = f;
    }
    shot_lo_ += 1000000U;
    model_.scan_pct = (uint8_t)((uint64_t)(shot_lo_ - lo) * 100U / (hi - lo));
    if (shot_lo_ <= hi) {
        scan_tune(shot_lo_ + 768000U);
        model_.scan_text = "espectro " + mhz(shot_lo_) + " MHz";
        return;
    }
    // the band done: listen to the candidates
    sweeps_++;
    m4_->fft_mode = 0;
    receiver_model.set_baseband_bandwidth(1750000);
    i_cand_ = -1;
    scan_next();
}

// the next candidate, or a new sweep
void TetraDmoView::scan_next() {
    if (scan_mem_) {
        if (++i_cand_ >= n_cand_) i_cand_ = 0;
        model_.scan_pct = (uint8_t)((i_cand_ + 1) * 100 / n_cand_);
        scan_ = Scan::Dwell;
        dwell_frames_ = 0;
        const uint32_t f = cand_[i_cand_].hz;
        scan_tune(f);
        model_.scan_text = "memoria " + to_string_dec_uint(i_cand_ + 1) + " de " + to_string_dec_uint(n_cand_) + ": " +
                           mhz(f) + to_string_dec_uint((f / 100) % 10) + " MHz";
        return;
    }
    if (++i_cand_ >= n_cand_) {
        n_cand_ = 0;
        scan_ = Scan::Shot;
        shot_lo_ = scan_lo_ * 1000000U;
        receiver_model.set_baseband_bandwidth(2500000);
        if (m4_) { m4_->fft_mode = 1; shot_seq_ = m4_->fft_seq; }
        scan_tune(shot_lo_ + 768000U);
        model_.scan_text = "espectro " + mhz(shot_lo_) + " MHz";
        model_.scan_pct = 0;
        return;
    }
    scan_ = Scan::Dwell;
    dwell_frames_ = 0;
    scan_tune(cand_[i_cand_].hz);
    model_.scan_text = "escuchando " + mhz(cand_[i_cand_].hz) + to_string_dec_uint((cand_[i_cand_].hz / 100) % 10) +
                       " MHz (" + to_string_dec_uint(i_cand_ + 1) + " de " + to_string_dec_uint(n_cand_) + ")";
}

// 60 times a second while scanning
void TetraDmoView::scan_step(const tetra_dmo_status_t& s) {
    uint16_t ne = 0;
    const uint32_t now = frames_ / 60U;
    for (const auto& e : excl_) if (e.hz && e.until > now) ne++;
    model_.n_excl = ne;
    switch (scan_) {
        case Scan::Shot:
            // no spectrum in 1 s: ask again
            if (++shot_wait_ > 60U) {
                shot_wait_ = 0;
                m4_->fft_mode = 1;
                retune_seq_++;
                m4_->retune_seq = retune_seq_;
            }
            break;
        case Scan::Dwell: {
            dwell_frames_++;
            // the status comes five times a second: counts taken once the retune went through
            if (dwell_frames_ == 15U) { dwell_dmo0_ = s.sync_dmo; dwell_tmo0_ = s.sync_tmo; }
            if (dwell_frames_ <= 15U) break;
            const uint32_t hz = cand_[i_cand_].hz;
            if (s.sync_dmo != dwell_dmo0_) {
                // direct mode: stay while the call goes on
                scan_ = Scan::Hold;
                hold_bursts_ = s.bursts;
                hold_quiet_ = 0;
                add_line("DMO en " + mhz(hz) + to_string_dec_uint((hz / 100) % 10) + " MHz", 2);
                if (!scan_mem_ && mem_add(hz)) { add_line("guardado en memorias (" + to_string_dec_uint(n_mem_) + ")", 2); save(); }
                break;
            }
            if (scan_mem_) {                     // memories: each one in turn, none left out
                if (s.sync_tmo != dwell_tmo0_ || dwell_frames_ > 15U + 57U) scan_next();
                break;
            }
            if (s.sync_tmo != dwell_tmo0_) { exclude(hz, 1800U); scan_next(); break; }   // a network's carrier
            if (dwell_frames_ > 15U + 90U) { exclude(hz, 120U); scan_next(); }           // something else
            break;
        }
        case Scan::Hold:
            // the call over (no call and no burst for 3 s): on with the scan
            if (s.bursts != hold_bursts_ || s.in_call) { hold_bursts_ = s.bursts; hold_quiet_ = 0; }
            else if (++hold_quiet_ > 180U) scan_next();
            break;
        default:
            break;
    }
}

// ---- DMO transmitter ----

TetraDmoTxView::TetraDmoTxView(NavigationView& nav, uint32_t channel_hz, std::function<void()> on_close)
    : nav_{nav}, channel_{channel_hz}, on_close_{on_close} {
    baseband::run_image(portapack::spi_flash::image_tag_t{'P', 'T', 'D', 'T'});
    add_children({&text_chan, &text_issi, &field_issi, &text_dst, &field_dst, &text_mcc, &field_mcc, &text_mnc,
                  &field_mnc, &text_txt, &field_text, &text_est, &field_status, &text_gain, &field_gain, &check_amp,
                  &text_info1, &text_info2, &text_state, &button_text, &button_status});
    const bool ok = channel_ >= TX_LO && channel_ <= TX_HI;
    text_chan.set("Canal " + mhz(channel_) + to_string_dec_uint((channel_ / 100) % 10) + " MHz" + (ok ? "" : "  NO PERMITIDO"));
    field_issi.set_value(issi_);
    field_dst.set_value(dst_);
    field_mcc.set_value(mcc_);
    field_mnc.set_value(mnc_);
    field_status.set_value(status_val_);
    field_gain.set_value(gain_);
    check_amp.set_value(amp_ != 0);
    field_text.set_text(text_);
    field_issi.on_change = [this](int32_t v) { issi_ = (uint32_t)v; };
    field_dst.on_change = [this](int32_t v) { dst_ = (uint32_t)v; };
    field_mcc.on_change = [this](int32_t v) { mcc_ = (uint32_t)v; };
    field_mnc.on_change = [this](int32_t v) { mnc_ = (uint32_t)v; };
    field_status.on_change = [this](int32_t v) { status_val_ = (uint32_t)v; };
    field_gain.on_change = [this](int32_t v) { gain_ = (uint8_t)v; };
    check_amp.on_select = [this](Checkbox&, bool v) { amp_ = v ? 1 : 0; };
    field_text.on_select = [this](TextField&) {
        edit_ = text_;
        text_prompt(nav_, edit_, dv::TetraDmoTx::MAX_TEXT, ENTER_KEYBOARD_MODE_ALPHA, [this](std::string& v) {
            text_ = v;
            field_text.set_text(text_);
        });
    };
    button_text.on_select = [this](Button&) { send(true); };
    button_status.on_select = [this](Button&) { send(false); };
    text_state.set(ok ? "Listo" : "Cambia el canal a 430-440 MHz");
}

TetraDmoTxView::~TetraDmoTxView() {
    tx_off();
    baseband::shutdown();
    if (on_close_) on_close_();
}

void TetraDmoTxView::focus() {
    button_text.focus();
}

void TetraDmoTxView::tx_off() {
    if (sending_) transmitter_model.disable();
    sending_ = false;
}

void TetraDmoTxView::put_slot(void* ctx, unsigned n, const uint8_t* slot) {
    auto* self = static_cast<TetraDmoTxView*>(ctx);
    tetra_dmotx_status_t* s = self->m4_;
    if (n >= s->capacity) { self->overflow_ = true; return; }
    s->empty[n] = slot ? 0 : 1;
    if (slot) std::memcpy(s->slots + 64U * n, slot, 64);
}

void TetraDmoTxView::send(bool text) {
    // the amateur band only: checked here, whatever the screen says
    if (channel_ < TX_LO || channel_ > TX_HI) { text_state.set("TX solo en 430-440 MHz"); return; }
    if (!m4_) { text_state.set("Transmisor no listo"); return; }
    if (sending_) return;
    // legal notice: accepted once each time this view opens, before the first transmission
    if (!accepted_) {
        nav_.display_modal("Aviso legal",
                           "Transmitir solo con licencia\nde radioaficionado e\nindicativo propio, en 430-440\nMHz y a poca potencia.\n\nConsulta la ley de tu pais:\nla responsabilidad es tuya.\n\nContinuar?",
                           YESNO, [this, text](bool yes) {
                               if (!yes) { text_state.set("Cancelado"); return; }
                               accepted_ = true;
                               send(text);
                           });
        return;
    }
    if (text && text_.empty()) { text_state.set("Texto vacio"); return; }
    dv::TetraDmoTx::Params p;
    p.src = issi_;
    p.dst = dst_;
    p.mni = ((mcc_ & 0x3FFU) << 14) | (mnc_ & 0x3FFFU);
    p.msg_ref = (uint8_t)(frames_ & 0xFF);
    overflow_ = false;
    const unsigned n = text ? tx_.send_text(p, text_.c_str(), &TetraDmoTxView::put_slot, this)
                            : tx_.send_status(p, (uint16_t)status_val_, &TetraDmoTxView::put_slot, this);
    if (!n || overflow_) { text_state.set("Mensaje demasiado largo"); return; }
    m4_->n_slots = (uint16_t)n;
    transmitter_model.set_target_frequency(channel_ - 576000U);   // the M4 puts the signal fs / 4 above the LO (TetraDmoMod::OFFSET_HZ)
    transmitter_model.set_tx_gain(gain_);
    transmitter_model.set_rf_amp(amp_ != 0);
    transmitter_model.enable();
    sending_ = true;
    wait_seq_ = m4_->start_seq + 1U;
    m4_->start_seq = wait_seq_;
    timeout_ = 60U + n;                     // a slot is 14 ms, a frame of the screen 17 ms
    text_state.set(std::string(text ? "Enviando texto" : "Enviando estado") + " (" + to_string_dec_uint(n) + " slots)...");
    log_line(u"/TETRA/dmo.txt", u"/TETRA/dmo.old", now_str() + "  TX " + to_string_dec_uint(channel_) + "  " +
             to_string_dec_uint(issi_) + " -> " + to_string_dec_uint(dst_) + "  " +
             (text ? "texto \"" + text_ + "\"" : "estado " + to_string_dec_uint(status_val_)));
}

void TetraDmoTxView::on_status(tetra_dmotx_status_t& s) {
    m4_ = &s;
    if (sending_ && s.done_seq == wait_seq_) {
        tx_off();
        text_state.set("Enviado");
    }
}

void TetraDmoTxView::on_frame() {
    frames_++;
    if (sending_ && timeout_ && --timeout_ == 0) {
        tx_off();
        text_state.set("Fin por tiempo (el M4 no respondio)");
    }
}

}  // namespace ui::external_app::tetra_dv
