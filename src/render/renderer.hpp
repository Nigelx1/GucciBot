#ifndef SL_RENDERER_HPP
#define SL_RENDERER_HPP

#include <functional>
#include "ffmpeg.hpp"
#include "texture.hpp"
#include "dsp.hpp"
#include "intro.hpp"

#include <Geode/Geode.hpp>
#include <deque>
#include <condition_variable>
#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

namespace gucci {

    struct SLRendererSettings {
        int m_width = 1920;
        int m_height = 1080;
        uint32_t m_bitrate = 30'000'000;
        std::string m_codec = "libx264";
        // Codec was left blank, so m_codec is the pick for the graphics card,
        // and start() may fall back to libx264 when it won't open.
        bool m_codecAuto = false;
        AVPixelFormat m_pixFmt = AV_PIX_FMT_YUV420P;

        int m_fps = 60;

        float m_afterEndTime = 3.0f;
        // Render fade, ported from Silicate 2026-09-22. Fades the picture in at
        // the start and out at the end, and attenuates the audio with it.
        double m_fadeInTime = 1.5;
        double m_fadeOutTime = 1.5;

        std::string m_outputPath = "output";
        std::string m_extension = "mp4";
        std::string m_audioCodec = "aac";

        std::string m_renderArgs = "";

        double m_musicVolume = 1.0;

        // GD plays level sound through two different calls, so a render can
        // treat them separately:
        //
        //   m_sfxVolume         gameplay sound -- death, orbs, pads, portals,
        //                       checkpoints, level complete, UI. These go
        //                       through the plain playEffect overloads.
        //   m_triggerSfxVolume  the level's OWN sound, placed by its creator
        //                       with SFX triggers, which call
        //                       playEffectAdvanced with an effect id and SFX
        //                       group. On many modern levels this is part of
        //                       the song rather than decoration, so muting it
        //                       with the death sound loses real audio.
        double m_sfxVolume = 1.0;
        double m_triggerSfxVolume = 1.0;

        bool m_splitAudioTracks = false;

        // Silicate's autoExitLevel: leave the level when the render finishes.
        bool m_autoExitLevel = false;
        // Silicate's audio preview: hear the render while it records, through
        // a second FMOD system fed from the capture. Silicate defaults it on;
        // off here for now so the first render test after the -t/-u/-v
        // pipeline fixes has one less new thing in it.
        bool m_previewAudio = false;

        // Frame Window intro card (anticroom's, 2026-09-26). See intro.hpp.
        RenderIntroSettings m_intro;
    };

#define SL_AV_PTR(type) std::unique_ptr<type, void (*)(type*)>
// The pointers' own deleter does nothing (it can't reach the ff table the
// FFmpeg functions are loaded into); SLRenderer::releaseEncoder frees them by
// hand once a render has ended.
#define SL_AV_LEAK(type) [](type*) {}

    struct SLAudioTrack {
        AVStream* stream = nullptr;
        SL_AV_PTR(AVCodecContext) codecCtx = { nullptr, SL_AV_LEAK(AVCodecContext) };
        const AVCodec* codec = nullptr;
        SL_AV_PTR(AVFrame) frame = { nullptr, SL_AV_LEAK(AVFrame) };
        SL_AV_PTR(AVPacket) pkt = { nullptr, SL_AV_LEAK(AVPacket) };
        SwrContext* swrCtx = nullptr;
        // Samples waiting for a whole encoder frame (interleaved floats, the
        // mixer's channel count). The mixer hands over 1024 samples at a time;
        // FLAC encodes 1152 per frame, Opus 960, MP3 1152.
        std::vector<float> pending;
        int frameSamples = 0;  // samples per encoder frame
        int64_t nextPts = -1;  // in samples; set by the first block
    };

    // Samples per block the audio recorders hand to writeAudio.
    constexpr int kAudioBlockSamples = 1024;

    class SLRenderer {
    public:
        // Only runs at shutdown. A render still going when the game closes
        // would leave the thread joinable, and destroying a joinable
        // std::thread calls std::terminate -- a crash on exit. Silicate does
        // the same. (Since 2026-12-22 that is only an encoder finishAtExit
        // stopped waiting for.)
        ~SLRenderer() {
            if (m_recordThread.joinable())
                m_recordThread.detach();
        }

