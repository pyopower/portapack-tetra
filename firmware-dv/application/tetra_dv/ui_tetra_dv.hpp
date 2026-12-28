/*
 * Tetra DV view (M0): TETRA receiver screen for the portapack-dv TETRA baseband (image PTDV).
 *   cell, signal level and quality, the call being played (group in big digits, name, timeslot, duration, who
 *   talks, voice level), active groups, last calls; buttons Grupos / Buscar / Ajustes.
 * Finds the control carrier by itself (power sweep, then a BSCH on the strongest carriers) and follows only the
 * groups chosen in the groups screen. Frequency and groups are kept on the SD card (SETTINGS/tetra_dv.ini);
 * group names come from /TETRA/grupos.txt ("1001=Grupo A", one per line).
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#ifndef __UI_TETRA_DV_H__
#define __UI_TETRA_DV_H__

#include "ui.hpp"
#include "ui_navigation.hpp"
#include "ui_receiver.hpp"
#include "ui_geomap.hpp"
#include "ui_freq_field.hpp"
#include "app_settings.hpp"
#include "radio_state.hpp"
#include "message.hpp"
#include "../../../../../firmware-dv/common/tetra_status.hpp"
#include "../../../../../firmware-dv/common/tetra_dmo_status.hpp"
#include "../../../../../firmware-dv/common/tetra_dmotx_status.hpp"
#include "../../../../../firmware-dv/common/tetra_dmo_tx.hpp"
#include "ui_textentry.hpp"

using namespace ui;

namespace ui::external_app::tetra_dv {

static constexpr int MAX_GROUPS = tetra_dv_status_t::FILTERS;   // groups to follow (the M4's filter_gssi + filter_more)
static constexpr int LIST_GROUPS = 56;  // groups in the groups screen (seen ones kept on the SD card)
static constexpr int PAGE_GROUPS = 9;   // check boxes per page
static constexpr int MAX_NAMES = 48;    // names from /TETRA/grupos.txt
static constexpr int HISTORY = 2;

// what the screen shows, filled from the M4 status and the M0's own state
struct TetraModel {
    bool synced{false}, searching{false};
    std::string search_text{};
    uint8_t search_pct{0};
    uint16_t mcc{0}, mnc{0};
    uint8_t cc{0};
    uint16_t la{0};
    const char* cell_name{nullptr};   // from /TETRA/celulas.txt by LA
    int16_t cell_id{-1};              // as other cells list it among their neighbours (-1 = not known)
    uint32_t freq{0};
    int32_t afc_hz{0};
    int16_t power_db10{-1200};
    uint8_t quality{0};
    bool playing{false};
    uint32_t gssi{0}, party{0};
    bool priv{false};                 // a private call: priv_a calls priv_b
    uint32_t priv_a{0}, priv_b{0};
    uint8_t marker{0}, tn{0};
    uint32_t secs{0};
    uint16_t voice{0};
    std::string filter_text{};
    uint8_t n_nb{0};
    uint32_t follow_hz{0};   // the call is on this traffic carrier (0 = on the control carrier)
    uint32_t act_gssi[8]{};
    uint8_t act_marker[8]{}, act_flags[8]{};   // flags: 1 encrypted or data, 2 playing, 4 not chosen, 8 private,
                                               // 16 encrypted
    // an encrypted call on the air (not played): shown when nothing is being played
    bool enc_on{false};
    uint32_t enc_gssi{0}, enc_party{0};
    uint8_t enc_marker{0}, enc_count{0};
    struct Past { uint8_t hh, mm; uint32_t gssi, secs; bool priv; } past[HISTORY]{};
    int n_past{0};
};

struct GroupName { uint32_t gssi; char name[14]; };

// base of the screen's cards: repainted only when what they show changed
class TetraCard : public Widget {
   public:
    TetraCard(Rect r, const TetraModel& m, const GroupName* names, const int& n_names)
        : Widget{r}, m_{m}, names_{names}, n_names_{n_names} {}
    void update() {
        const uint32_t k = key();
        if (k != key_) { key_ = k; set_dirty(); }
    }

   protected:
    virtual uint32_t key() const = 0;
    const char* name_of(uint32_t g) const;
    static uint32_t mix(uint32_t h, uint32_t v) { return (h ^ v) * 16777619U; }
    const TetraModel& m_;
    const GroupName* names_;
    const int& n_names_;
    uint32_t key_{0xFFFFFFFFU};
};

class TopStatus : public TetraCard {
   public:
    using TetraCard::TetraCard;
    uint32_t key() const override { return (m_.synced ? 1U : 0U) | (m_.searching ? 2U : 0U) | (m_.enc_on ? 4U : 0U); }
    void paint(Painter& p) override;
};
class CellCard : public TetraCard {
   public:
    using TetraCard::TetraCard;
    uint32_t key() const override;
    void paint(Painter& p) override;
};
class SignalCard : public TetraCard {
   public:
    using TetraCard::TetraCard;
    uint32_t key() const override;
    void paint(Painter& p) override;
};
class CallCard : public TetraCard {
   public:
    using TetraCard::TetraCard;
    uint32_t key() const override;
    void paint(Painter& p) override;
};
class ActiveCard : public TetraCard {
   public:
    using TetraCard::TetraCard;
    uint32_t key() const override;
    void paint(Painter& p) override;
};
class HistoryCard : public TetraCard {
   public:
    using TetraCard::TetraCard;
    uint32_t key() const override;
    void paint(Painter& p) override;
};

// INFO screen data: the cell's control data and the positions (LIP) heard, filled by the main view
struct TetraInfo {
    bool synced{false};
    uint16_t mcc{0}, mnc{0}, la{0}, services{0};
    uint8_t cc{0}, rxlev_min{0}, txpwr_max{0}, cck{0}, quality{0};
    uint32_t main_hz{0}, freq{0};
    int16_t power_db10{-1200};
    int32_t afc_hz{0};
    uint32_t res_enc{0}, res_clear{0}, sig_good{0}, sig_bad{0}, priv_seen{0}, sds_count{0}, lip_count{0};
    uint8_t syscode{0}, opt_flag{0};
    // air interface encryption with the user's keys: keys loaded, this cell's state (0 none, 1 decrypting, 2 wrong)
    uint8_t n_keys{0}, key_state{0};
    int32_t cal_ppb{0};   // the clock correction (Mayhem's, set from the cell's carrier)
    uint32_t decrypted{0}, dec_slots{0};
    // channel map: this carrier's 4 timeslots (live, from the AACH) and the calls allocated on other carriers
    uint32_t map_hz{0};
    uint8_t slot_state[4]{0xFF, 0xFF, 0xFF, 0xFF}, slot_priv[4]{};
    uint32_t slot_gssi[4]{}, slot_party[4]{};
    struct Alloc { uint32_t hz, gssi; uint8_t ts, priv, age_s; } alloc[6]{};   // ts: bit 3 = TN1 .. bit 0 = TN4
    int n_alloc{0};
    uint16_t resel{0};
    uint16_t hyper_cck{0}, subclass{0};
    uint32_t opt_val{0};
    struct Nb { uint32_t hz; uint16_t la; uint8_t id; } nb[8]{};
    int n_nb{0};
    static constexpr int MAX_POS = 64;   // terminals kept (Mayhem's GeoMap shows 30 of them)
    struct Pos { uint32_t issi; int32_t lat, lon; uint8_t hh, mm, err, vel, dir; uint32_t at_s; } pos[MAX_POS]{};   // micro-degrees
    uint32_t now_s{0};                   // seconds running (the positions' ages)
    // the group of each terminal, learnt when it talks in one
    static constexpr int MAX_IG = 128;
    struct IssiGroup { uint32_t issi, gssi; } ig[MAX_IG]{};
    int n_ig{0};
    uint32_t chosen[MAX_GROUPS]{};               // the groups marked (for "Mis grupos")
    uint32_t group_of(uint32_t issi) const {
        for (int k = 0; k < n_ig; k++) if (ig[k].issi == issi) return ig[k].gssi;
        return 0;
    }
    int n_pos{0};
    uint32_t seq{0};   // changes whenever something shown changes
};

class InfoPanel : public Widget {
   public:
    InfoPanel(Rect r, const TetraInfo& i)
        : Widget{r}, i_{i} {}
    void set_page(int p) { page_ = p; set_dirty(); }
    int page() const { return page_; }
    void update() { if (i_.seq != key_) { key_ = i_.seq; set_dirty(); } }
    void paint(Painter& p) override;

   private:
    const TetraInfo& i_;
    int page_{0};
    uint32_t key_{0xFFFFFFFFU};
};

class TetraInfoView : public View {
   public:
    // the map settings live in the main view (kept on the SD card): zoom, filter, maximum age
    TetraInfoView(NavigationView& nav, const TetraInfo& info, uint8_t* map_zoom, int32_t* map_filter, uint32_t* map_age);
    bool map_open() const { return map_ != nullptr; }
    void open_map();
    void update_map();
    void focus() override { button_cell.focus(); }
    std::string title() const override { return "Info TETRA"; };
    void refresh() {
        panel_.update();
        if (map_) *map_zoom_ = map_->osm_zoom();
        if (map_ && (info_.lip_count != map_lip_ || info_.now_s / 30U != map_age_)) update_map();
    }

   private:
    NavigationView& nav_;
    const TetraInfo& info_;
    InfoPanel panel_;
    GeoMapView* map_{nullptr};
    uint8_t* map_zoom_;                // OSM zoom of the map, kept (SD card) for the next time
    int32_t* map_filter_saved_;
    uint32_t* map_age_saved_;
    uint32_t map_lip_{0}, map_age_{0};
    int32_t map_filter_{0};            // 0 all, 1 the marked groups, else that group
    bool shown(uint32_t issi) const;
    Text text_map{{UI_POS_X(0), 244, 5 * 8, 16}, "Mapa:"};
    OptionsField field_map{{UI_POS_X(6), 244}, 12, {{"todos", 0}, {"mis grupos", 1}}};
    // how old a position may be to be drawn (0: all, also the ones from before this start)
    OptionsField field_age{{UI_POS_X(20), 244}, 7, {{"10 min", 600}, {"1 hora", 3600}, {"todas", 0}}};
    uint32_t map_max_age_{3600};
    Button button_cell{{2, 266, 57, 36}, "CELULA"};
    Button button_map{{61, 266, 57, 36}, "CANAL"};
    Button button_sec{{120, 266, 58, 36}, "SEGUR"};
    Button button_pos{{180, 266, 58, 36}, "POSIC"};
};

// Groups screen: a check box per known group (chosen ones first, then the most recently seen)
class TetraGroupsView : public View {
   public:
    TetraGroupsView(NavigationView& nav, const uint32_t* known, int n_known, const uint32_t* chosen,
                    const GroupName* names, int n_names, bool filter_on, std::function<void(const uint32_t*, bool)> on_done);
    void focus() override;
    std::string title() const override { return "Grupos TETRA"; };

   private:
    NavigationView& nav_;
    std::function<void(const uint32_t*, bool)> on_done_;   // the groups marked, filter on
    uint32_t groups_[LIST_GROUPS]{};
    bool on_[LIST_GROUPS]{};
    std::string labels_[LIST_GROUPS]{};
    int n_{0}, page_{0};
    bool filling_{false};   // show_page sets the boxes: not a user change
    Text text_help{{UI_POS_X(0), 0, screen_width, 16}, "Marca los grupos a escuchar:"};
    Checkbox checks_[PAGE_GROUPS];   // placed in the constructor, reused by every page
    Text text_none{{UI_POS_X(0), 3 * 16, screen_width, 16}, ""};
    Text text_page{{UI_POS_X(0), 244, screen_width, 16}, ""};
    Button button_prev{{2, 266, 40, 36}, "<"};
    Button button_all{{46, 266, 72, 36}, "Oir todos"};
    Button button_ok{{122, 266, 72, 36}, "Filtrar"};
    Button button_next{{198, 266, 40, 36}, ">"};
    void show_page(int page);
    void keep_page();
    void finish(bool all);
};

// Settings: receiver gains and the cell search
class TetraSettingsView : public View {
   public:
    TetraSettingsView(NavigationView& nav, uint8_t cell_mode, uint32_t lo, uint32_t hi, uint8_t* priv_mode, uint8_t* wake,
                      std::function<void(uint8_t, uint32_t, uint32_t)> on_done, std::function<void()> on_dmo = nullptr,
                      uint8_t* orient = nullptr, std::function<void()> on_keys = nullptr);
    void focus() override;
    std::string title() const override { return "Ajustes TETRA"; };

   private:
    NavigationView& nav_;
    std::function<void(uint8_t, uint32_t, uint32_t)> on_done_;
    Text text_amp{{UI_POS_X(0), 2, 17 * 8, 16}, "Amplificador RF:"};
    Text text_lna{{UI_POS_X(0), 22, 17 * 8, 16}, "LNA:"};
    Text text_vga{{UI_POS_X(0), 42, 17 * 8, 16}, "VGA:"};
    RFAmpField field_rf_amp{{18 * 8, 2}};
    LNAGainField field_lna{{18 * 8, 22}};
    VGAGainField field_vga{{18 * 8, 42}};
    // another cell: when a neighbour is better, only when this one is lost, or never (no search either)
    Text text_cell{{UI_POS_X(0), 66, 16 * 8, 16}, "Cambiar celula:"};
    OptionsField field_cell{{UI_POS_X(17), 66}, 12, {{"si es mejor", 0}, {"si se pierde", 1}, {"nunca", 2}}};
    Text text_band{{UI_POS_X(0), 90, screen_width, 16}, "Banda de busqueda:"};
    // TETRA band plan (downlink): value = lo * 1000 + hi in MHz, 0 = typed by hand
    OptionsField field_plan{{UI_POS_X(0), 108}, 26,
                            {{"Personalizada", 0},
                             {"390-395 Emergencias", 390395},
                             {"395-400 Civil", 395400},
                             {"390-400 Emerg.+Civil", 390400},
                             {"380-385 Emergencias", 380385},
                             {"385-390 Emergencias", 385390},
                             {"380-390 Emergencias", 380390},
                             {"410-420", 410420},
                             {"420-430 (410-430)", 420430},
                             {"450-460", 450460},
                             {"460-470 (450-470)", 460470},
                             {"915-921 (870-921)", 915921},
                             {"870-876 terminales", 870876},
                             {"851-866 America (800)", 851866},
                             {"370-380 (350-380)", 370380}}};
    NumberField field_lo{{UI_POS_X(2), 128}, 3, {100, 999}, 1, ' '};
    Text text_to{{UI_POS_X(7), 128, 16, 16}, "a"};
    NumberField field_hi{{UI_POS_X(10), 128}, 3, {100, 999}, 1, ' '};
    Text text_mhz{{UI_POS_X(15), 128, 4 * 8, 16}, "MHz"};
    // screen: switched off after a time without keys (or never), brightness when the board can set it
    Text text_screen{{UI_POS_X(0), 158, 16 * 8, 16}, "Apagar pantalla:"};
    OptionsField field_screen{{UI_POS_X(17), 158}, 9,
                              {{"nunca", 0}, {"15 s", 2}, {"30 s", 3}, {"1 min", 4}, {"3 min", 5},
                               {"5 min", 6}, {"10 min", 7}, {"1 hora", 8}}};
    Text text_bright{{UI_POS_X(0), 180, 16 * 8, 16}, "Brillo:"};
    NumberField field_bright{{UI_POS_X(17), 180}, 2, {1, 99}, 1, ' '};
    Text text_bright_fixed{{UI_POS_X(17), 180, 8 * 8, 16}, "fijo"};
    Text text_priv{{UI_POS_X(0), 202, 10 * 8, 16}, "Privadas:"};
    OptionsField field_priv{{UI_POS_X(10), 202}, 14, {{"no", 0}, {"de mis grupos", 1}, {"todas", 2}}};
    Text text_wake{{UI_POS_X(0), 224, 20 * 8, 16}, "Encender en llamada:"};
    OptionsField field_wake{{UI_POS_X(21), 224}, 2, {{"no", 0}, {"si", 1}}};
    Text text_info{{UI_POS_X(0), 246, screen_width, 16}, "Nombres: /TETRA/grupos.txt"};
    // main screen turned for a stand: shown instead of the names hint when the caller passes it
    Text text_orient{{UI_POS_X(0), 246, 9 * 8, 16}, "Pantalla:"};
    OptionsField field_orient{{UI_POS_X(9), 246}, 21,
                              {{"vertical", 0}, {"horiz. rueda derecha", 1}, {"horiz. rueda izquierda", 2}}};
    bool setting_plan_{false};
    std::function<void()> on_dmo_, on_keys_;
    Button button_dmo{{2, 266, 62, 32}, "DMO"};   // to the direct mode receiver
    Button button_ok{{68, 266, 104, 32}, "Aceptar"};
    Button button_keys{{176, 266, 62, 32}, "CLAVES"};   // the user's TEA keys
};

// The user's cipher keys (TEA), one per network: a list to pick one or add one, kept in /TETRA/claves.txt.
// changed() after each save: the main view sends them to the M4 again
class TetraKeysView : public View {
   public:
    TetraKeysView(NavigationView& nav, tetra_dv_status_t::Key* keys, uint8_t* n, std::function<void()> changed);
    void focus() override;
    void on_show() override { refresh(); }
    std::string title() const override { return "Claves TEA"; };

   private:
    void refresh();
    void edit(int i);   // i == *n_: a new one
    NavigationView& nav_;
    tetra_dv_status_t::Key* keys_;
    uint8_t* n_;
    std::function<void()> changed_;
    Text text_head{{UI_POS_X(0), 2, screen_width, 16}, "Red (MCC/MNC), cifrado y clave"};
    Button row0_{{2, 22, 236, 26}, ""}, row1_{{2, 50, 236, 26}, ""}, row2_{{2, 78, 236, 26}, ""}, row3_{{2, 106, 236, 26}, ""};
    Button row4_{{2, 134, 236, 26}, ""}, row5_{{2, 162, 236, 26}, ""}, row6_{{2, 190, 236, 26}, ""}, row7_{{2, 218, 236, 26}, ""};
    Button* rows_[tetra_dv_status_t::KEYS]{&row0_, &row1_, &row2_, &row3_, &row4_, &row5_, &row6_, &row7_};
    Text text_none{{UI_POS_X(0), 40, screen_width, 16}, "Ninguna"};
    Button button_new{{2, 266, 116, 32}, "NUEVA"};
    Button button_back{{122, 266, 116, 32}, "Volver"};
};

// One key: the network's MCC and MNC, the cipher and the 80-bit key (20 hex digits, typed with the keyboard)
class TetraKeyEditView : public View {
   public:
    TetraKeyEditView(NavigationView& nav, tetra_dv_status_t::Key* keys, uint8_t* n, int i, std::function<void()> changed);
    void focus() override;
    std::string title() const override { return "Clave TEA"; };

   private:
    void save();
    NavigationView& nav_;
    tetra_dv_status_t::Key* keys_;
    uint8_t* n_;
    int i_;
    std::function<void()> changed_;
    std::string hex_, edit_;
    Text text_mcc{{UI_POS_X(0), 10, 5 * 8, 16}, "MCC:"};
    NumberField field_mcc{{UI_POS_X(5), 10}, 4, {0, 1023}, 1, ' '};
    Text text_mnc{{UI_POS_X(11), 10, 5 * 8, 16}, "MNC:"};
    NumberField field_mnc{{UI_POS_X(16), 10}, 5, {0, 16383}, 1, ' '};
    Text text_alg{{UI_POS_X(0), 40, 9 * 8, 16}, "Cifrado:"};
    OptionsField field_alg{{UI_POS_X(9), 40}, 4, {{"TEA1", 1}, {"TEA2", 2}, {"TEA3", 3}}};
    Text text_key{{UI_POS_X(0), 70, screen_width, 16}, "Clave (20 cifras hex, toca):"};
    TextField field_key{{UI_POS_X(0), 90, screen_width, 16}, ""};
    Text text_state{{UI_POS_X(0), 120, screen_width, 16}, ""};
    Text text_note1{{UI_POS_X(0), 160, screen_width, 16}, "Solo claves que tengas tu."};
    Text text_note2{{UI_POS_X(0), 180, screen_width, 16}, "Se guardan en /TETRA/claves.txt"};
    Button button_save{{2, 266, 76, 32}, "Guardar"};
    Button button_del{{82, 266, 76, 32}, "Borrar"};
    Button button_cancel{{162, 266, 76, 32}, "Cancelar"};
};

class TetraDvView : public View {
    friend class TetraDmoView;

   public:
    TetraDvView(NavigationView& nav);
    ~TetraDvView();

    void focus() override;
    std::string title() const override { return "TETRA"; };

   private:
    void on_status(tetra_dv_status_t& s);
    void on_frame();
    void load_lsp(tetra_dv_status_t& s);
    void load_names();
    // /TETRA/claves.txt: "MCC MNC TEA1|TEA2|TEA3 key (20 hex digits)" per line, sent to the M4
    void load_keys();
    // the HackRF's clock corrected from the cell's announced main carrier (its AFC there), now and then without a call
    void calibrate(const tetra_dv_status_t* s, uint32_t f);
    int64_t cal_sum_{0};
    uint32_t cal_n_{0}, cal_wait_{0}, cal_steps_{0};
    int32_t cal_last_err_{0}, cal_start_ppb_{0};
    int8_t cal_sign_{1};
    bool cal_off_{false};
    void send_keys(tetra_dv_status_t* s);
    tetra_dv_status_t::Key keys_[tetra_dv_status_t::KEYS]{};
    uint8_t n_keys_{0};
    uint32_t keys_seq_{0};
    static int load_name_file(const std::filesystem::path& path, GroupName* out, int max);
    static constexpr int MAX_CELL_NAMES = 24;
    GroupName cell_names_[MAX_CELL_NAMES]{};   // "LA=name"
    int n_cell_names_{0};
    const char* cell_name(uint16_t la) const;
    // cell identifier of each main carrier, from the neighbour lists (the serving cell's own is not broadcast)
    struct CellId { uint32_t hz; uint8_t id; };
    static constexpr int MAX_IDS = 32;
    CellId ids_[MAX_IDS]{};
    bool ids_dirty_{false};
    void note_id(uint32_t hz, uint8_t id);
    int cell_id_of(uint32_t hz) const;
    void note_group(uint32_t g);
    void apply_filter();
    void save();
    void update_cards();
    void tune(uint32_t f, bool keep_cell = false);
    void start_search();
    void end_call();

    NavigationView& nav_;
    RxRadioState radio_state_{0 /* keep frequency */, 1750000 /* filter */, 3072000 /* sampling */};
    app_settings::SettingsManager settings_{"rx_tetra_dv", app_settings::Mode::RX};

    // kept on the SD card
    uint32_t saved_freq_{0};
    std::string saved_groups_{};
    std::string saved_seen_{};                // groups seen, most recent first (kept across power losses)
    std::string saved_cells_{};               // control cells used: "390525000:12,..." (main carrier:times)
    std::string saved_cellids_{};             // cell identifiers heard in neighbour lists: "390525000:11,..."
    std::string saved_members_{};             // individual SSIs heard in the chosen groups, most recent first
    bool filter_on_{true};                    // off: every group heard, the marked ones kept for later
    uint8_t priv_mode_{1};                    // private calls: 0 no, 1 of members of the chosen groups, 2 all
    uint8_t wake_call_{1};
    // main screen: 0 portrait, 1 landscape (wheel on the right), 2 landscape (wheel on the left); the other screens
    // stay portrait: the main one goes back to portrait before opening them and turns again on coming back
    uint8_t orient_{0};
    bool land_{false};
    void set_orientation(bool on);
    uint8_t map_zoom_{12};                    // the map's OSM zoom, as left
    int32_t map_filter_{0};                   // the map shows: 0 all, 1 the marked groups, else that group
    uint32_t map_age_{3600};                  // the map's maximum age (s), 0 all                    // a call played switches the screen on (off again after the set time)
    uint32_t search_lo_{390000000}, search_hi_{400000000};
    bool auto_search_{true};
    bool stay_{false};                        // on its cell while it is heard, better neighbours or not
    // receiver gains, volume and screen: Mayhem saves the gains only when the app is left, never in this firmware
    // (declared before store_, which loads them: a later member initializer would overwrite what was loaded)
    uint8_t saved_lna_{0xFF}, saved_vga_{0xFF}, saved_amp_{0xFF}, saved_volume_{0xFF};
    uint8_t saved_screen_{0xFF}, saved_bright_{0xFF};   // screen off: 0 never, else backlight_timeout_t + 1
    SettingsStore store_{
        "tetra_dv"sv,
        {{"freq"sv, &saved_freq_},
         {"groups"sv, &saved_groups_},
         {"seen"sv, &saved_seen_},
         {"cells"sv, &saved_cells_},
         {"members"sv, &saved_members_},
         {"cellids"sv, &saved_cellids_},
         {"privadas"sv, &priv_mode_},
         {"filter_on"sv, &filter_on_},
         {"wake_call"sv, &wake_call_},
         {"map_zoom"sv, &map_zoom_},
         {"map_filter"sv, &map_filter_},
         {"map_age"sv, &map_age_},
         {"search_lo"sv, &search_lo_},
         {"search_hi"sv, &search_hi_},
         {"auto_search"sv, &auto_search_},
         {"stay"sv, &stay_},
         {"lna"sv, &saved_lna_},
         {"vga"sv, &saved_vga_},
         {"rx_amp"sv, &saved_amp_},
         {"volume"sv, &saved_volume_},
         {"screen_off"sv, &saved_screen_},
         {"brightness"sv, &saved_bright_},
         {"pantalla"sv, &orient_}}};

    tetra_dv_status_t* m4_status_{nullptr};   // the M4's struct (to write the filter and the retune counter)
    uint32_t seen_[LIST_GROUPS]{};            // groups seen, most recent first
    uint32_t chosen_[MAX_GROUPS]{};           // groups to follow (0 = empty; all empty = every clear call)
    uint32_t retune_seq_{0};
    GroupName names_[MAX_NAMES]{};
    int n_names_{0};
    TetraModel model_{};
    uint32_t call_frames_{0};
    uint32_t frames_running_{0};
    bool seen_dirty_{false};
    uint32_t frames_since_save_{0};
    uint32_t radio_check_{0}, radio_dirty_{0};
    void check_radio();
    // members of the chosen groups (talkers heard in them): their private calls can be played
    static constexpr int MAX_MEMBERS = 32;
    uint32_t members_[MAX_MEMBERS]{};
    bool members_dirty_{false};
    uint8_t priv_sent_{0xFF}, wake_saved_{0xFF}, map_zoom_saved_{0xFF};
    int32_t map_filter_sent_{-1};
    uint32_t map_age_sent_{0xFFFFFFFFU};
    void note_member(uint32_t ssi);
    void push_members();
    // private calls seen: /TETRA/privadas.txt (time, caller, called), repeated D-SETUPs once
    uint32_t priv_seen_{0}, priv_log_a_{0}, priv_log_b_{0}, priv_log_frames_{0};
    void log_private(const tetra_dv_status_t& s);

    // cell search
    enum class Search : uint8_t { Track, Power, Verify, Neigh, Follow };
    Search search_{Search::Track};
    // a call followed on another carrier (a: the caller, a private one), and one that waits for it to end
    struct Followed { uint32_t hz, gssi, a; uint8_t um, ts; };
    Followed next_{};
    uint32_t next_frames_{0}, follow_rx_{0};
    void follow_to(const Followed& c);
    void retune(uint32_t f);
    // the cell lost: the neighbours measured (Search::Neigh), then tried by level
    bool lost_{false};
    void cell_lost();
    // /TETRA/viaje.txt: cells lost, measured and taken, and the signal as it goes (to look at after a drive)
    uint32_t trip_from_{0}, trip_lost_at_{0}, trip_at_{0};
    int16_t trip_db10_{0};
    void trip(const std::string& what);
    void trip_track();
    // the clock set by the network's time, once two broadcasts agree
    uint32_t net_seen_{0};
    int32_t net_diff_{0x7FFFFFFF};
    void network_clock();
    uint32_t frames_no_cell_{0};
    uint32_t scan_f_{0};
    int wait_{0};
    float power_min_{0};
    struct Cand { uint32_t f; float p; };
    Cand cand_[8]{};
    int n_cand_{0}, i_cand_{0};
    uint32_t verify_frames_{0}, bsch_base_{0};
    uint32_t redirect_to_{0}, redirect_failed_{0};   // jump to the cell's main carrier (SYSINFO); one that didn't answer
    uint32_t redirect_wait_{0}, quiet_frames_{0};     // ... tried again a minute later; frames since a call last played
    // neighbour cells of the serving cell (D-NWRK-BROADCAST, merged: the network rotates them)
    struct Nb { uint32_t hz; uint16_t la; float p; uint8_t id; };
    static constexpr int MAX_NB = 16;
    Nb nb_[MAX_NB]{};
    int n_nb_{0}, i_nb_{0};
    uint32_t nb_seq_seen_{0}, nb_cell_hz_{0};
    uint32_t weak_frames_{0}, since_nscan_{0}, serving_f_{0};
    // a cell whose bursts still come but whose signalling fails (CRC): seconds in a row, counters at the last second
    uint32_t fail_frames_{0}, fail_secs_{0}, sig_good_at_{0}, sig_bad_at_{0};
    float serving_p_{0};
    uint32_t came_f_{0}, came_to_{0}, came_frames_{0};   // the cell left for one of more level, until this one's quality is known
    float came_p_{0};
    // a carrier is worth its level only when its quality agrees: a strong one with interference counts as the weak one
    // that would sound the same. The lowest power measured is taken as the noise; the bad ones are remembered 20 min
    float floor_p_{0}, q_avg_{0};
    uint32_t q_from_{0}, q_frames_{0};
    struct Poor { uint32_t hz, at; float p, worth; };
    Poor poor_[6]{};
    float worth_of(uint32_t hz, float p) const;
    float judge(uint32_t hz, float p);
    void note_poor(uint32_t hz, float p, float worth);
    // the call being played has speech (its frames' CRC): one without any for 3 s holds neither the cell nor the screen
    uint32_t voice_good_{0}, voice_bad_{0}, voice_frames_{0}, voice_quiet_{0xFFFF};
    bool talking() const { return model_.playing && voice_quiet_ < 6U; }
    bool sweep_after_verify_{false};
    // trunking: following a group call on another carrier of the cell
    uint32_t alloc_seen_{0}, control_f_{0}, follow_frames_{0}, follow_alive_{0};
    uint8_t follow_um_{0};
    uint32_t back_gssi_{0}, back_frames_{0};   // the call just left: its repeated D-SETUPs are ignored for 8 s
    bool back_enc_{false};                     // it was encrypted: for 30 s, unless said to be clear
    uint32_t enc_frames_{0};                   // the call followed has been known as encrypted this long
    void follow_end();
    void follow_clear();
    // cells used before: tried first by a search (BUSCAR, signal lost), then the whole band
    struct Used { uint32_t hz, n; };
    static constexpr int MAX_USED = 6;
    Used used_[MAX_USED]{};
    uint32_t used_noted_f_{0}, synced_frames_{0};
    void note_cell(uint32_t hz);
    void search_known(bool with_neighbours);
    // spectrum search: one 2 MHz wide shot per MHz of the band
    uint32_t shot_lo_{0}, shot_seq_{0}, shot_wait_{0};
    void add_cand(uint32_t f, float p);
    void end_spectrum();

    RxFrequencyField field_frequency{{UI_POS_X(0), 0}, nav_};
    AudioVolumeField field_volume{{screen_width - 2 * 8, 0}};
    TopStatus top_{{104, 0, 104, 16}, model_, names_, n_names_};
    // the view is 240 x 304 (Mayhem's status bar is above it)
    CellCard cell_{{2, 18, 236, 40}, model_, names_, n_names_};
    SignalCard signal_{{2, 60, 236, 36}, model_, names_, n_names_};
    CallCard call_{{2, 98, 236, 94}, model_, names_, n_names_};
    ActiveCard active_{{2, 194, 236, 38}, model_, names_, n_names_};
    HistoryCard history_{{2, 234, 236, 24}, model_, names_, n_names_};
    Button button_groups{{2, 266, 57, 36}, "GRUPOS"};
    Button button_search{{61, 266, 57, 36}, "BUSCAR"};
    Button button_info{{120, 266, 58, 36}, "INFO"};
    Button button_settings{{180, 266, 58, 36}, "AJUSTES"};
    // INFO screen
    TetraInfo info_{};
    TetraInfoView* info_view_{nullptr};
    uint32_t sds_r_{0};
    bool sds_r_set_{false};
    void on_sds(const tetra_dv_status_t::Sds& e);
    void fill_info(const tetra_dv_status_t& s);
    void load_positions();
    uint32_t alloc_map_seen_{0}, alloc_tick_{0};
    bool was_asleep_{false};

    MessageHandlerRegistration message_handler_status{
        Message::ID::FIFOData,
        [this](Message* const p) {
            const auto message = static_cast<const FIFODataMessage*>(p);
            auto* s = reinterpret_cast<tetra_dv_status_t*>(const_cast<int8_t*>(message->data));
            if (s && s->magic == TETRA_DV_MAGIC) this->on_status(*s);
        }};

    MessageHandlerRegistration message_handler_frame_sync{
        Message::ID::DisplayFrameSync,
        [this](const Message* const) { this->on_frame(); }};

    // frequency from the USB shell (setfreq)
    MessageHandlerRegistration message_handler_freqchg{
        Message::ID::FreqChangeCommand,
        [this](Message* const p) {
            const auto message = static_cast<const FreqChangeCommandMessage*>(p);
            this->field_frequency.set_value(message->freq);
        }};
};

