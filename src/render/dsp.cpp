#include <cstdio>
#include "dsp.hpp"

#include "renderer.hpp"
#include "core/GucciBot.hpp"

#include <Geode/modify/GameManager.hpp>

#include <algorithm>
#include <cstring>
#include <utility>

namespace gucci {

    void AudioRecorder::syncMixFormat() {
        int const mixed = m_mixedChannels.load(std::memory_order_relaxed);
        if (mixed <= 0 || mixed == m_channels)
            return;

        geode::log::warn(
            "[GucciBot] FMOD is mixing {} channels but the software format said {} "
            "-- the format is read before the output switches to NRT. Using {}{}.",
            mixed, m_channels, mixed, this == AudioRecorder::get() ? "" : " for this track");

        m_channels = mixed;
        // Only the combined (master) recorder sets the video's channel count.
        // The music, SFX and frame-window groups can mix a different count
        // than the master (one mono, one stereo); when each one set the shared
        // count, it flipped back and forth during a render with Separate audio
        // tracks on and garbled the tracks. They keep their own count here,
        // and drainRecorderIntoTrack (audio_hook.cpp) converts them to the
        // video's.
        if (this == AudioRecorder::get())
            SLRenderer::get()->setChannels(mixed);
    }

    // Only the master recorder silences what it hears (a render isn't played
    // aloud). The music, SFX and frame-window recorders sit on groups that
    // feed the master, so they pass their sound on: silenced there, it never
    // reached the master, and with Separate audio tracks on, the combined
    // track lost the music, the sound effects and the cues.
    static FMOD_RESULT captureInto(AudioRecorder* recorder,
                                   float* inBuffer,
                                   float* outBuffer,
                                   unsigned int length,
                                   int inChannels) {
        size_t const n = static_cast<size_t>(length) * inChannels;
        bool const master = recorder == AudioRecorder::get();
        if (!recorder->m_shouldUpdateFmod) {
            if (!master)
                std::memcpy(outBuffer, inBuffer, n * sizeof(float));
            return FMOD_OK;
        }

        recorder->m_lastCollectedLength = length;
        recorder->m_mixedChannels.store(inChannels, std::memory_order_relaxed);
        recorder->haltWithData(inBuffer, length * inChannels);
        if (recorder->m_monSystem)
            recorder->m_monRing.push(inBuffer, length * inChannels);

        if (master)
            std::memset(outBuffer, 0, n * sizeof(float));
        else
            std::memcpy(outBuffer, inBuffer, n * sizeof(float));

        return FMOD_OK;
    }

    FMOD_RESULT F_CALLBACK AudioRecorder::writeCallbackMain(FMOD_DSP_STATE*,
                                                            float* inBuffer,
                                                            float* outBuffer,
                                                            unsigned int length,
                                                            int inChannels,
                                                            int*) {
        return captureInto(AudioRecorder::get(), inBuffer, outBuffer, length, inChannels);
    }
    FMOD_RESULT F_CALLBACK AudioRecorder::writeCallbackMusic(FMOD_DSP_STATE*,
                                                             float* inBuffer,
                                                             float* outBuffer,
                                                             unsigned int length,
                                                             int inChannels,
                                                             int*) {
        return captureInto(AudioRecorder::getMusic(), inBuffer, outBuffer, length, inChannels);
    }
    FMOD_RESULT F_CALLBACK AudioRecorder::writeCallbackSfx(FMOD_DSP_STATE*,
                                                           float* inBuffer,
                                                           float* outBuffer,
                                                           unsigned int length,
                                                           int inChannels,
                                                           int*) {
        return captureInto(AudioRecorder::getSfx(), inBuffer, outBuffer, length, inChannels);
    }
    FMOD_RESULT F_CALLBACK AudioRecorder::writeCallbackFrameWindow(FMOD_DSP_STATE*,
                                                                   float* inBuffer,
                                                                   float* outBuffer,
                                                                   unsigned int length,
                                                                   int inChannels,
                                                                   int*) {
        return captureInto(
            AudioRecorder::getFrameWindow(), inBuffer, outBuffer, length, inChannels);
    }

    void AudioRecorder::haltWithData(float* data, unsigned int length) {
        m_buffer.insert(m_buffer.end(), data, data + length);

        for (size_t i = m_buffer.size() - length; i < m_buffer.size(); i++) {
            // Attenuated by the same curve the picture fades on, so a render
            // does not cut to silence while the image is still fading.
            m_buffer[i] = std::clamp(m_buffer[i], -1.0f, 1.0f) *
                          SLRenderer::get()->m_fadeThreshold;
        }
    }

