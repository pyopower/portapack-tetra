# TETRA baseband image for the PortaPack firmware. Included at the end of
# mayhem/firmware/baseband/CMakeLists.txt (after DeclareTargets is defined).
# SPDX-License-Identifier: GPL-3.0-or-later

get_filename_component(DV_REPO ${CMAKE_SOURCE_DIR}/.. ABSOLUTE)
set(DV_DIR ${DV_REPO}/firmware-dv)
set(DV_NEO ${DV_REPO}/mbelib-neo)
set(DV_GEN ${CMAKE_CURRENT_BINARY_DIR}/dv_gen)

file(MAKE_DIRECTORY ${DV_GEN}/mbelib-neo)
file(READ ${DV_NEO}/include/mbelib-neo/version.h.in DV_NEO_VER)
string(REPLACE "@PROJECT_VERSION@" "pinned" DV_NEO_VER "${DV_NEO_VER}")
file(WRITE ${DV_GEN}/mbelib-neo/version.h "${DV_NEO_VER}")

### Tetra DV: TETRA receiver with voice (external app image)
set(DV_TETRA_C
  ${DV_DIR}/baseband/tetra_acelp_tables_ram.c
  ${DV_NEO}/src/tetra/tetra_acelp_decoder.c
  ${DV_NEO}/src/tetra/tetra_acelp_dsp.c
  ${DV_DIR}/common/tetra_tea.c
)
# in the firmware dedicated to TETRA the image is built in (no external app)
if(TETRA_FIRMWARE)
  set(add_to_firmware TRUE)
else()
  set(add_to_firmware FALSE)
endif()
set(MODE_CPPSRC ${DV_DIR}/baseband/proc_tetra_dv.cpp ${DV_TETRA_C})
set(MODE_INCDIR ${DV_DIR}/common ${DV_DIR}/baseband ${DV_NEO}/include ${DV_NEO}/src/internal ${DV_GEN})
set(MODE_FLAGS "")
DeclareTargets(PTDV tetra_dv)
set_source_files_properties(${DV_DIR}/baseband/proc_tetra_dv.cpp PROPERTIES COMPILE_FLAGS "-Os -flifetime-dse=1 -fcx-limited-range ${DV_TETRA_FLAGS}")
set_source_files_properties(${DV_TETRA_C} PROPERTIES COMPILE_FLAGS
  "-std=gnu11 -Os -w -ffunction-sections -fdata-sections -D__thread= -DNDEBUG -I${DV_NEO}/include -I${DV_NEO}/src -I${DV_NEO}/src/internal -I${DV_GEN}")
# an external app's M0 part and M4 image share the 40 KiB m4_code region (the packer checks the total): the
# default 32 KiB cap per image is lifted for this one. In the firmware dedicated to TETRA the app's M0 part is in the
# firmware, so the image has all 40 KiB, and with them the ciphers (TEA, a key the user puts in); the external app has
# no room for them
if(TETRA_FIRMWARE)
  target_link_libraries(baseband_tetra_dv.elf -Wl,--defsym=LD_M4_FLASH_LEN=40960)
else()
  target_link_libraries(baseband_tetra_dv.elf -Wl,--defsym=LD_M4_FLASH_LEN=38912)
  set_source_files_properties(${DV_DIR}/baseband/proc_tetra_dv.cpp PROPERTIES COMPILE_FLAGS
    "-Os -flifetime-dse=1 -fcx-limited-range -DTETRA_DV_NO_TEA=1 ${DV_TETRA_FLAGS}")
endif()
# its byte tables in RAM, copied by the M0 (their 1.5 KB do not fit in the image)
target_compile_definitions(baseband_tetra_dv.elf PRIVATE TETRA_TEA_RAM=1)

### Tetra DMO: TETRA direct mode receiver with voice (image PTDM, chosen from the TETRA screen)
set(MODE_CPPSRC ${DV_DIR}/baseband/proc_tetra_dmo.cpp)
set(MODE_INCDIR ${DV_DIR}/common ${DV_DIR}/baseband ${DV_NEO}/include ${DV_NEO}/src/internal ${DV_GEN})
set(MODE_FLAGS "")
DeclareTargets(PTDM tetra_dmo)
set_source_files_properties(${DV_DIR}/baseband/proc_tetra_dmo.cpp PROPERTIES COMPILE_FLAGS "-Os -fcx-limited-range ${DV_TETRA_FLAGS}")
target_sources(baseband_tetra_dmo.elf PRIVATE ${DV_TETRA_C})
target_link_libraries(baseband_tetra_dmo.elf -Wl,--defsym=LD_M4_FLASH_LEN=38912)

### Tetra DMO TX: TETRA direct mode transmitter (image PTDT, short data for a lab with real terminals)
set(MODE_CPPSRC ${DV_DIR}/baseband/proc_tetra_dmotx.cpp)
set(MODE_INCDIR ${DV_DIR}/common ${DV_DIR}/baseband)
set(MODE_FLAGS "-Os")
DeclareTargets(PTDT tetra_dmotx)
