#include "core/gbr6_format.hpp"

#include <algorithm>
#include <cassert>
#include <chrono>
#include <cmath>
#include <cstring>
#include <fstream>
#include <stdexcept>
#include <utility>

namespace gucci {

    // One of the PBOX chunk's changes.
    static constexpr size_t kBoxBytes = 4 + 1 + 3 * 4;

    template <typename T> static void writeLE(std::vector<uint8_t>& buf, T v) {
        size_t pos = buf.size();
        buf.resize(pos + sizeof(T));
        std::memcpy(buf.data() + pos, &v, sizeof(T));
    }

    template <typename T> static T readLE(const uint8_t* data, size_t& pos, size_t size) {
        if (pos + sizeof(T) > size)
            throw std::runtime_error("GBR6: unexpected end of data");
        T v;
        std::memcpy(&v, data + pos, sizeof(T));
        pos += sizeof(T);
        return v;
    }

    static void writeStr(std::vector<uint8_t>& buf, const std::string& s) {
        uint16_t len = static_cast<uint16_t>(std::min(s.size(), size_t(65535)));
        writeLE<uint16_t>(buf, len);
        buf.insert(buf.end(), s.begin(), s.begin() + len);
    }

    static std::string readStr(const uint8_t* data, size_t& pos, size_t size) {
        uint16_t len = readLE<uint16_t>(data, pos, size);
        if (pos + len > size)
            throw std::runtime_error("GBR6: unexpected end of string");
        std::string s(reinterpret_cast<const char*>(data + pos), len);
        pos += len;
        return s;
    }