        void queueStart() {
            m_shouldStart = true;
        }
        void startIfQueued() {
            if (m_shouldStart) {
                m_shouldStart = false;
                auto ret = start();
                if (ret.isErr()) {
                    // Said where it can be seen, not only in the log: a failed
                    // start used to look like a Start button that did nothing.
                    m_lastError = ret.unwrapErr();
                    geode::log::error("[GucciBot] Failed to start SLRenderer: {}", m_lastError);
                    geode::Notification::create("Render didn't start: " + m_lastError, geode::NotificationIcon::Error, 4.f)
                        ->show();
                } else {
                    m_lastError.clear();
                }
            }
        }
        // Why the last start failed (the Render page shows it); empty after one that started.
        std::string m_lastError;
        geode::Result<> start();
        geode::Result<> encode(uint8_t* data, size_t size);
        geode::Result<> write();
        geode::Result<> writeAudio(std::vector<float>& data, uint64_t pts, int trackIndex);
        geode::Result<> encodeAudioFrame(SLAudioTrack& track, float const* samples, int count);
        void flushPendingAudio(SLAudioTrack& track);
        geode::Result<> stop();
        // The end of the file: the encoder's last frames, the sound's, the
        // index. No OpenGL, window or FMOD in it (renderer.cpp).
        geode::Result<> finishFile();
        geode::Result<> closeFile();
        // The game is closing: finishes the video first (renderer.cpp).
        void finishAtExit();
        // Frees the encoder, the output file's context and the audio tracks
        // (renderer.cpp). Game thread, encode thread stopped.
        void releaseEncoder();

        // Every way a render ends names its reason here, in one log line per
        // render ("Render stopping: ..."): only the first call while it is
        // still running logs, so a reason given again later adds nothing.
        // `failed` logs it as an error. (The encode thread's own failures log
        // their reason in recordLoop.)
        void signalStop(std::string_view reason, bool failed = false) {
            if (m_recording) {
                if (failed)
                    geode::log::error("[GucciBot] Render stopping: {}", reason);
                else
                    geode::log::info("[GucciBot] Render stopping: {}", reason);
            }
            // GucciBot (2026-12-22): changed under the encode thread's lock.
            // Without it the change could land between that thread's look at
            // the flag and its going to sleep: the wake-up below came before
            // there was anyone to wake, no other followed, and the video was
            // never finished (2 of 226,080 stops in a copy of this code).
            {
                std::lock_guard<std::mutex> lock(m_recordMutex);
                m_recording = false;
            }
            // Wake the encode thread so it sees the flag and drains, rather
            // than sitting on the condition variable until the next frame it
            // will never get.
            m_recordCv.notify_all();
        }

        // Drains everything still in flight, then stops. Only safe from the
        // game/GL thread -- tryHarvest makes GL calls. Use this wherever the
        // caller is on that thread so the tail of the video is not dropped.
        void flushAndStop(std::string_view reason) {
            this->flushPending();
            this->signalStop(reason);
        }

        // Async encode handoff, ported from Silicate 2026-09-22. The GL thread
        // issues readbacks and harvests whichever have landed; the encode
        // thread waits on the queue. Previously the GL thread mapped the PBO
        // synchronously and the encode thread spun on a bool.
        struct QueuedFrame {
            uint8_t* m_data = nullptr;
            int64_t m_pts = 0;
        };

        bool tryBeginFrame();
        void enqueueFrame(uint8_t* data, int64_t pts);
        void harvestCompleted();
        void takeHarvested(SLRenderTexture::Harvest got, uint8_t* data);
        void flushPending();

        std::deque<QueuedFrame> m_frameQueue;
        std::deque<int64_t> m_ptsQueue;
        std::mutex m_recordMutex;
        std::condition_variable m_recordCv;
        std::atomic<int64_t> m_encoded{0};
        // Frames in the video file so far. Behind m_encoded while the encoder
        // holds frames back (libx264 looks up to 60 ahead).
        std::atomic<int64_t> m_inFile{0};
        // Closing the game took too long (finishAtExit): leave the frames that
        // aren't in the file yet and write its index now.
        std::atomic<bool> m_cutShort{false};
        // Readbacks lost this render (game thread only); see takeHarvested.
        int64_t m_lostFrames = 0;
        int64_t m_bufferPts = 0;

        void recordLoop();