// ---------------------------------------------------------------------------------------------------------------
// Direct mode (DMO, image PTDM): terminals talking to each other without the network, directly or through a DMO
// repeater or gateway. One channel: the call on it (who calls whom, who talks, encrypted or not), the last events
// and short data. Frequency and gains kept apart from the network mode (SETTINGS/tetra_dmo.ini).

struct DmoModel {
    bool tracking{false};
    int32_t afc_hz{0};
    int16_t power_db10{-1200};
    uint8_t quality{0};
    uint32_t freq{0};
    bool in_call{false}, traffic{false}, group{false}, enc{false};
    uint8_t comm{0};
    uint16_t relay{0};
    uint32_t dst{0}, talker{0}, last_talker{0};
    uint16_t voice{0};
    uint32_t secs{0};
    uint32_t crc_good{0}, crc_bad{0}, bursts{0};
    // scan
    bool scanning{false};
    std::string scan_text{};
    uint8_t scan_pct{0};
    uint16_t n_excl{0};
    static constexpr int LINES = 6;
    std::string lines[LINES]{};   // newest first
    uint8_t line_col[LINES]{};    // 0 normal, 1 encrypted, 2 short data
    uint32_t lines_seq{0};
};

class DmoCard : public Widget {
   public:
    DmoCard(Rect r, const DmoModel& m, const GroupName* names, const int& n_names)
        : Widget{r}, m_{m}, names_{names}, n_names_{n_names} {}
    void update() {
        const uint32_t k = key();
        if (k != key_) { key_ = k; set_dirty(); }
    }