    FMOD_RESULT F_CALLBACK AudioRecorder::monitorReadCallback(FMOD_SOUND*,
                                                              void* data,
                                                              unsigned int datalen) {
        auto* recorder = AudioRecorder::get();
        auto* out = static_cast<float*>(data);
        unsigned int const n = datalen / sizeof(float);
        size_t const got = recorder->m_monRing.pop(out, n);

        // Same fade the video and the recorded audio use.
        float const gain = recorder->m_monVolume.load(std::memory_order_relaxed) *
                           SLRenderer::get()->m_fadeThreshold;
        for (size_t i = 0; i < got; ++i)
            out[i] *= gain;
        if (got < n)
            std::memset(out + got, 0, (n - got) * sizeof(float));
        return FMOD_OK;
    }

    void AudioRecorder::startMonitor() {
        if (m_monSystem)
            return;
        if (m_sampleRate <= 0 || m_channels <= 0)
            return;

        if (FMOD::System_Create(&m_monSystem) != FMOD_OK || !m_monSystem) {
            m_monSystem = nullptr;
            geode::log::warn("[GucciBot] audio preview: could not create an FMOD system");
            return;
        }
        m_monSystem->setSoftwareFormat(m_sampleRate, FMOD_SPEAKERMODE_DEFAULT, 0);
        if (m_monSystem->init(32, FMOD_INIT_NORMAL, nullptr) != FMOD_OK) {
            m_monSystem->release();
            m_monSystem = nullptr;
            geode::log::warn("[GucciBot] audio preview: could not start FMOD");
            return;
        }

        // Half a second of audio, at most, between the render and the speakers.
        m_monRing.init(static_cast<size_t>(m_sampleRate) * m_channels / 2);

        FMOD_CREATESOUNDEXINFO ex = {};
        ex.cbsize = sizeof(FMOD_CREATESOUNDEXINFO);
        ex.numchannels = m_channels;
        ex.defaultfrequency = m_sampleRate;
        ex.format = FMOD_SOUND_FORMAT_PCMFLOAT;
        ex.decodebuffersize = 1024;
        ex.length = static_cast<unsigned int>(m_sampleRate) * m_channels * sizeof(float);
        ex.pcmreadcallback = &AudioRecorder::monitorReadCallback;

        if (m_monSystem->createSound(
                nullptr, FMOD_OPENUSER | FMOD_CREATESTREAM | FMOD_LOOP_NORMAL, &ex, &m_monSound) !=
            FMOD_OK) {
            geode::log::warn("[GucciBot] audio preview: could not create the stream");
            this->stopMonitor();
            return;
        }
        m_monSystem->playSound(m_monSound, nullptr, false, &m_monChannel);
        geode::log::info("[GucciBot] audio preview running at {}Hz x{}", m_sampleRate, m_channels);
    }

    void AudioRecorder::stopMonitor() {
        if (m_monChannel) {
            m_monChannel->stop();
            m_monChannel = nullptr;
        }
        if (m_monSound) {
            m_monSound->release();
            m_monSound = nullptr;
        }
        if (m_monSystem) {
            m_monSystem->close();
            m_monSystem->release();
            m_monSystem = nullptr;
        }
        m_monRing.clear();
    }

    void AudioRecorder::init(FMOD::ChannelGroup* group) {
        FMOD_DSP_DESCRIPTION desc = {};
        if (this == getMusic()) {
            std::snprintf(desc.name, sizeof(desc.name), "%s", "guccibot dsp (music)");
            desc.read = AudioRecorder::writeCallbackMusic;
        } else if (this == getSfx()) {
            std::snprintf(desc.name, sizeof(desc.name), "%s", "guccibot dsp (sfx)");
            desc.read = AudioRecorder::writeCallbackSfx;
        } else if (this == getFrameWindow()) {
            std::snprintf(desc.name, sizeof(desc.name), "%s", "guccibot dsp (fw)");
            desc.read = AudioRecorder::writeCallbackFrameWindow;
        } else {
            std::snprintf(desc.name, sizeof(desc.name), "%s", "guccibot dsp");
            desc.read = AudioRecorder::writeCallbackMain;
        }
        desc.version = 0x00020000;
        desc.numinputbuffers = 1;
        desc.numoutputbuffers = 1;
        desc.numparameters = 0;

        auto engine = FMODAudioEngine::get();
        FMOD::System* system = engine->m_system;

        if (group) {
            m_master = group;
        } else {
            system->getMasterChannelGroup(&m_master);
        }
        system->createDSP(&desc, &m_dsp);
        system->setDSPBufferSize(1024, 2);

        m_time = 0.0;
        m_fmodTime = 0.0;
        m_index = 0;
        m_buffer.clear();
    }