    std::vector<uint8_t> GBR6Encoder::encode(const std::vector<GBR6Input>& inputs,
                                             uint8_t tap_threshold) {
        std::vector<uint8_t> out;
        out.reserve(inputs.size() * 2 + 32);

        if (inputs.empty())
            return out;

        static constexpr int MIN_AC_CYCLES = 8;

        struct Span {
            size_t start, end;
            uint8_t hold, rel;
            uint8_t btn;
            bool p2;
        };
        std::vector<Span> acSpans;

        {
            size_t i = 0;
            while (i + 1 < inputs.size()) {
                const auto& p = inputs[i];
                // The decoder reads an autoclick run back as button 1 (jump),
                // so only jump runs may be written as one; a platformer left
                // or right run is written event by event.
                if (!p.pressed || p.button != 1) {
                    i++;
                    continue;
                }

                const auto& r = inputs[i + 1];
                if (r.pressed || r.button != p.button || r.player2 != p.player2) {
                    i++;
                    continue;
                }

                uint32_t hold = r.frame - p.frame;
                if (hold == 0 || hold > 15) {
                    i++;
                    continue;
                }

                if (i + 2 >= inputs.size()) {
                    i++;
                    continue;
                }
                const auto& p2 = inputs[i + 2];
                if (!p2.pressed || p2.button != p.button || p2.player2 != p.player2) {
                    i++;
                    continue;
                }

                uint32_t rel = p2.frame - r.frame;
                if (rel == 0 || rel > 15) {
                    i++;
                    continue;
                }

                size_t cycles = 1;
                size_t j = i + 2;
                // The entry stores the count in 16 bits: stop at 65,535 cycles
                // so a longer run goes on in a new entry instead of being cut
                // short (every later input landed early; polish sweep 2026-10-28).
                while (j + 1 < inputs.size() && cycles < 65535) {
                    const auto& cp = inputs[j];
                    const auto& cr = inputs[j + 1];
                    if (!cp.pressed || cr.pressed)
                        break;
                    if (cp.button != p.button || cp.player2 != p.player2)
                        break;
                    if (cr.button != p.button || cr.player2 != p.player2)
                        break;
                    if ((cr.frame - cp.frame) != hold)
                        break;
                    if (j + 2 < inputs.size()) {
                        const auto& cn = inputs[j + 2];
                        if (cn.pressed && cn.button == p.button && cn.player2 == p.player2) {
                            if ((cn.frame - cr.frame) != rel)
                                break;
                        } else if ((cn.frame - cr.frame) < rel) {
                            // The decoder ends a run `rel` frames past its last
                            // release. Anything sooner (a Left or Right press,
                            // say) would need a negative delta from there: the
                            // unsigned delta wrapped and wrote ~33 MB of 0xFF
                            // continuations (review 2026-10-20). That cycle
                            // stays out of the run.
                            break;
                        }
                    }
                    cycles++;
                    j += 2;
                }

                if (cycles >= MIN_AC_CYCLES) {
                    acSpans.push_back(
                        {i, i + cycles * 2, (uint8_t)hold, (uint8_t)rel, p.button, p.player2});
                    i += cycles * 2;
                } else {
                    i++;
                }
            }
        }

        std::vector<bool> inAC(inputs.size(), false);
        for (auto& sp : acSpans)
            for (size_t k = sp.start; k < sp.end; k++)
                inAC[k] = true;

        auto writeWithDelta = [&](uint8_t b0, uint32_t delta) {
            while (delta > 254) {
                out.push_back(b0);
                out.push_back(0xFF);
                delta -= 255;
            }
            out.push_back(b0);
            out.push_back(static_cast<uint8_t>(delta));
        };

        size_t acSpanIdx = 0;
        uint32_t prevFrame = 0;

        size_t i = 0;
        while (i < inputs.size()) {
            bool foundAC = false;
            if (acSpanIdx < acSpans.size() && acSpans[acSpanIdx].start == i) {
                auto& sp = acSpans[acSpanIdx];
                uint32_t cycles = static_cast<uint32_t>((sp.end - sp.start) / 2);

                uint32_t delta = inputs[i].frame - prevFrame;

                uint8_t pattern = (sp.hold << 4) | sp.rel;

                if (delta > 0) {
                    writeWithDelta(0x80, delta);
                }

                out.push_back(0x00);
                out.push_back(pattern);

                uint16_t cycleCount = static_cast<uint16_t>(std::min(cycles, uint32_t(65535)));
                out.push_back(static_cast<uint8_t>(cycleCount & 0xFF));
                out.push_back(static_cast<uint8_t>((cycleCount >> 8) & 0xFF));

                prevFrame = inputs[i].frame + cycles * (sp.hold + sp.rel);

                i = sp.end;
                acSpanIdx++;
                foundAC = true;
            }
            if (foundAC)
                continue;

            if (inAC[i]) {
                i++;
                continue;
            }

            const auto& inp = inputs[i];

            bool tryTap = false;
            // Same for the short tap form: it carries no button, and reads
            // back as jump.
            if (inp.pressed && inp.button == 1 && tap_threshold > 0 && i + 1 < inputs.size() &&
                !inAC[i + 1]) {
                const auto& nxt = inputs[i + 1];
                if (!nxt.pressed && nxt.button == inp.button && nxt.player2 == inp.player2) {
                    uint32_t holdDur = nxt.frame - inp.frame;
                    uint32_t gapToPress = inp.frame - prevFrame;
                    if (holdDur >= 1 && holdDur <= 127 && gapToPress <= 255 &&
                        holdDur <= tap_threshold) {
                        out.push_back(static_cast<uint8_t>(holdDur));
                        out.push_back(static_cast<uint8_t>(gapToPress));
                        prevFrame = nxt.frame;
                        i += 2;
                        tryTap = true;
                    }
                }
            }
            if (tryTap)
                continue;

            uint32_t delta = inp.frame - prevFrame;
            uint8_t b0 = 0x80 | ((inp.player2 ? 1 : 0) << 4) | ((inp.button & 0x07) << 1) |
                         (inp.pressed ? 1 : 0);

            writeWithDelta(b0, delta);
            prevFrame = inp.frame;
            i++;
        }

        return out;
    }

