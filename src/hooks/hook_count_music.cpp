// GucciBot (2026-12-29): the song while Calculate counts. Every test goes back
// to a checkpoint, and after loading one GD starts the level's songs again from
// their places (processActivatedAudioTriggers) and waits until FMOD has them
// ready (setMusicTimeMS): 25 milliseconds a test, four fifths of a count on Base
// After Base, for a song the count keeps muted (FrameWindowAnalyzer::muteAudio).
// So a test leaves the song alone. finish() restarts the level after the run is
// over, and that puts the song back.

#include "core/GucciBot.hpp"
#include "analysis/ac/framewindow.hpp"
#include "hooks/count_music.hpp"

#include <Geode/Geode.hpp>
#include <Geode/modify/GJBaseGameLayer.hpp>

using namespace geode::prelude;

bool gucci::countmusic::s_leftAlone = true;

class $modify(GBCountMusicLayer, GJBaseGameLayer) {
    void processActivatedAudioTriggers(float time) {
        if (gucci::countmusic::s_leftAlone && ::Bot::get()->frameWindow().running())
            return;
        GJBaseGameLayer::processActivatedAudioTriggers(time);
    }
};