        // Teardown runs on the game thread, not the encode thread. The encode
        // thread only drains its queue and raises m_readyToKill; drawScene
        // calls finishStop() every frame, which joins the thread and runs
        // stop() here, where the GL context, the window and FMOD belong.
        // Ported from Silicate 2026-09-27. Before, stop() ran on the encode
        // thread: its GL deletes had no context (so every render leaked its
        // readback buffers and textures) and the window was resized back from
        // the wrong thread.
        // It lets one more frame be drawn before it does; start() doesn't wait
        // for that (now).
        void finishStop(bool now = false);
        std::thread m_recordThread;
        std::atomic<bool> m_readyToKill = false;
        bool m_finishingDrawn = false;
        // GucciBot (2026-12-22): who ends a render that has started, meaning
        // who joins its encode thread and writes the end of its file: stop()
        // (Stop) or a closing game's finishAtExit (Exit), whichever takes it
        // from Open first. On a Mac those two can be on different threads.
        // None: every video is finished.
        enum class End { None, Open, Stop, Exit };
        std::atomic<End> m_end{End::None};
        // The thread the game draws on, kept by finishStop().
        std::atomic<std::thread::id> m_gameThread{};
        // finishAtExit, on another thread, asks that one to stop the render.
        std::atomic<bool> m_closing{false};

        void capture();
        void update(PlayLayer* pl);

        // Plays one frame of the intro card, if there is one left to play.
        // True means the frame was the intro's: drawScene must not advance the
        // game this frame.
        bool tickIntro(PlayLayer* pl);
        // The level's starting frame (frame 0, before the game has taken a
        // step), once a render, right after the intro card if there is one.
        // levelStartDue decides, on the first frame of the level part: true
        // means drawScene captures it now (captureLevelStart) and doesn't
        // advance the game this frame. False on every later frame, and for a
        // render begun mid-level, which gets no extra frame.
        bool levelStartDue(PlayLayer* pl);
        void captureLevelStart();
        bool introEnabled() const;
        // This render has played (or is playing) an intro card: fixed when the
        // intro starts, so changing the settings mid-render doesn't change it.
        bool introInThisRender() const {
            return m_introStarted && m_introTotal > 0;
        }

        void displayPreview() {
            m_texture.displayPreview();
        }

        SLRendererSettings m_settings;

        static SLRenderer* get() {
            static SLRenderer instance;
            return &instance;
        }

        float getDt() const {
            return 1.f / m_settings.m_fps;
        }
        bool isRecording() const {
            return m_recording;
        }
        // Between the stop and the finished file: the encode thread still has
        // the last frames to write, or stop() hasn't run yet. Another render
        // can't start before it's over.
        bool finishing() const {
            return !m_recording && m_end != End::None;
        }

        // The level a render runs on, compared by address only (never read
        // through): drawScene stops a render whose level has gone. Set by
        // start().
        PlayLayer* m_layer = nullptr;
        // Which level that is, as a count PlayLayer::init raises
        // (m_levelGen): a new level allocated where the old one was has the
        // same address, so the address alone could carry a render on into it.
        uint64_t m_levelGen = 0;
        uint64_t m_layerGen = 0;
        // A level whose quit has begun (the PlayLayer::onQuit hook sets it,
        // PlayLayer::init clears it): GD keeps it as PlayLayer::get() through
        // the quit's fade, and no render may start on it, since nothing would
        // stop that render (the quit's own stop has already run).
        PlayLayer* m_quittingLayer = nullptr;

        // Moved off the legacy TTR renderer in 2.0. The render-complete popup
        // and the render HUD were both reading that renderer's fields, and it
        // has been unreachable since SLRenderer took over -- so neither ever
        // appeared. They read these now.
        struct LastRender {
            bool pending = false;
            bool success = false;
            std::string path;
            unsigned width = 0, height = 0, fps = 0;
            double duration = 0.0;
            uintmax_t fileSize = 0;
        } m_lastRender;

        void setChannels(int c) {
            m_channels = c;
        }
        int channels() const {
            return m_channels;
        }
        // Frames the encode thread has written to the video so far.
        int renderedFrames() const {
            return (int)m_encoded.load(std::memory_order_acquire);
        }
        void publishRenderResult(bool success);
        float getTime() const {
            return m_time;
        }
        inline bool isFFmpegLoaded() const {
            return m_ffmpegLoaded;
        }

        void loadFFmpeg() {
            if (ff) {
                free(ff);
            }
            ff = (ff_t*)malloc(sizeof(ff_t));
            if (!ff)
                return;
            m_ffmpegLoaded = loadFFmpegFunctions(ff);
        }

        void loadSettingsFromGeode();