    std::vector<GBR6Input> GBR6Decoder::decode(const uint8_t* data, size_t size, bool is_player2) {
        std::vector<GBR6Input> out;
        if (!data || size < 2)
            return out;

        uint32_t frame = 0;
        size_t i = 0;
        uint32_t pendingDelta = 0;

        while (i + 1 < size) {
            uint8_t b0 = data[i];
            uint8_t b1 = data[i + 1];
            i += 2;

            if (b0 == 0x00) {
                if (i + 1 >= size)
                    break;
                uint8_t countLo = data[i];
                uint8_t countHi = data[i + 1];
                i += 2;

                uint8_t hold = (b1 >> 4) & 0x0F;
                uint8_t rel = b1 & 0x0F;
                uint32_t cycles =
                    static_cast<uint32_t>(countLo) | (static_cast<uint32_t>(countHi) << 8);

                if (hold == 0 || rel == 0 || cycles == 0)
                    continue;

                frame += pendingDelta;
                pendingDelta = 0;

                for (uint32_t c = 0; c < cycles; c++) {
                    GBR6Input press;
                    press.frame = frame;
                    press.button = 1;
                    press.pressed = true;
                    press.player2 = is_player2;
                    press.isAutoclicker = true;
                    press.acHoldTicks = hold;
                    press.acRelTicks = rel;
                    press.acCycles = cycles;
                    out.push_back(press);

                    frame += hold;

                    GBR6Input release = press;
                    release.frame = frame;
                    release.pressed = false;
                    out.push_back(release);

                    frame += rel;
                }
                continue;
            }

            if (b1 == 0xFF) {
                pendingDelta += 255;
                if (b0 == 0x80)
                    continue;
                uint8_t topBit = b0 & 0x80;
                if (!topBit) {
                    uint8_t holdDur = b0 & 0x7F;
                    frame += pendingDelta;
                    pendingDelta = 0;
                    GBR6Input press;
                    press.frame = frame;
                    press.button = 1;
                    press.pressed = true;
                    press.player2 = is_player2;
                    out.push_back(press);
                    frame += holdDur;
                    GBR6Input rel = press;
                    rel.frame = frame;
                    rel.pressed = false;
                    out.push_back(rel);
                }
                continue;
            }

            uint8_t topBit = b0 & 0x80;

            if (!topBit) {
                uint8_t holdDur = b0 & 0x7F;
                uint8_t gapToPress = b1;

                frame += pendingDelta + gapToPress;
                pendingDelta = 0;

                GBR6Input press;
                press.frame = frame;
                press.button = 1;
                press.pressed = true;
                press.player2 = is_player2;
                out.push_back(press);

                frame += holdDur;
                GBR6Input rel = press;
                rel.frame = frame;
                rel.pressed = false;
                out.push_back(rel);
                continue;
            }

            bool p2 = (b0 >> 4) & 0x01;
            uint8_t btn = (b0 >> 1) & 0x07;
            bool pressed = b0 & 0x01;

            frame += pendingDelta + b1;
            pendingDelta = 0;

            if (b0 == 0x80)
                continue;

            GBR6Input inp;
            inp.frame = frame;
            inp.button = btn == 0 ? 1 : btn;
            inp.pressed = pressed;
            inp.player2 = p2 || is_player2;
            out.push_back(inp);
        }

        return out;
    }

    void GBR6File::decode() {
        p1Inputs = GBR6Decoder::decode(p1Raw.data(), p1Raw.size(), false);
        p2Inputs = GBR6Decoder::decode(p2Raw.data(), p2Raw.size(), true);
    }

    std::string gdVersionWarning(std::string const& madeOn, std::string const& current) {
        if (madeOn.empty() || current.empty() || madeOn == current)
            return {};
        // A notice, never a block. The 11-17 cross-version test (12 main levels,
        // every game mode, dual, swift clicks, both directions) played every macro
        // the same on GD 2.2081 and 2.2091; the only difference was a ball on a slope
        // in Dash, up to 0.00007 units for 157 ticks, so slopes get the caveat.
        return "This macro was made on GD " + madeOn + ". It should play the same on GD " + current +
               "; double-check frame-perfect slope parts.";
    }