   protected:
    virtual uint32_t key() const = 0;
    const char* name_of(uint32_t g) const;
    static uint32_t mix(uint32_t h, uint32_t v) { return (h ^ v) * 16777619U; }
    const DmoModel& m_;
    const GroupName* names_;
    const int& n_names_;
    uint32_t key_{0xFFFFFFFFU};
};
class DmoTop : public DmoCard {
   public:
    using DmoCard::DmoCard;
    uint32_t key() const override;
    void paint(Painter& p) override;
};
class DmoSignal : public DmoCard {
   public:
    using DmoCard::DmoCard;
    uint32_t key() const override;
    void paint(Painter& p) override;
};
class DmoCall : public DmoCard {
   public:
    using DmoCard::DmoCard;
    uint32_t key() const override;
    void paint(Painter& p) override;
};
class DmoLog : public DmoCard {
   public:
    using DmoCard::DmoCard;
    uint32_t key() const override;
    void paint(Painter& p) override;
};

class TetraDmoView : public View {
   public:
    TetraDmoView(NavigationView& nav);
    ~TetraDmoView();
    void focus() override;
    std::string title() const override { return "TETRA DMO"; };

   private:
    void on_status(tetra_dmo_status_t& s);
    void on_frame();
    void add_line(const std::string& s, uint8_t col);
    void on_event(const tetra_dmo_status_t::Event& e);
    void on_sds(const tetra_dmo_status_t::Sds& e);
    std::string party(uint32_t ssi, bool group) const;
    void update_cards();
    void save();
    // the transmitter view takes the baseband: the receiver stops while it is open
    void rx_stop();
    void rx_start();
    // scan: the band swept by spectrum (1 MHz steps), each channel clearly above the noise listened to for 1.5 s:
    // a DMO sync burst stops the scan there (until the call ends), a network's marks the carrier for 30 min, anything
    // else for 2 min
    enum class Scan : uint8_t { Off, Shot, Dwell, Hold };
    void scan_start();
    void scan_stop();
    void scan_tune(uint32_t f);
    void scan_shot(const tetra_dmo_status_t& s);
    void scan_next();
    void scan_step(const tetra_dmo_status_t& s);
    bool excluded(uint32_t hz) const;
    void exclude(uint32_t hz, uint32_t secs);
    // memories: DMO channels kept on the SD card (found by the band scan, or MEM+); the memory scan listens to each
    static constexpr int MAX_MEM = 16;
    uint32_t mem_[MAX_MEM]{};
    int n_mem_{0};
    int mem_find(uint32_t hz) const;
    bool mem_add(uint32_t hz);
    void mem_remove(uint32_t hz);
    void mem_button();
    bool scan_mem_{false};          // the scan running goes through the memories
    Scan scan_{Scan::Off};
    bool scan_tuning_{false};
    uint32_t shot_lo_{0}, shot_seq_{0}, shot_wait_{0};
    struct Cand { uint32_t hz; float snr; };
    static constexpr int MAX_CAND = 16;
    Cand cand_[MAX_CAND]{};
    int n_cand_{0}, i_cand_{0};
    struct Excl { uint32_t hz, until; };
    static constexpr int MAX_EXCL = 48;
    Excl excl_[MAX_EXCL]{};
    uint32_t dwell_frames_{0}, dwell_dmo0_{0}, dwell_tmo0_{0}, hold_bursts_{0}, hold_quiet_{0};
    uint32_t sweeps_{0};

