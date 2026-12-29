// SPDX-License-Identifier: BSD-2-Clause-Patent
// Copyright (c) 2026, TB375FC contributors
//
// TB375FC macOS 27.3 audio bootstrap.
//
// The imported MT6897 audio driver (Tb375fcAudio.cpp) exposes tb375fc_audio_probe(),
// which is gated on the `audio=N` boot-arg and is a no-op without it. This file is the
// only thing that calls it, so the audio archive is self-contained: it does not need a
// change in package/macos-gop/Tb375fcMacosBootstrap.cpp.
//
// The worker waits for IOResources so the ShengAudio IOService can attach to the
// platform, then hands over to the driver. Every hardware action (SPM audio domain,
// APLL2, ETDM_OUT4, four AW883xx amplifiers, user client) stays behind audio=N.
#include <IOKit/IOLib.h>
#include <IOKit/IOService.h>
#include <kern/startup.h>
#include <kern/thread.h>
#include <pexpert/pexpert.h>

extern "C" void tb375fc_audio_probe(void);

namespace {

static void __attribute__((noreturn)) tb375fc_audio_bootstrap_thread(void *param __unused,
                                                                    wait_result_t wr __unused)
{
    for (unsigned tries = 0; tries < 400; ++tries) {
        if (IOService::getResourceService() != nullptr) break;
        IOSleep(50);
    }
    tb375fc_audio_probe();
    thread_terminate(current_thread());
    __builtin_unreachable();
}

static void tb375fc_audio_bootstrap_init(void)
{
    uint32_t mode = 0;
    if (!PE_parse_boot_argn("audio", &mode, sizeof(mode)) || mode == 0U) {
        /* Default off: do not even start the worker without audio=N. */
        return;
    }
    thread_t th = THREAD_NULL;
    if (kernel_thread_start(tb375fc_audio_bootstrap_thread, nullptr, &th) == KERN_SUCCESS &&
        th != THREAD_NULL) {
        thread_deallocate(th);
        kprintf("[tb375fc-audio] bootstrap scheduled (audio=%u)\n", mode);
    } else {
        kprintf("[tb375fc-audio] ERROR: kernel_thread_start failed\n");
    }
}

}  // namespace

STARTUP(EARLY_BOOT, STARTUP_RANK_LAST, tb375fc_audio_bootstrap_init);
