#include "audio_sdl.hpp"
#include "platform/log.hpp"

namespace foyer::libretro {

AudioSinkSdl& AudioSinkSdl::instance() {
    static AudioSinkSdl s;
    return s;
}

bool AudioSinkSdl::init(unsigned sample_rate) {
    if (m_dev) return true;
    if (sample_rate == 0) sample_rate = 48000;

    SDL_AudioSpec want{}, have{};
    want.freq     = (int)sample_rate;
    want.format   = AUDIO_S16LSB;
    want.channels = 2;
    want.samples  = 1024;            // ~21 ms at 48 kHz
    want.callback = nullptr;         // we use SDL_QueueAudio

    // Pass 0 for allowed_changes (NOT SDL_AUDIO_ALLOW_FREQUENCY_CHANGE):
    // Switch's audren backend runs at 48 kHz; disallowing frequency change
    // lets SDL2 automatically install its internal resampler so cores that
    // output non-48 kHz rates (sameboy, snes9x 32040 Hz, gambatte, etc.)
    // play at the right pitch/speed instead of raw-dumping into 48 kHz.
    m_dev = SDL_OpenAudioDevice(nullptr, 0, &want, &have, 0);
    if (!m_dev) {
        foyer::log::write("[audio_sdl] SDL_OpenAudioDevice(%u Hz) failed: %s\n",
            sample_rate, SDL_GetError());
        return false;
    }
    m_rate = sample_rate;
    SDL_PauseAudioDevice(m_dev, 0);          // start playback
    Frontend::instance().set_audio_sink(&AudioSinkSdl::on_frame);
    foyer::log::write("[audio_sdl] init ok (core=%u Hz, hw=%d Hz)\n",
        m_rate, have.freq);
    return true;
}

bool AudioSinkSdl::reconfigure(unsigned sample_rate) {
    if (sample_rate == 0) return false;
    if (m_dev && m_rate == sample_rate) return true;
    shutdown();
    return init(sample_rate);
}

void AudioSinkSdl::shutdown() {
    if (m_dev) {
        SDL_CloseAudioDevice(m_dev);
        m_dev = 0;
    }
    m_rate = 0;
}

void AudioSinkSdl::on_frame(const Frontend::AudioFrame& f) {
    instance().queue(f);
}

void AudioSinkSdl::queue(const Frontend::AudioFrame& f) {
    if (!m_dev || !f.samples || f.frames == 0) return;
    // Skip when the queue is more than ~100 ms behind — avoids
    // unbounded growth if the renderer falls behind the core's
    // wall-clock cadence.
    const std::size_t queued = SDL_GetQueuedAudioSize(m_dev);
    if (queued > (m_rate * 4 / 10)) {
        return;
    }
    SDL_QueueAudio(m_dev, f.samples,
        (std::uint32_t)(f.frames * 2 * sizeof(std::int16_t)));
}

}  // namespace foyer::libretro