    NavigationView& nav_;
    RxRadioState radio_state_{0 /* keep frequency */, 1750000 /* filter */, 3072000 /* sampling */};
    app_settings::SettingsManager settings_{"rx_tetra_dmo", app_settings::Mode::RX};
    uint32_t scan_lo_{380}, scan_hi_{400};   // MHz
    uint8_t scan_src_{0};                     // 0 band, 1 memories
    std::string saved_mem_{};                 // "390112500,390137500" 
    uint32_t saved_freq_{0};
    uint8_t saved_lna_{0xFF}, saved_vga_{0xFF}, saved_amp_{0xFF}, saved_volume_{0xFF};
    SettingsStore store_{
        "tetra_dmo"sv,
        {{"freq"sv, &saved_freq_},
         {"lna"sv, &saved_lna_},
         {"vga"sv, &saved_vga_},
         {"amp"sv, &saved_amp_},
         {"volumen"sv, &saved_volume_},
         {"scan_lo"sv, &scan_lo_},
         {"scan_hi"sv, &scan_hi_},
         {"scan_modo"sv, &scan_src_},
         {"memorias"sv, &saved_mem_}}};

    DmoModel model_{};
    GroupName names_[MAX_NAMES]{};
    int n_names_{0};
    tetra_dmo_status_t* m4_{nullptr};
    uint32_t retune_seq_{0};
    uint32_t ev_r_{0}, sds_r_{0};
    bool rings_set_{false};
    uint32_t frames_{0}, call_frames_{0};
    uint32_t dirty_frames_{0};

