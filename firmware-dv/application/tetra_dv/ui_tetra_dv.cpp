/*
 * Tetra DV view (M0). SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "ui_tetra_dv.hpp"
#include "tetra_lsp_flash.hpp"
#include <cstring>
#include "baseband_api.hpp"
#include "audio.hpp"
#include "portapack.hpp"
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
    for (char c : m_.filter_text) h = mix(h, (uint8_t)c);
    return h;
}
void CallCard::paint(Painter& p) {
    const Rect r = screen_rect();
    const int x = r.left(), y = r.top();
    if (!m_.playing) {
        card(p, r, "LLAMADA");
        text(p, x + 70, y + 30, "Sin llamadas", DIM, CARD);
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
        const int w = (int)t.size() * 8 + 10;
        if (cx + w > x + 230) break;
        const Color bg = (f & 2) ? (pv ? PRIV : GREEN) : (f & 1) ? CHIP_ENC : pv ? CHIP_PRIV : (!m_.act_gssi[i] || (f & 4)) ? CHIP_DIM : CHIP;
        const Color fg = (f & 2) ? Color{0, 0, 0} : pv ? TXT : (!m_.act_gssi[i] || (f & 4)) ? DIM : TXT;
        p.fill_rectangle({cx, y + 15, w, 19}, bg);
        text(p, cx + 5, y + 17, t, fg, bg);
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
        row(y + 74, "AFC", to_string_dec_int(i_.afc_hz) + " Hz");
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
        small(p, x + 4, y + 186, "Con cifrado ofrecido, cada terminal puede", DIM, BG);
        small(p, x + 4, y + 197, "ir cifrado (clase 3) o en claro (clase 1):", DIM, BG);
        small(p, x + 4, y + 208, "MSG CIFRADOS dice cuanto va cifrado.", DIM, BG);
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
        for (int k = 0; k < 32; k++)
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
        for (int k = 0; k < 32; k++) if (info_.chosen[k] == g) return true;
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

TetraSettingsView::TetraSettingsView(NavigationView& nav, bool auto_search, uint32_t lo, uint32_t hi,
                                     uint8_t* priv_mode, uint8_t* wake, std::function<void(bool, uint32_t, uint32_t)> on_done)
    : nav_{nav}, on_done_{on_done} {
    add_children({&text_amp, &text_lna, &text_vga, &text_band, &text_to, &text_mhz, &field_rf_amp, &field_lna,
                  &field_vga, &check_auto, &field_plan, &field_lo, &field_hi, &text_screen, &field_screen,
                  &text_bright, &text_priv, &field_priv, &text_wake, &field_wake, &text_info, &button_ok});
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
    check_auto.set_value(auto_search);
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
    button_ok.on_select = [this](Button&) {
        auto done = on_done_;
        const bool a = check_auto.value();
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

    // any frequency change (search, keypad, USB shell): the M4 starts over
    field_frequency.updated = [this](rf::Frequency) {
        retune_seq_++;
        if (m4_status_) m4_status_->retune_seq = retune_seq_;
    };
    field_frequency.set_step(6250);
    if (saved_freq_) field_frequency.set_value(saved_freq_);

    button_groups.on_select = [this](Button&) {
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
        info_view_ = nav_.push<TetraInfoView>(info_, &map_zoom_, &map_filter_, &map_age_);
        nav_.set_on_pop([this]() { info_view_ = nullptr; });
    };
    button_settings.on_select = [this](Button&) {
        nav_.push<TetraSettingsView>(auto_search_, search_lo_, search_hi_, &priv_mode_, &wake_call_, [this](bool a, uint32_t l, uint32_t h) {
            auto_search_ = a; search_lo_ = l; search_hi_ = h;
            save();
        });
    };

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
    audio::output::stop();
    receiver_model.disable();
    baseband::shutdown();
}

void TetraDvView::focus() {
    button_groups.focus();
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

// the ACELP codebooks from the SD card into the M4's RAM (once)
void TetraDvView::load_lsp(tetra_dv_status_t& s) {
    // from the firmware (no SD card needed): 1536, 3072 and 4096 bytes
    static const uint32_t sizes[3] = {768, 1536, 2048};
    const int16_t* src = tetra_lsp_flash;
    for (int t = 0; t < 3; t++) {
        std::memcpy(s.lsp_cb[t], src, sizes[t] * sizeof(int16_t));
        src += sizes[t];
    }
    s.lsp_loaded = 1;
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
    i.now_s = frames_running_ / 60U;
    for (int k = 0; k < 32; k++) i.chosen[k] = (k < MAX_GROUPS && filter_on_) ? chosen_[k] : (k < MAX_GROUPS ? chosen_[k] : 0U);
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
// in 25 kHz steps (50 ms each), then try the strongest carriers until one gives a BSCH (3 s each).

// keep_cell: another carrier of the same cell (trunking): the M4 keeps its scrambling code
void TetraDvView::tune(uint32_t f, bool keep_cell) {
    if (m4_status_) m4_status_->retune_keep_cell = keep_cell ? 1 : 0;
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
        if (p > cand_[near].p) {             // replace it, then move it up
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
    if (with_neighbours) for (int i = 0; i < n_nb_ && n_cand_ < 4; i++) add(nb_[i].hz, nb_[i].p);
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
    // a call being played: the screen on (when chosen) and its off timer held until the call ends
    if (model_.playing && wake_call_) {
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
                    const bool just_left = s->alloc_gssi == back_gssi_ && back_frames_ < 8U * 60U;
                    if (ah && d > 3000U && !s->alloc_enc && wanted && !s->playing && !just_left) {
                        control_f_ = f;
                        follow_um_ = s->alloc_um;
                        s->follow_um = s->alloc_um;
                        s->follow_gssi = s->alloc_gssi;
                        s->follow_a = s->alloc_priv ? s->alloc_a : 0U;
                        follow_frames_ = 0;
                        follow_alive_ = 0;
                        model_.follow_hz = ah;
                        search_ = Search::Follow;
                        tune(ah, true);
                        break;
                    }
                }
                // measure the neighbours (about 70 ms each, ~1 s in all): when the serving cell gets weak (3 s), at most
                // every 20 s (10 s when poor); during a call only when the cell is about to be lost; and every 3 min
                // anyway (no call) to find a clearly better cell before this one fails
                const bool poor = s->quality < 50U || s->power_db10 < -700;
                const bool weak = poor || s->quality < 80U || s->power_db10 < -550;
                weak_frames_ = (weak && (!model_.playing || s->quality < 30U)) ? weak_frames_ + 1U : 0U;
                ++since_nscan_;
                const bool due = (weak_frames_ > 3U * 60U && since_nscan_ > (poor ? 10U : 20U) * 60U) ||
                                 (!model_.playing && since_nscan_ > 3U * 60U * 60U);
                if (due && n_nb_ > 0 && auto_search_) {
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
                    if (mh && d > 3000U && mh != redirect_failed_ && mh != redirect_to_) {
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
                }
            } else {
                synced_frames_ = 0;
                used_noted_f_ = 0;   // back to a cell later: one more use
                if (auto_search_ && ++frames_no_cell_ > 6U * 60U) {
                    frames_no_cell_ = 0;
                    if (redirect_to_) { redirect_failed_ = redirect_to_; redirect_to_ = 0; }   // the main carrier did not answer
                    // signal lost: the known neighbours first, then the whole band
                    if (!sweep_after_verify_) {
                        search_known(true);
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
                for (uint32_t f = search_lo_; f <= search_hi_; f += 25000U) {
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
                search_ = Search::Track;
                frames_no_cell_ = 0;
                model_.searching = false;
                break;
            }
            if (verify_frames_ > 3U * 60U) {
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
            bool alive = s->playing != 0U;
            for (int i = 0; i < 8 && !alive && follow_um_; i++) alive = s->markers_active[i] == follow_um_;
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
            if (++i_nb_ < n_nb_) { tune(nb_[i_nb_].hz); wait_ = 4; break; }
            int best = 0;
            for (int i = 1; i < n_nb_; i++) if (nb_[i].p > nb_[best].p) best = i;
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

// a search while following a call: the M4 must play any call again
void TetraDvView::follow_clear() {
    if (m4_status_) {
        m4_status_->follow_um = 0;
        m4_status_->follow_gssi = 0;
        m4_status_->follow_a = 0;
    }
    follow_um_ = 0;
    model_.follow_hz = 0;
}

void TetraDvView::follow_end() {
    back_gssi_ = m4_status_ ? m4_status_->follow_gssi : 0;
    back_frames_ = 0;
    if (m4_status_) {
        m4_status_->follow_um = 0;
        m4_status_->follow_gssi = 0;
        m4_status_->follow_a = 0;
    }
    follow_um_ = 0;
    model_.follow_hz = 0;
    search_ = Search::Track;
    frames_no_cell_ = 0;
    tune(control_f_, true);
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
    if (s.lsp_loaded == 2) { model_.searching = false; model_.mcc = model_.mnc = 0; model_.search_text = "Falta " TETRA_DV_LSP_FILE; }
    update_cards();
}

}  // namespace ui::external_app::tetra_dv
