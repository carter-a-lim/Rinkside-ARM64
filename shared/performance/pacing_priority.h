// Thread-priority boost for the guest pacing threads (NHL_PRIORITY, default ON; "0"/"off"
// disables). Defined in shared/performance/cpu_affinity.cpp, which owns the Windows headers.
//
// The SDK's GPU VSync (vblank dispatch) and GPU Commands (guest command processing and the
// direct renderer's OnSwap) XThreads, the Vulkan submission worker and the UI thread that
// presents (NotePresentedSwap; WaitForPresenter blocks the command processor on it) run at
// THREAD_PRIORITY_HIGHEST, so foreground-priority work on the pinned P-cores cannot starve
// them. While a match is live (SITCOM 3/4/5) and the game window is not the foreground window
// they go one notch higher (THREAD_PRIORITY_TIME_CRITICAL); back in front, or in the menus,
// they drop to HIGHEST. The guest simulation thread is left at its base priority (its frame
// poll is a spin loop that costs ~14 fps at HIGHEST and starves the UI thread at 15). Only
// those threads are touched, not the rest of the process. NHL_PRIORITY=0 disables;
// NHL_PRIORITY_LEVEL=10 keeps the unfocused bump at HIGHEST for A/B.
#pragma once

void rex_start_pacing_priority();
void rex_note_match_live(bool live);
void rex_note_present_thread();
