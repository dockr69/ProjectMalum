#pragma once
/* HDMI audio device of the Q8B: the engine of hdmi_audio_engine.cpp over the audio DSP (q8b_audio_out.hpp).
 * Off without boot-arg malum_q8b_audio=1; board only, see README.md for what has to be known before. */
namespace malum::q8b_audio {
/* After q8b_adsp_probe::run_if_requested(). `firmware_picture`: UEFI's framebuffer was found, so the display block is
 * clocked and its registers may be read. True when the device was published. */
bool start_if_requested(bool firmware_picture) noexcept;
/* Before halt or restart: takes the DSP's graph down, waits 100 ms at most. */
void quiesce() noexcept;
} // namespace malum::q8b_audio
