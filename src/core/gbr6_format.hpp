#pragma once

#include <algorithm>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>
#include <filesystem>
#include <optional>

#include "core/action_types.hpp"
#include "core/start_kind.hpp"

#define GBR6_MAGIC "GBR6"
#define GBR6_VERSION 1
#define GBR6_HEADER_BASE 36
// The extension tail (2026-11-17): every flag bit is taken, so anything new
// goes after the last flagged block as "GBXT", then chunks of a 4-byte tag, a
// u32 length and that many bytes. Readers from before it stop at the last
// flagged block and never look at the rest of the file, so they load such a
// macro exactly as they did; a reader skips a chunk whose tag it doesn't know.
#define GBR6_EXT_MAGIC "GBXT"
// Chunk "GVER": two strings (u16 length + bytes): GD's version, GucciBot's.
#define GBR6_CHUNK_GDVER "GVER"
// Chunk "STRT" (2026-12-22): two bytes, how the run started (startkind::Kind)
// and the start rules it was recorded under (startkind::kRules).
#define GBR6_CHUNK_START "STRT"
// Chunk "PBOX": the changes of the players' boxes (gb::ActionType::Player). A
// u32 count, then for each: u32 frame, a byte (1: player 2's, 2: held at a
// height), and three floats: the width, the height, the height it's held at.
#define GBR6_CHUNK_BOXES "PBOX"
// Chunk "PHYS": a byte, the physics it was made with (21: legacy/game.hpp's).
#define GBR6_CHUNK_PHYSICS "PHYS"

namespace gucci {

    enum GBR6Flags : uint8_t {
        GBR6_TWO_PLAYER = 1 << 0,
        GBR6_FROM_START_POS = 1 << 1,
        GBR6_RNG_LOCKED = 1 << 2,
        GBR6_PLATFORMER = 1 << 3,
        GBR6_HAS_LEVELNAME = 1 << 4,
        GBR6_HAS_DEATHS = 1 << 5,
        // Sub-tick offsets (anticroom's SCBF), appended after the deaths.
        // Readers from before this flag stop at the deaths and ignore the rest,
        // so an older GucciBot still loads the macro -- with every input on the
        // tick edge.
        GBR6_HAS_SUBTICK = 1 << 6,
        // Mid-macro TPS changes (gb::ActionType::TPS), appended after the
        // sub-tick offsets. Written only when a macro has one, and then the
        // deaths and sub-tick blocks are always written before it (empty if
        // need be) so it can be found. A reader from before this flag ignores
        // the tail and plays the whole macro at the header's TPS.
        GBR6_HAS_TPS = 1 << 7,
    };

    struct GBR6Death {
        uint32_t frame = 0;
        uint8_t type = 0;
    };

    // Keyed by the input itself rather than by position in a stream, so it
    // does not depend on how the stream encoder groups taps or autoclicks.
    // (frame, button, pressed, player2) is unique: the action list already
    // refuses an exact duplicate on the same frame.
    struct GBR6Subtick {
        uint32_t frame = 0;
        uint8_t button = 1;
        bool pressed = true;
        bool player2 = false;
        double offset = 0.0;
    };

    // A TPS change: from this frame on the macro runs at this rate. The
    // header's tps is the rate it starts at.
    struct GBR6TpsChange {
        uint32_t frame = 0;
        double tps = 240.0;
    };

    // From this frame on a player's box is this one.
    struct GBR6Box {
        uint32_t frame = 0;
        bool player2 = false;
        gb::PlayerBox box;
    };

    struct GBR6Input {
        uint32_t frame = 0;
        uint8_t button = 1;
        bool pressed = true;
        bool player2 = false;

        bool isAutoclicker = false;
        uint8_t acHoldTicks = 0;
        uint8_t acRelTicks = 0;
        uint32_t acCycles = 0;
    };

    class GBR6Encoder {
    public:
        static std::vector<uint8_t> encode(const std::vector<GBR6Input>& inputs,
                                           uint8_t tap_threshold = 127);
    };

    class GBR6Decoder {
    public:
        static std::vector<GBR6Input>
        decode(const uint8_t* data, size_t size, bool is_player2 = false);
    };

    struct GBR6Header {
        uint8_t version = GBR6_VERSION;
        uint8_t flags = 0;
        float tps = 240.0f;
        int64_t timestamp = 0;
        uint64_t rngSeed = 0;
        uint32_t p1Count = 0;
        uint32_t p2Count = 0;
        std::string name;
        std::string levelName;
        // What the macro was made on (2026-11-17): GD's version ("2.2081")
        // and GucciBot's ("2.0.0"). Empty = not known: a macro from before
        // this, or one converted from another bot. Written in the extension
        // tail (see GBR6_EXT_MAGIC) only when one of them is set.
        std::string gdVersion;
        std::string gbVersion;
        // How the macro's run started (2026-12-22, core/start_kind.hpp). Not
        // known in a macro from before this or from another bot. In the
        // extension tail too, only when it is known.
        startkind::Kind startKind = startkind::Unknown;
        uint8_t startRules = 0;
        // 0: this game's own. In the extension tail too, only when it isn't.
        uint8_t physics = 0;

        bool twoPlayer() const {
            return flags & GBR6_TWO_PLAYER;
        }
        bool fromStartPos() const {
            return flags & GBR6_FROM_START_POS;
        }
        bool rngLocked() const {
            return flags & GBR6_RNG_LOCKED;
        }
        bool platformer() const {
            return flags & GBR6_PLATFORMER;
        }
    };

    // Puts each tick's inputs in the order the tick plays them: the ones on its
    // edge, then the ones inside it. That's how a macro is saved, so that its
    // offsets find their inputs again (GBR6File::inputs).
    // `frame`, `offset`: an input's, as members or functions of it.
    template <class Input, class Frame, class Offset>
    void toPlayedOrder(std::vector<Input>& inputs, Frame frame, Offset offset) {
        for (auto tick = inputs.begin(); tick != inputs.end();) {
            auto const at = std::invoke(frame, *tick);
            auto const end = std::find_if(tick, inputs.end(),
                                          [&](Input const& in) { return std::invoke(frame, in) != at; });
            std::stable_partition(tick, end, [&](Input const& in) { return !(std::invoke(offset, in) > 0.0); });
            tick = end;
        }
    }

    // The Macro card's note for a macro made on another GD version, or ""
    // when it was made on this one or nobody knows (old and converted macros
    // carry no version). Never a reason to refuse it: it only warns.
    std::string gdVersionWarning(std::string const& madeOn, std::string const& current);

    class GBR6File {
    public:
        GBR6Header header;
        std::vector<uint8_t> p1Raw;
        std::vector<uint8_t> p2Raw;

        std::vector<GBR6Input> p1Inputs;
        std::vector<GBR6Input> p2Inputs;

        std::vector<GBR6Death> deaths;
        std::vector<GBR6Subtick> subticks;
        std::vector<GBR6TpsChange> tpsChanges;
        std::vector<GBR6Box> boxes;

        void decode();

        // Its inputs, player 1's and then player 2's, each with where in its
        // tick it goes. `placed`: how many of the offsets found their input.
        std::vector<gb::Action> inputs(size_t* placed = nullptr) const;

        std::vector<uint8_t> serialize() const;

        static std::optional<GBR6File> deserialize(const uint8_t* data, size_t size);

        bool saveToPath(const std::filesystem::path& path) const;
        static std::optional<GBR6File> loadFromPath(const std::filesystem::path& path);

        static GBR6File
        fromInputs(GBR6Header hdr, std::vector<GBR6Input> p1, std::vector<GBR6Input> p2 = {});
    };

} // namespace gucci