    RxFrequencyField field_frequency{{UI_POS_X(0), 0}, nav_};
    AudioVolumeField field_volume{{screen_width - 2 * 8, 0}};
    DmoTop top_{{104, 0, 104, 16}, model_, names_, n_names_};
    DmoSignal signal_{{2, 18, 236, 36}, model_, names_, n_names_};
    DmoCall call_{{2, 56, 236, 96}, model_, names_, n_names_};
    DmoLog log_{{2, 154, 236, 74}, model_, names_, n_names_};
    Text text_lna{{UI_POS_X(0), 230, 4 * 8, 16}, "LNA"};
    LNAGainField field_lna{{4 * 8, 230}};
    Text text_vga{{UI_POS_X(10), 230, 4 * 8, 16}, "VGA"};
    VGAGainField field_vga{{14 * 8, 230}};
    Text text_amp{{UI_POS_X(20), 230, 4 * 8, 16}, "AMP"};
    RFAmpField field_rf_amp{{24 * 8, 230}};
    Text text_scan{{UI_POS_X(0), 248, 5 * 8, 16}, "Scan"};
    OptionsField field_scan_src{{UI_POS_X(5), 248}, 8, {{"banda", 0}, {"memorias", 1}}};
    NumberField field_scan_lo{{UI_POS_X(15), 248}, 3, {100, 999}, 1, ' '};
    Text text_scan_to{{UI_POS_X(19), 248, 8, 16}, "a"};
    NumberField field_scan_hi{{UI_POS_X(21), 248}, 3, {100, 999}, 1, ' '};
    Text text_scan_mhz{{UI_POS_X(25), 248, 3 * 8, 16}, "MHz"};
    Button button_scan{{2, 268, 57, 34}, "SCAN"};
    Button button_mem{{61, 268, 57, 34}, "MEM+"};
    Button button_tx{{120, 268, 57, 34}, "TX"};
    Button button_net{{179, 268, 59, 34}, "RED"};