    std::vector<uint8_t> GBR6File::serialize() const {
        std::vector<uint8_t> buf;

        buf.insert(buf.end(), GBR6_MAGIC, GBR6_MAGIC + 4);

        buf.push_back(header.version);
        buf.push_back(header.flags);

        writeLE<float>(buf, header.tps);

        writeLE<int64_t>(buf, header.timestamp);

        writeLE<uint64_t>(buf, header.rngSeed);

        writeLE<uint32_t>(buf, static_cast<uint32_t>(p1Raw.size()));
        writeLE<uint32_t>(buf, static_cast<uint32_t>(p2Raw.size()));

        writeStr(buf, header.name);

        buf.insert(buf.end(), p1Raw.begin(), p1Raw.end());

        buf.insert(buf.end(), p2Raw.begin(), p2Raw.end());

        if (header.flags & GBR6_HAS_LEVELNAME)
            writeStr(buf, header.levelName);

        if (header.flags & GBR6_HAS_DEATHS) {
            writeLE<uint32_t>(buf, static_cast<uint32_t>(deaths.size()));
            for (auto const& d : deaths) {
                writeLE<uint32_t>(buf, d.frame);
                buf.push_back(d.type);
            }
        }

        // Each later block needs every block before it on disk, even if
        // empty, so a reader can find where it starts without guessing.
        bool const hasTps = header.flags & GBR6_HAS_TPS;
        if (!(header.flags & GBR6_HAS_DEATHS) && ((header.flags & GBR6_HAS_SUBTICK) || hasTps))
            writeLE<uint32_t>(buf, 0u);

        if (header.flags & GBR6_HAS_SUBTICK) {
            writeLE<uint32_t>(buf, static_cast<uint32_t>(subticks.size()));
            for (auto const& st : subticks) {
                writeLE<uint32_t>(buf, st.frame);
                buf.push_back(st.button);
                buf.push_back(static_cast<uint8_t>((st.pressed ? 1 : 0) | (st.player2 ? 2 : 0)));
                writeLE<double>(buf, st.offset);
            }
        } else if (hasTps) {
            writeLE<uint32_t>(buf, 0u);
        }

        if (hasTps) {
            writeLE<uint32_t>(buf, static_cast<uint32_t>(tpsChanges.size()));
            for (auto const& t : tpsChanges) {
                writeLE<uint32_t>(buf, t.frame);
                writeLE<double>(buf, t.tps);
            }
        }

        // The extension tail (GBR6_EXT_MAGIC). Only when there is something
        // to put in it, so a macro without a version or a start is byte for
        // byte what the format wrote before.
        bool const hasVersion = !header.gdVersion.empty() || !header.gbVersion.empty();
        bool const hasStart = header.startKind != startkind::Unknown || header.startRules != 0;
        if (hasVersion || hasStart || header.physics != 0 || !boxes.empty())
            buf.insert(buf.end(), GBR6_EXT_MAGIC, GBR6_EXT_MAGIC + 4);
        if (hasVersion) {
            std::vector<uint8_t> chunk;
            writeStr(chunk, header.gdVersion);
            writeStr(chunk, header.gbVersion);
            buf.insert(buf.end(), GBR6_CHUNK_GDVER, GBR6_CHUNK_GDVER + 4);
            writeLE<uint32_t>(buf, static_cast<uint32_t>(chunk.size()));
            buf.insert(buf.end(), chunk.begin(), chunk.end());
        }
        if (hasStart) {
            buf.insert(buf.end(), GBR6_CHUNK_START, GBR6_CHUNK_START + 4);
            writeLE<uint32_t>(buf, 2u);
            buf.push_back(header.startKind);
            buf.push_back(header.startRules);
        }
        if (header.physics != 0) {
            buf.insert(buf.end(), GBR6_CHUNK_PHYSICS, GBR6_CHUNK_PHYSICS + 4);
            writeLE<uint32_t>(buf, 1u);
            buf.push_back(header.physics);
        }
        if (!boxes.empty()) {
            buf.insert(buf.end(), GBR6_CHUNK_BOXES, GBR6_CHUNK_BOXES + 4);
            writeLE<uint32_t>(buf, static_cast<uint32_t>(4 + boxes.size() * kBoxBytes));
            writeLE<uint32_t>(buf, static_cast<uint32_t>(boxes.size()));
            for (auto const& b : boxes) {
                writeLE<uint32_t>(buf, b.frame);
                buf.push_back(static_cast<uint8_t>((b.player2 ? 1 : 0) | (b.box.held ? 2 : 0)));
                writeLE<float>(buf, b.box.x);
                writeLE<float>(buf, b.box.y);
                writeLE<float>(buf, b.box.held ? b.box.height : 0.f);
            }
        }

        return buf;
    }