        // View lifecycle, ported from Silicate 2026-09-22. A render usually
        // runs at a resolution the window is not, and GucciBot had nothing
        // holding that: no CCEGLView hook, so any resize event during a render
        // -- the OS, a DPI change, alt-tab, the user dragging the frame -- went
        // straight through and fought the render size.
        //
        // acquireView takes the view for the whole render and remembers what
        // the window was, including the framebuffer-to-view scale, so restore
        // puts back the real thing rather than a guess. The handle* calls are
        // what the CCEGLView hook routes resize events into while a render owns
        // the view.
        void acquireView();
        void restoreView();
        void withOriginalView(std::function<void()> const& callback);
        void updateWindowFramebufferSize(cocos2d::CCSize size);
        bool handleFrameSizeChange(float width, float height);
        bool handleFramebufferSizeChange(int width, int height);
        bool handleWindowSizeChange();

        bool m_viewResized = false;
        cocos2d::CCSize m_windowSize{};
        cocos2d::CCSize m_windowFramebufferSize{};
        cocos2d::CCSize m_viewToFramebufferScale{1.f, 1.f};

        bool m_shouldStart = false;
        bool m_collectAudio = true;
        // Set by stop() when m_autoExitLevel is on; drawScene leaves the level.
        bool m_shouldQuit = false;
        // "Render the next level I open": Start Render pressed outside a level
        // arms this, and the next level's setupHasCompleted starts the render
        // -- where Silicate starts a queued one, once the level has finished
        // loading. (m_shouldStart is the in-level path: drawScene starts it on
        // the next frame, outside ImGui's draw.)
        bool m_startOnNextLevel = false;


        bool m_autoVideoName = true;
        std::string m_videoNameTemplate = "%name%_%rand%";

        // 1.0 = fully visible. Recomputed every rendered frame; read by the
        // colorspace shaders through u_fade and by the audio recorder, so it
        // lives with the other public render state rather than the privates.
        float m_fadeThreshold = 1.0f;
        double m_time = 0;
        SLRenderTexture m_texture;
        ff_t* ff = 0;

    private:
        SL_AV_PTR(AVCodecContext) m_videoCodecCtx = { nullptr, SL_AV_LEAK(AVCodecContext) };
        AVFormatContext* m_formatCtx = nullptr;
        AVStream* m_videoStream = nullptr;

        const AVCodec* m_videoCodec = nullptr;

        SL_AV_PTR(AVFrame) m_frame = { nullptr, SL_AV_LEAK(AVFrame) };
        SL_AV_PTR(AVPacket) m_pkt = { nullptr, SL_AV_LEAK(AVPacket) };

        std::vector<SLAudioTrack> m_audioTracks;

        float m_visualFps = 60.0f;
        // Read and written by the game thread and the encode thread both.
        std::atomic<bool> m_recording = false;

        int m_updateIndex = 0;
        float m_endTime = 0;
        // With 0 seconds after the end, the level-complete frame has been
        // captured: the next update stops the render (update()).
        bool m_completionCaptured = false;
        // A playing macro's inputs left at the level end hold the end for at
        // most kMacroTailWait seconds of level time (update()).
        static constexpr double kMacroTailWait = 1.0;
        double m_macroTailTime = 0.0;
        bool m_macroTailDone = false;

        int m_sampleRate = 44100;
        int m_channels = 2;

        bool m_introStarted = false;
        bool m_introFinished = false;
        int m_introIndex = 0;
        int m_introTotal = 0;
        void writeIntroSilence(double seconds);

        // levelStartDue has made its once-a-render decision.
        bool m_levelStartDecided = false;
        // 1 when this render captured the level's starting frame, else 0. The
        // level's clock (m_time) and the video's length count it.
        int m_levelStartFrames = 0;
        void writeLevelStartSilence();

        uint8_t* m_buffer = nullptr;
        size_t m_bufferSize = 0;

        int m_alignedWidth = 0;
        int m_alignedHeight = 0;

        bool m_ffmpegLoaded = false;

        std::mutex m_lock;

        // Serialises every write into the output file. Video packets are
        // written from the encode thread and audio packets from the game
        // thread (the FMOD pump), and libavformat's muxer is not thread-safe.
        // Under the old synchronous pipeline the game sat frozen while a frame
        // encoded, so the two never overlapped; since the async port they do.
        // Silicate's async renderer locks the same way (m_muxMutex); the port
        // brought the async half over without it.
        std::mutex m_muxMutex;

        friend class AudioRecorder;
    };

} // namespace gucci

#endif