    MessageHandlerRegistration message_handler_status{
        Message::ID::FIFOData,
        [this](Message* const p) {
            const auto message = static_cast<const FIFODataMessage*>(p);
            auto* s = reinterpret_cast<tetra_dmo_status_t*>(const_cast<int8_t*>(message->data));
            if (s && s->magic == TETRA_DMO_MAGIC) this->on_status(*s);
        }};
    MessageHandlerRegistration message_handler_frame_sync{
        Message::ID::DisplayFrameSync,
        [this](const Message* const) { this->on_frame(); }};
    MessageHandlerRegistration message_handler_freqchg{
        Message::ID::FreqChangeCommand,
        [this](Message* const p) {
            const auto message = static_cast<const FreqChangeCommandMessage*>(p);
            this->field_frequency.set_value(message->freq);
        }};
};

// DMO transmitter (image PTDT): short data to terminals in direct mode, for a lab. Only on 430-440 MHz (amateur
// band): never on the emergency services' TETRA bands. Own ISSI, destination, MNI (MCC / MNC: the terminals listen
// only to their own), text or status; kept on the SD card (SETTINGS/tetra_dmotx.ini).
class TetraDmoTxView : public View {
   public:
    TetraDmoTxView(NavigationView& nav, uint32_t channel_hz, std::function<void()> on_close);
    ~TetraDmoTxView();
    void focus() override;
    std::string title() const override { return "TETRA DMO TX"; };
    static constexpr uint32_t TX_LO = 430000000U, TX_HI = 440000000U;

