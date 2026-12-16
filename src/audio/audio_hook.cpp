#include <Geode/Geode.hpp>
#include <Geode/binding/FMODAudioEngine.hpp>
#include <Geode/modify/FMODAudioEngine.hpp>

#include "core/standdown.hpp"
#include "render/dsp.hpp"
#include "render/renderer.hpp"

#include <algorithm>
#include <string>
#include <thread>

using namespace geode::prelude;

namespace gucci {

    static bool shouldUpdateAudio() {
        auto audio = AudioRecorder::get();
        if (!audio->m_attached)
            return true;
        if (!audio->m_shouldUpdateFmod)
            return false;
        return true;
    }

    // Splits the level's own SFX-trigger audio from GD's gameplay sound while
    // rendering, so a showcase can keep the sound a creator built into the
    // level and drop the death/orb/pad noise the macro makes.
    //
    // The split is by call path, which is how GD itself separates them:
    // gameplay sound goes through the plain playEffect overloads, while an SFX
    // trigger calls playEffectAdvanced -- it is the only one carrying an
    // effect id, channel and SFX group, which is exactly what a trigger
    // configures. No filename matching, which would break the moment a creator
    // used a built-in sound in a trigger.
    //
    // Only active while rendering. Outside a render both return true and the
    // game sounds exactly as it always does.
    static bool renderAudioActive() {
        auto* r = SLRenderer::get();
        return r && r->isRecording();
    }

    static float gameplaySfxScale() {
        if (!renderAudioActive())
            return 1.f;
        return (float)SLRenderer::get()->m_settings.m_sfxVolume;
    }

    static float triggerSfxScale() {
        if (!renderAudioActive())
            return 1.f;
        return (float)SLRenderer::get()->m_settings.m_triggerSfxVolume;
    }

    // GD's playEffect overloads hand the sound on to playEffectAdvanced (the
    // death sound, explode_11.ogg, goes playEffect -> playEffectAdvanced), so
    // the hook below sees a gameplay sound twice (seen in a render's log,
    // 2026-11-15). Before these counters the second hook scaled it again by
    // the TRIGGER volume: a render with sound effects at 100% and trigger
    // sounds at 0% had no death sound, and 50%/50% would play it at 25%.
    // A gameplay sound is scaled once, by the first overload that carries a
    // volume. Game thread only, like every FMODAudioEngine call.
    static int s_inGameplayEffect = 0;  // inside a gameplay playEffect
    static int s_gameplayScaled = 0;    // ... one that applied the SFX volume
    // A sound that isn't loaded yet is queued (queuePlayEffect, from inside
    // playEffectAdvanced) with the volume it was given -- already scaled --
    // and played once it has loaded by a second playEffectAdvanced call from
    // GD's queue. Scaling that one again played the first use of every SFX
    // trigger's sound at the trigger volume squared (measured: 0.25 instead
    // of 0.5 at 50%, its later uses 0.50).
    static int s_inQueuedReplay = 0;

    struct GameplayEffectScope {
        bool scaled;
        explicit GameplayEffectScope(bool scaledHere) : scaled(scaledHere) {
            ++s_inGameplayEffect;
            if (scaled)
                ++s_gameplayScaled;
        }
        ~GameplayEffectScope() {
            --s_inGameplayEffect;
            if (scaled)
                --s_gameplayScaled;
        }
    };

    struct GB7AudioEngine : Modify<GB7AudioEngine, FMODAudioEngine> {
        // Gameplay sound. The one-argument overload carries no volume to
        // scale, so at zero the call is dropped rather than played silently.
        int playEffect(gd::string path) {
            if (gameplaySfxScale() <= 0.f)
                return 0;
            GameplayEffectScope scope(false);
            return FMODAudioEngine::playEffect(path);
        }

        int playEffect(gd::string path, float speed, float unknown, float volume) {
            float const scale = gameplaySfxScale();
            if (scale <= 0.f)
                return 0;
            bool const scaleHere = s_gameplayScaled == 0;
            GameplayEffectScope scope(scaleHere);
            return FMODAudioEngine::playEffect(path, speed, unknown,
                                               scaleHere ? volume * scale : volume);
        }

        // SFX triggers -- and, called from inside the playEffect overloads
        // above, gameplay sound on its way through (see s_inGameplayEffect).
        int playEffectAdvanced(gd::string path, float speed, float unknown, float volume,
                               float pitch, bool fastFourierTransform, bool reverb,
                               int startMillis, int endMillis, int fadeIn, int fadeOut,
                               bool loopEnabled, int effectID, bool override, bool noPreload,
                               int channelID, int uniqueID, float minInterval, int sfxGroup) {
            float scale = triggerSfxScale();
            if (s_inQueuedReplay > 0)
                scale = 1.f;
            else if (s_inGameplayEffect > 0)
                scale = s_gameplayScaled > 0 ? 1.f : gameplaySfxScale();
            if (scale <= 0.f)
                return 0;
            return FMODAudioEngine::playEffectAdvanced(
                path, speed, unknown, volume * scale, pitch, fastFourierTransform, reverb,
                startMillis, endMillis, fadeIn, fadeOut, loopEnabled, effectID, override,
                noPreload, channelID, uniqueID, minInterval, sfxGroup);
        }

        // GD's queue playing sounds that have finished loading (see
        // s_inQueuedReplay). Both entry points, as either may be the one
        // that plays them.
        void updateQueuedEffects() {
            ++s_inQueuedReplay;
            FMODAudioEngine::updateQueuedEffects();
            --s_inQueuedReplay;
        }
        void queuedEffectFinishedLoading(gd::string path) {
            ++s_inQueuedReplay;
            FMODAudioEngine::queuedEffectFinishedLoading(path);
            --s_inQueuedReplay;
        }

