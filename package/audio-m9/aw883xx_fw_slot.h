/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Clean-room placeholder slot for the optional Awinic AW883xx amplifier tuning
 * containers (aw883xx_acf_gyt.bin / aw883xx_acf_yc.bin / awinic_params.bin /
 * awinic_sinwave_params.bin) of the TB375FC.
 *
 * The ported audio path runs the four AW883xx SmartPAs in DSP-bypass mode
 * (SYSCTRL.DSPBY = 1), so no vendor firmware or ACF container is needed and this
 * header is NOT included by package/audio-m9/Tb375fcAudio.cpp. It exists so that a
 * later DSP-mode experiment can embed device-extracted containers without adding
 * vendor bytes to git: post-build injection fills the array, exactly like
 * package/mali-m5/mali_csffw_embedded.h and package/touch-m4/nvt_fw_tm_embedded.h.
 *
 * Zero vendor firmware bytes are committed here. The slot length below is a
 * placeholder, not a measured size (the 2026-12-27 read-only collection listed
 * the file names in /vendor/firmware but could not read them without root); a
 * build that needs DSP mode must set the length to the extracted container size
 * and verify its SHA-256 against proprietary-files.txt before linking.
 */
#pragma once
#include <stdint.h>

#ifndef TB375FC_AW883XX_ACF_SLOT_BYTES
#define TB375FC_AW883XX_ACF_SLOT_BYTES 65536u
#endif

static uint8_t kTb375fcAw883xxAcfData[TB375FC_AW883XX_ACF_SLOT_BYTES]
    __attribute__((used, aligned(16), section("__DATA,__data"))) = {
    'A','W','8','8','3','X','X','_','A','C','F','_','S','L','O','T','_','V','1','\0'
};
static const uint32_t kTb375fcAw883xxAcfSize = sizeof(kTb375fcAw883xxAcfData);