   private:
    void on_status(tetra_dmotx_status_t& s);
    void on_frame();
    void send(bool text);
    void tx_off();
    static void put_slot(void* ctx, unsigned n, const uint8_t* slot);

    NavigationView& nav_;
    uint32_t channel_{0};
    std::function<void()> on_close_;
    TxRadioState radio_state_{0 /* frequency */, 1750000 /* bandwidth */, 2304000 /* sampling */};
    uint32_t issi_{1001}, dst_{9}, mcc_{901}, mnc_{9999}, status_val_{32773};
    uint8_t gain_{20}, amp_{0};
    std::string text_{"Hola desde el HackRF"};
    SettingsStore store_{
        "tetra_dmotx"sv,
        {{"issi"sv, &issi_},
         {"destino"sv, &dst_},
         {"mcc"sv, &mcc_},
         {"mnc"sv, &mnc_},
         {"estado"sv, &status_val_},
         {"ganancia"sv, &gain_},
         {"amp"sv, &amp_},
         {"texto"sv, &text_}}};
    dv::TetraDmoTx tx_{};
    tetra_dmotx_status_t* m4_{nullptr};
    bool sending_{false}, overflow_{false};
    bool accepted_{false};          // the legal notice accepted (once each time the view opens)
    uint32_t wait_seq_{0}, frames_{0}, timeout_{0};
    std::string edit_{};