        void update(float dt) {
            if (!shouldUpdateAudio())
                return;
            AudioRecorder::get()->m_fmodTime += dt;
            FMODAudioEngine::update(dt);
        }
    };

    static FMOD_RESULT (*fmodSystemUpdateOrig)(FMOD::System*) = nullptr;

    static bool drainRecorderIntoTrack(SLRenderer* renderer, AudioRecorder* audio, int trackIndex) {
        audio->syncMixFormat();

        const unsigned int frameSize = 1024;
        const int inCh = audio->m_channels;
        const int outCh = renderer->channels();
        const size_t totalFrameSize = frameSize * static_cast<size_t>(inCh);
        // A track whose group mixes a different channel count than the video's
        // (set by the combined recorder alone, see syncMixFormat) is converted
        // block by block: more channels than it has repeat its own (mono to
        // stereo: the same sample on both sides), fewer are averages of the
        // channels that fold onto them (stereo to mono: (L + R) / 2).
        std::vector<float> remixed;

        while (inCh > 0 && audio->m_buffer.size() >= totalFrameSize) {
            uint64_t pts = static_cast<uint64_t>(audio->m_index) * frameSize;

            std::vector<float>* block = &audio->m_buffer;
            if (outCh > 0 && outCh != inCh) {
                remixed.assign(static_cast<size_t>(frameSize) * outCh, 0.f);
                for (unsigned int f = 0; f < frameSize; f++) {
                    float const* in = audio->m_buffer.data() + static_cast<size_t>(f) * inCh;
                    float* out = remixed.data() + static_cast<size_t>(f) * outCh;
                    if (outCh > inCh) {
                        for (int c = 0; c < outCh; c++)
                            out[c] = in[c % inCh];
                    } else {
                        for (int c = 0; c < outCh; c++) {
                            float sum = 0.f;
                            int n = 0;
                            for (int i = c; i < inCh; i += outCh) {
                                sum += in[i];
                                n++;
                            }
                            out[c] = n > 0 ? sum / static_cast<float>(n) : 0.f;
                        }
                    }
                }
                block = &remixed;
            }

            auto result = renderer->writeAudio(*block, pts, trackIndex);
            if (result.isErr()) {
                renderer->signalStop(
                    fmt::format("writing the audio failed (track {}): {}", trackIndex, result.unwrapErr()),
                    true);
                return false;
            }

            audio->m_buffer.erase(audio->m_buffer.begin(),
                                  audio->m_buffer.begin() + totalFrameSize);
            audio->m_time =
                static_cast<double>(audio->m_index++) *
                (static_cast<double>(frameSize) / static_cast<double>(audio->m_sampleRate));
        }
        return true;
    }

    // This hook sees every FMOD system in the game, not only GD's: our own
    // audio preview's (dsp.cpp), and any other mod's, from whatever thread that
    // mod updates it on. Until 2026-12-16 a render treated them all as GD's, so
    // a mod updating its own system on its own thread (Voice Control does) ran
    // the capture and the audio encoder below while the game thread was using
    // them: every render crashed in avcodec (Evilcheese44.78's crash log,
    // 11-26). Now another system is only ever passed through, and only the
    // render's own pump clocks and captures GD's.
    static FMOD_RESULT fmodSystemUpdateHook(FMOD::System* self) {
        auto passOn = [self] { return fmodSystemUpdateOrig ? fmodSystemUpdateOrig(self) : FMOD_OK; };

        auto audio = AudioRecorder::get();
        // Asked first: with no render attached GD's engine may not exist yet,
        // and FMODAudioEngine::get() would create it here, on another thread.
        if (!audio->m_attached || self != FMODAudioEngine::get()->m_system)
            return passOn();
        if (!audio->m_shouldUpdateFmod || audio->m_pumpThread.load() != std::this_thread::get_id())
            return FMOD_OK;

        auto renderer = SLRenderer::get();
        bool split = renderer->m_settings.m_splitAudioTracks;

        unsigned int bufferLength;
        int bufferCount;
        self->getDSPBufferSize(&bufferLength, &bufferCount);

        const double requiredDt = std::max(audio->m_fmodTime - audio->m_time, 0.0);
        const int requiredSamples =
            static_cast<int>(requiredDt * static_cast<double>(audio->m_sampleRate));

        int processedSamples = 0;
        while (requiredSamples > processedSamples) {
            if (fmodSystemUpdateOrig)
                fmodSystemUpdateOrig(self);
            processedSamples += static_cast<int>(bufferLength);
        }

        // (A failed write has already stopped the render; FMOD itself is fine.)
        if (!drainRecorderIntoTrack(renderer, audio, 0) || !split)
            return FMOD_OK;
        if (!drainRecorderIntoTrack(renderer, AudioRecorder::getMusic(), 1))
            return FMOD_OK;
        if (!drainRecorderIntoTrack(renderer, AudioRecorder::getSfx(), 2))
            return FMOD_OK;
        drainRecorderIntoTrack(renderer, AudioRecorder::getFrameWindow(), 3);
        return FMOD_OK;
    }

    $execute {
        // Standing down for another bot: no address hooks (core/standdown.hpp).
        if (standDownBot())
            return;
        auto addr = reinterpret_cast<void*>(geode::addresser::getNonVirtual(&FMOD::System::update));
        fmodSystemUpdateOrig = reinterpret_cast<FMOD_RESULT (*)(FMOD::System*)>(addr);
        auto res = Mod::get()->hook(addr,
                                    &fmodSystemUpdateHook,
                                    "FMOD::System::update",
                                    tulip::hook::TulipConvention::Stdcall);
        if (res.isErr()) {
            geode::log::error("[GucciBot] Failed to hook FMOD::System::update: {}",
                              res.unwrapErr());
        }
    }

} // namespace gucci
