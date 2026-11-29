#include "sound.hpp"
#include "core/geode_compat.hpp" // gucci::pathToString
#include "tools/band_path.hpp"

#include <filesystem>
#include <unordered_set>
#include <vector>

using namespace geode::prelude;

std::unordered_map<std::string, FMOD::Sound*> FrameWindowSound::s_cache;
FMOD::ChannelGroup* FrameWindowSound::s_group = nullptr;
bool FrameWindowSound::s_renderMode = false;

static std::unordered_map<std::string, std::vector<FMOD::Channel*>>
    s_activeChannels;

// GucciBot (2026-11-29): the files FMOD couldn't open as a sound, not tried
// again for every marker (s_cache keeps only the ones that opened). Emptied
// with the cache, which bringing in a band's file does (ui/band_files.cpp).
static std::unordered_set<std::string> s_failed;

// GucciBot (2026-11-29): each path a band's name made, and its file as the
// file system spells it (bandpath::onDisk), the key s_cache, s_failed and
// the voices go by. Windows and macOS look a name up in either case, so
// BIG_BRRR.MP3 and big_brrr.mp3 open one file, and keyed by the path each
// was decoded whole and kept on its own (found by an independent review:
// 256 bands could each name one of the mod's songs another way, up to 53 MB
// each once decoded). Only files that were there are kept here, so one
// brought in later is found then. Emptied with the cache.
static std::unordered_map<std::string, std::string> s_onDisk;

bool FrameWindowSound::ensureChannelGroup(FMOD::System* sys) {
    if (!sys) return false;
    if (s_group) return true;

    FMOD_RESULT res = sys->createChannelGroup("SilicateFrameWindow", &s_group);
    return res == FMOD_OK && s_group != nullptr;
}

void FrameWindowSound::play(std::string const& path, float volume) {
    if (path.empty()) return;
    // GucciBot (2026-11-29): never a network or device path, whatever
    // saved.json says: on Windows even checking that one exists connects to
    // that computer (tools/band_path.hpp says what that hands over). Checked
    // on the name itself, before any path is made from it.
    if (gucci::bandpath::networkOrDevice(path)) return;
    // GucciBot (2026-11-29): and only a sound by its name, an ogg, mp3 or wav
    // (bandpath::ofKind, as the band editor's picker takes), so FMOD is never
    // handed another kind of file, the mod's own DLLs or video included.
    if (!gucci::bandpath::ofKind(path, gucci::bandpath::Kind::Sound)) return;

    auto* engine = FMODAudioEngine::sharedEngine();
    if (!engine || !engine->m_system) return;

    // While rendering, the engine's effects volume is the render's SFX
    // setting, not the player's -- and it is commonly 0, which used to gate
    // these out before they ever played. Rendering therefore ignores it and
    // uses this sound's own volume alone.
    float const engineSfx = s_renderMode ? 1.f : engine->m_sfxVolume;
    if (engineSfx <= 0.f) return;

    FMOD::System* sys = engine->m_system;
    if (!ensureChannelGroup(sys)) return;

    s_group->setVolume(engineSfx * std::clamp(volume, 0.f, 1.f));

    // GucciBot: UTF-8 both ways, as the band image's file is read
    // (framewindow.cpp, bandImageFile). The name is typed in Calculate, so it
    // is UTF-8, and FMOD takes UTF-8 file names; std::string paths are the
    // ANSI code page on Windows.
    std::filesystem::path const given(std::u8string(path.begin(), path.end()));
    std::filesystem::path audioPath = given;
    if (!audioPath.is_absolute()) {
        std::error_code rc;
        audioPath = gucci::stdPath(Mod::get()->getConfigDir()) / given;
        if (!std::filesystem::exists(audioPath, rc))
            audioPath = gucci::stdPath(Mod::get()->getResourcesDir()) / given;
    }

    // GucciBot (2026-11-29): the file, as the file system spells it
    // (s_onDisk), found once per path: only a file of 1 byte to 32 MB
    // (bandpath::openable: its size is asked for, nothing is read).
    std::string const made = gucci::pathToString(audioPath);
    std::string key;
    if (auto it = s_onDisk.find(made); it != s_onDisk.end()) {
        key = it->second;
    } else {
        if (!gucci::bandpath::openable(audioPath)) return;
        key = gucci::pathToString(gucci::bandpath::onDisk(audioPath));
        s_onDisk.emplace(made, key);
    }

    FMOD::Sound* sound = nullptr;
    if (auto it = s_cache.find(key); it != s_cache.end()) {
        sound = it->second;
    } else {
        // GucciBot (2026-11-29): not a file FMOD couldn't open before, so a
        // file that isn't a sound is read once, not at every marker. Found
        // by an independent review.
        if (s_failed.contains(key)) return;

        FMOD_RESULT res = sys->createSound(
            key.c_str(), FMOD_DEFAULT | FMOD_LOOP_OFF | FMOD_CREATESAMPLE,
            nullptr, &sound);
        if (res != FMOD_OK || !sound) {
            s_failed.insert(key);
            return;
        }

        sound->setMode(FMOD_LOOP_OFF);
        s_cache[key] = sound;
    }

    auto& channels = s_activeChannels[key];
    for (auto it = channels.begin(); it != channels.end();) {
        bool playing = false;
        if (*it && (*it)->isPlaying(&playing) == FMOD_OK && playing) {
            ++it;
        } else {
            it = channels.erase(it);
        }
    }

    while (channels.size() >= MAX_ACTIVE_VOICES) {
        if (channels.front()) channels.front()->stop();
        channels.erase(channels.begin());
    }

    FMOD::Channel* channel = nullptr;
    if (sys->playSound(sound, s_group, false, &channel) == FMOD_OK && channel) {
        channel->setMode(FMOD_LOOP_OFF);
        channel->setLoopCount(0);
        channel->setPriority(0);
        channel->setVolumeRamp(false);
        channels.push_back(channel);
    }
}

void FrameWindowSound::stopAll() {
    if (s_group) s_group->stop();
    s_activeChannels.clear();
}

void FrameWindowSound::clearCache() {
    stopAll();
    for (auto& [path, sound] : s_cache) {
        if (sound) sound->release();
    }
    s_cache.clear();
    s_failed.clear();
    s_onDisk.clear();
    s_activeChannels.clear();

    if (s_group) {
        s_group->release();
        s_group = nullptr;
    }
}

FMOD::ChannelGroup* FrameWindowSound::channelGroup() {
    auto* engine = FMODAudioEngine::get();
    if (!engine || !engine->m_system) return nullptr;
    if (!ensureChannelGroup(engine->m_system)) return nullptr;
    return s_group;
}