    Text text_chan{{UI_POS_X(0), 4, screen_width, 16}, ""};
    Text text_issi{{UI_POS_X(0), 28, 10 * 8, 16}, "Mi ISSI:"};
    NumberField field_issi{{UI_POS_X(11), 28}, 8, {1, 16777215}, 1, ' '};
    Text text_dst{{UI_POS_X(0), 48, 10 * 8, 16}, "Destino:"};
    NumberField field_dst{{UI_POS_X(11), 48}, 8, {1, 16777215}, 1, ' '};
    Text text_mcc{{UI_POS_X(0), 68, 5 * 8, 16}, "MCC:"};
    NumberField field_mcc{{UI_POS_X(5), 68}, 4, {0, 1023}, 1, ' '};
    Text text_mnc{{UI_POS_X(11), 68, 5 * 8, 16}, "MNC:"};
    NumberField field_mnc{{UI_POS_X(16), 68}, 5, {0, 16383}, 1, ' '};
    Text text_txt{{UI_POS_X(0), 92, 7 * 8, 16}, "Texto:"};
    TextField field_text{{UI_POS_X(0), 110, screen_width, 16}, ""};
    Text text_est{{UI_POS_X(0), 134, 8 * 8, 16}, "Estado:"};
    NumberField field_status{{UI_POS_X(11), 134}, 5, {0, 65535}, 1, ' '};
    Text text_gain{{UI_POS_X(0), 158, 12 * 8, 16}, "Ganancia TX:"};
    NumberField field_gain{{UI_POS_X(13), 158}, 2, {0, 47}, 1, ' '};
    Checkbox check_amp{{UI_POS_X(17), 154}, 3, "Amp"};
    Text text_info1{{UI_POS_X(0), 186, screen_width, 16}, "Requiere licencia e indicativo"};
    Text text_info2{{UI_POS_X(0), 204, screen_width, 16}, "430-440 MHz, mejor con cable"};
    Text text_state{{UI_POS_X(0), 230, screen_width, 16}, ""};
    Button button_text{{2, 266, 116, 36}, "ENVIAR TEXTO"};
    Button button_status{{122, 266, 116, 36}, "ENVIAR ESTADO"};

    MessageHandlerRegistration message_handler_status{
        Message::ID::FIFOData,
        [this](Message* const p) {
            const auto message = static_cast<const FIFODataMessage*>(p);
            auto* s = reinterpret_cast<tetra_dmotx_status_t*>(const_cast<int8_t*>(message->data));
            if (s && s->magic == TETRA_DMOTX_MAGIC) this->on_status(*s);
        }};
    MessageHandlerRegistration message_handler_frame_sync{
        Message::ID::DisplayFrameSync,
        [this](const Message* const) { this->on_frame(); }};
};

}  // namespace ui::external_app::tetra_dv

#endif /*__UI_TETRA_DV_H__*/