    std::optional<GBR6File> GBR6File::deserialize(const uint8_t* data, size_t size) {
        if (size < 4)
            return std::nullopt;

        if (std::memcmp(data, GBR6_MAGIC, 4) != 0)
            return std::nullopt;

        GBR6File f;
        size_t pos = 4;

        try {
            f.header.version = readLE<uint8_t>(data, pos, size);
            f.header.flags = readLE<uint8_t>(data, pos, size);
            f.header.tps = readLE<float>(data, pos, size);
            f.header.timestamp = readLE<int64_t>(data, pos, size);
            f.header.rngSeed = readLE<uint64_t>(data, pos, size);

            uint32_t p1size = readLE<uint32_t>(data, pos, size);
            uint32_t p2size = readLE<uint32_t>(data, pos, size);

            f.header.name = readStr(data, pos, size);

            if (pos + p1size + p2size > size)
                return std::nullopt;

            f.p1Raw.assign(data + pos, data + pos + p1size);
            pos += p1size;

            f.p2Raw.assign(data + pos, data + pos + p2size);
            pos += p2size;

            if ((f.header.flags & GBR6_HAS_LEVELNAME) && pos < size)
                f.header.levelName = readStr(data, pos, size);

            if ((f.header.flags & GBR6_HAS_DEATHS) && pos < size) {
                uint32_t dcount = readLE<uint32_t>(data, pos, size);
                for (uint32_t i = 0; i < dcount; ++i) {
                    GBR6Death d;
                    d.frame = readLE<uint32_t>(data, pos, size);
                    d.type = readLE<uint8_t>(data, pos, size);
                    f.deaths.push_back(d);
                }
            } else if (f.header.flags & (GBR6_HAS_SUBTICK | GBR6_HAS_TPS)) {
                (void)readLE<uint32_t>(data, pos, size);  // the empty deaths block
            }

            if (!(f.header.flags & GBR6_HAS_SUBTICK) && (f.header.flags & GBR6_HAS_TPS)) {
                (void)readLE<uint32_t>(data, pos, size);  // the empty sub-tick block
            } else if ((f.header.flags & GBR6_HAS_SUBTICK) && pos < size) {
                uint32_t scount = readLE<uint32_t>(data, pos, size);
                for (uint32_t i = 0; i < scount; ++i) {
                    GBR6Subtick st;
                    st.frame = readLE<uint32_t>(data, pos, size);
                    st.button = readLE<uint8_t>(data, pos, size);
                    uint8_t const bits = readLE<uint8_t>(data, pos, size);
                    st.pressed = bits & 1;
                    st.player2 = bits & 2;
                    st.offset = readLE<double>(data, pos, size);
                    if (st.offset > 0.0 && st.offset < 1.0)
                        f.subticks.push_back(st);
                }
            }

            if ((f.header.flags & GBR6_HAS_TPS) && pos < size) {
                uint32_t tcount = readLE<uint32_t>(data, pos, size);
                for (uint32_t i = 0; i < tcount; ++i) {
                    GBR6TpsChange t;
                    t.frame = readLE<uint32_t>(data, pos, size);
                    t.tps = readLE<double>(data, pos, size);
                    // Same rule as Check Macro's: a rate that is not a
                    // positive number is never handed to the engine.
                    if (std::isfinite(t.tps) && t.tps > 0.0)
                        f.tpsChanges.push_back(t);
                }
            }

            // The extension tail. Anything wrong in it is ignored: the
            // macro itself is already read, and loads as an old one would.
            if (pos + 4 <= size && std::memcmp(data + pos, GBR6_EXT_MAGIC, 4) == 0) {
                try {
                    size_t p = pos + 4;
                    while (p + 8 <= size) {
                        char tag[4];
                        std::memcpy(tag, data + p, 4);
                        p += 4;
                        uint32_t const len = readLE<uint32_t>(data, p, size);
                        if (len > size - p)
                            break;
                        size_t const end = p + len;
                        if (std::memcmp(tag, GBR6_CHUNK_GDVER, 4) == 0) {
                            size_t q = p;
                            std::string gd = readStr(data, q, end);
                            std::string gbv = readStr(data, q, end);
                            f.header.gdVersion = std::move(gd);
                            f.header.gbVersion = std::move(gbv);
                        } else if (std::memcmp(tag, GBR6_CHUNK_START, 4) == 0 && len >= 2) {
                            f.header.startKind = startkind::kindFromByte(data[p]);
                            // Rules from a later GucciBot: the ones this one has.
                            f.header.startRules = std::min(data[p + 1], startkind::kRules);
                        } else if (std::memcmp(tag, GBR6_CHUNK_PHYSICS, 4) == 0 && len >= 1) {
                            f.header.physics = data[p];
                        } else if (std::memcmp(tag, GBR6_CHUNK_BOXES, 4) == 0) {
                            size_t q = p;
                            uint32_t const count = readLE<uint32_t>(data, q, end);
                            for (uint32_t i = 0; i < count && end - q >= kBoxBytes; ++i) {
                                GBR6Box b;
                                b.frame = readLE<uint32_t>(data, q, end);
                                uint8_t const bits = readLE<uint8_t>(data, q, end);
                                b.player2 = bits & 1;
                                b.box.held = bits & 2;
                                b.box.x = readLE<float>(data, q, end);
                                b.box.y = readLE<float>(data, q, end);
                                b.box.height = readLE<float>(data, q, end);
                                // As with a rate: one that can't be is never
                                // handed to the engine.
                                if (b.box.valid())
                                    f.boxes.push_back(b);
                            }
                        }
                        p = end;
                    }
                } catch (...) {
                }
            }

            f.decode();
            return f;
        } catch (...) {
            return std::nullopt;
        }
    }

