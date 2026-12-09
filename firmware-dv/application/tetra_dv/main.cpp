// Copy of Mayhem's TETRA RX app (external/tetra_rx, GPL-2.0-or-later) running the portapack-dv TETRA baseband (image PTDV).
/*
 * Copyright (C) 2026 HTotoo
 *
 * This file is part of PortaPack.
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2, or (at your option)
 * any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; see the file COPYING.  If not, write to
 * the Free Software Foundation, Inc., 51 Franklin Street,
 * Boston, MA 02110-1301, USA.
 */

#include "ui_tetra_dv.hpp"
#include "ui_navigation.hpp"
#include "external_app.hpp"

namespace ui::external_app::tetra_dv {
void initialize_app(ui::NavigationView& nav) {
    nav.push<TetraDvView>();
}
}  // namespace ui::external_app::tetra_dv
extern "C" {

__attribute__((section(".external_app.app_tetra_dv.application_information"), used)) application_information_t _application_information_tetra_dv = {
    /*.memory_location = */ (uint8_t*)0x00000000,
    /*.externalAppEntry = */ ui::external_app::tetra_dv::initialize_app,
    /*.header_version = */ CURRENT_HEADER_VERSION,
    /*.app_version = */ VERSION_MD5,

    /*.app_name = */ "Tetra DV",
    /*.bitmap_data = */ {
        0xE0,
        0x0F,
        0x18,
        0x38,
        0xE4,
        0x67,
        0x7E,
        0xCE,
        0xC7,
        0xCC,
        0x00,
        0x00,
        0xFF,
        0x4F,
        0xBA,
        0xB2,
        0x9A,
        0xEE,
        0xBA,
        0xB2,
        0x00,
        0x00,
        0x3B,
        0xE3,
        0x73,
        0x7E,
        0xC6,
        0x27,
        0x1C,
        0x18,
        0xF0,
        0x07,
    },
    /*.icon_color = */ ui::Color::orange().v,
    /*.menu_location = */ app_location_t::RX,
    /*.desired_menu_position = */ -1,

    /*.m4_app_tag = */ {'P', 'T', 'D', 'V'},
    /*.m4_app_offset = */ 0x00000000,  // will be filled at compile time
};
}