    void AudioRecorder::attach() {
        int numDsps;
        m_master->getNumDSPs(&numDsps);
        m_master->addDSP(numDsps, m_dsp);
        m_dsp->setMeteringEnabled(true, false);
        m_master->setPaused(false);

        auto engine = FMODAudioEngine::get();
        engine->m_system->getSoftwareFormat(&m_sampleRate, nullptr, &m_channels);

        m_attached = true;
    }

    void AudioRecorder::detach() {
        if (!m_attached)
            return;

        m_master->removeDSP(m_dsp);
        m_master->setPaused(false);

        m_attached = false;
    }

    void AudioRecorder::uninit() {
        if (m_dsp) {
            m_dsp->release();
            m_dsp = nullptr;
        }
    }

    namespace AudioEngineRenderState {
        static float s_previousMusicVolume = 0.0f;
        static float s_previousSFXVolume = 0.0f;
        static bool s_active = false;

        void enter(double musicVolume, double sfxVolume) {
            auto engine = FMODAudioEngine::get();
            s_previousMusicVolume = engine->getBackgroundMusicVolume();
            s_previousSFXVolume = GB_EFFECTS_VOLUME(engine);
            // Left at full. The two SFX categories are scaled where they are
            // played instead (audio_hook.cpp), because this one knob is global
            // -- setting it to the gameplay volume would silence the level's
            // own SFX-trigger audio along with the death sound, which is the
            // whole distinction. sfxVolume is still passed in and still means
            // gameplay sound; it is just applied per call now.
            (void)sfxVolume;
            engine->setEffectsVolume(1.f);
            engine->setBackgroundMusicVolume((float)musicVolume);
            engine->m_system->setOutput(FMOD_OUTPUTTYPE_NOSOUND_NRT);
            s_active = true;
        }

        void exit() {
            if (!s_active)
                return;
            auto engine = FMODAudioEngine::get();
            engine->setEffectsVolume(s_previousSFXVolume);
            engine->setBackgroundMusicVolume(s_previousMusicVolume);
            engine->m_system->setOutput(FMOD_OUTPUTTYPE_AUTODETECT);
            s_active = false;
        }

        void pump(float dt, bool split) {
            auto engine = FMODAudioEngine::get();
            AudioRecorder::get()->m_pumpThread = std::this_thread::get_id();
            AudioRecorder::get()->m_shouldUpdateFmod = true;
            if (split) {
                AudioRecorder::getMusic()->m_shouldUpdateFmod = true;
                AudioRecorder::getSfx()->m_shouldUpdateFmod = true;
                AudioRecorder::getFrameWindow()->m_shouldUpdateFmod = true;
            }
            engine->update(dt);
            if (auto* mon = AudioRecorder::get()->m_monSystem)
                mon->update();
            AudioRecorder::get()->m_shouldUpdateFmod = false;
            AudioRecorder::getMusic()->m_shouldUpdateFmod = false;
            AudioRecorder::getSfx()->m_shouldUpdateFmod = false;
            AudioRecorder::getFrameWindow()->m_shouldUpdateFmod = false;
        }
    } // namespace AudioEngineRenderState

} // namespace gucci

// GucciBot (2026-12-22): the player's two volumes in a save GD makes while a
// render has the sound. It takes them from its sound engine, where the
// render's are then, and it saves before anyone hears that the game is
// closing. So closing GD during a render left the music and effects sliders at
// 100% at the next launch. Only the two numbers: what's heard doesn't change.
// The same for the mute of Calculate and of the Classic search (holdMute):
// closing GD while one ran left both sliders at 0 (2026-12-24).
class $modify(GBRenderVolumesSave, GameManager) {
    void encodeDataTo(DS_Dictionary* dict) {
        namespace render = gucci::AudioEngineRenderState;
        auto* gb = gucci::GucciEngine::get();
        auto* engine = FMODAudioEngine::get();
        if (!engine || (!render::s_active && gb->fwMuteHolds <= 0))
            return GameManager::encodeDataTo(dict);
        float const music = std::exchange(
            engine->m_musicVolume, render::s_active ? render::s_previousMusicVolume : gb->fwSavedMusicVolume);
        float const effects = std::exchange(
            engine->m_sfxVolume, render::s_active ? render::s_previousSFXVolume : gb->fwSavedEffectsVolume);
        GameManager::encodeDataTo(dict);
        engine->m_musicVolume = music;
        engine->m_sfxVolume = effects;
    }
};