    bool GBR6File::saveToPath(const std::filesystem::path& path) const {
        auto bytes = serialize();
        std::ofstream f(path, std::ios::binary);
        if (!f)
            return false;
        f.write(reinterpret_cast<const char*>(bytes.data()), bytes.size());
        return f.good();
    }

    std::optional<GBR6File> GBR6File::loadFromPath(const std::filesystem::path& path) {
        std::ifstream f(path, std::ios::binary);
        if (!f)
            return std::nullopt;
        std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(f)),
                                   std::istreambuf_iterator<char>());
        return deserialize(bytes.data(), bytes.size());
    }

    // An offset is saved with its input's frame, button, direction and player,
    // and a tick can hold several inputs alike in all four (a press, a release
    // and a press again): the last ones of them have the offsets, as a tick is
    // saved in the order it plays (toPlayedOrder).
    // GucciBot (2026-12-27): each went to the first input that fitted, so of
    // two presses in one tick one got both offsets, the other none, and the
    // loaded macro played that tick in another order.
    // A recording saved before that has the inputs inside a tick first. Where
    // the last ones would have a tick press twice in a row (or let go), and
    // the first ones wouldn't, it's one of those.
    std::vector<gb::Action> GBR6File::inputs(size_t* placed) const {
        std::vector<gb::Action> all;
        for (auto const* list : {&p1Inputs, &p2Inputs})
            for (auto const& in : *list)
                all.push_back({in.frame, static_cast<gb::ActionType>(in.button), in.pressed, in.player2});

        auto offsets = subticks;
        std::ranges::stable_sort(offsets, {}, &GBR6Subtick::frame);
        // A button's presses are one kind, its releases another.
        constexpr int kKinds = 6;
        auto const kindOf = [](uint8_t button, bool pressed) { return (button - 1) * 2 + (pressed ? 1 : 0); };
        size_t found = 0;
        for (bool const second : {false, true}) {
            size_t next = second ? p1Inputs.size() : 0;
            size_t const end = second ? all.size() : p1Inputs.size();
            for (size_t s = 0; s < offsets.size();) {
                // One tick of this player's: its offsets and its inputs, by kind.
                uint32_t const frame = offsets[s].frame;
                std::vector<double> inside[kKinds];
                for (; s < offsets.size() && offsets[s].frame == frame; ++s)
                    if (auto const& st = offsets[s]; st.player2 == second && st.button >= 1 && st.button <= 3)
                        inside[kindOf(st.button, st.pressed)].push_back(st.offset);
                while (next < end && all[next].m_frame < frame)
                    ++next;
                std::vector<std::pair<int, size_t>> tick;  // its kind, and which one of that kind it is
                std::vector<size_t> alike[kKinds];
                for (; next < end && all[next].m_frame == frame; ++next) {
                    auto const button = static_cast<uint8_t>(all[next].m_type);
                    if (button < 1 || button > 3)
                        continue;
                    int const kind = kindOf(button, all[next].m_holding);
                    tick.push_back({kind, alike[kind].size()});
                    alike[kind].push_back(next);
                }

                // Which inputs of a kind have the offsets: from the first of
                // them, and up to where they end.
                auto const theirs = [&](int kind, bool last) {
                    size_t const n = alike[kind].size(), k = std::min(n, inside[kind].size());
                    return last ? std::pair(n - k, n) : std::pair(size_t{0}, k);
                };
                auto const inTurn = [&](bool last) {
                    int before[3] = {-1, -1, -1};
                    for (bool const insideIt : {false, true})
                        for (auto const& [kind, i] : tick) {
                            auto const [from, to] = theirs(kind, last);
                            if ((i >= from && i < to) != insideIt)
                                continue;
                            if (before[kind / 2] == kind % 2)
                                return false;
                            before[kind / 2] = kind % 2;
                        }
                    return true;
                };
                bool const last = inTurn(true) || !inTurn(false);
                for (int kind = 0; kind < kKinds; ++kind) {
                    auto const [from, to] = theirs(kind, last);
                    for (size_t i = from; i < to; ++i)
                        all[alike[kind][i]].m_subtick = inside[kind][inside[kind].size() - (to - i)];
                    found += to - from;
                }
            }
        }
        if (placed)
            *placed = found;
        return all;
    }

    GBR6File
    GBR6File::fromInputs(GBR6Header hdr, std::vector<GBR6Input> p1, std::vector<GBR6Input> p2) {
        GBR6File f;
        f.header = hdr;

        // Stable: a release and a press of one button on the same frame
        // must stay in the order they happened, or the button ends the frame
        // in the wrong state.
        std::stable_sort(p1.begin(), p1.end(), [](auto& a, auto& b) {
            return a.frame < b.frame;
        });
        std::stable_sort(p2.begin(), p2.end(), [](auto& a, auto& b) {
            return a.frame < b.frame;
        });

        f.p1Inputs = p1;
        f.p2Inputs = p2;
        f.p1Raw = GBR6Encoder::encode(p1);
        f.p2Raw = GBR6Encoder::encode(p2);

        f.header.p1Count = static_cast<uint32_t>(f.p1Raw.size());
        f.header.p2Count = static_cast<uint32_t>(f.p2Raw.size());

        return f;
    }

} // namespace gucci
