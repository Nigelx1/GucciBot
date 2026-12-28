#include "visual/overlay.hpp"

#include "core/GucciBot.hpp"
#include "hacks/legit.hpp"
#include "ui/look.hpp"
#include "visual/counter.hpp"
#include "visual/eyes.hpp"
#include "visual/meter.hpp"

#include <Geode/Geode.hpp>
#include <imgui-cocos.hpp>

#include <algorithm>
#include <cmath>
#include <unordered_map>

using namespace geode::prelude;

namespace gucci::visual {
    namespace {

        using ui::Font;
        using ui::look;
        using ui::u32;

        // ImGui's shapes and letters, drawn into the level instead of the menu.
        constexpr const char* kVert = R"(
attribute vec4 a_position;
attribute vec2 a_texCoord;
attribute vec4 a_color;
uniform vec2 u_scale;
#ifdef GL_ES
varying mediump vec2 v_texCoord;
varying lowp vec4 v_color;
#else
varying vec2 v_texCoord;
varying vec4 v_color;
#endif
void main() {
    gl_Position = vec4(a_position.x * u_scale.x - 1.0, 1.0 - a_position.y * u_scale.y, 0.0, 1.0);
    v_texCoord = a_texCoord;
    v_color = a_color;
}
)";
        constexpr const char* kFrag = R"(
#ifdef GL_ES
precision mediump float;
#endif
varying vec2 v_texCoord;
varying vec4 v_color;
uniform sampler2D CC_Texture0;
void main() {
    gl_FragColor = v_color * texture2D(CC_Texture0, v_texCoord);
}
)";

        struct Painter {
            CCGLProgram* program = nullptr;
            GLint scale = -1;
            bool failed = false;

            void release() {
                CC_SAFE_RELEASE_NULL(program);
                failed = false;
            }

            bool ready() {
                if (program || failed)
                    return program != nullptr;
                auto* p = new CCGLProgram();
                if (p->initWithVertexShaderByteArray(kVert, kFrag)) {
                    p->addAttribute(kCCAttributeNamePosition, kCCVertexAttrib_Position);
                    p->addAttribute(kCCAttributeNameTexCoord, kCCVertexAttrib_TexCoords);
                    p->addAttribute(kCCAttributeNameColor, kCCVertexAttrib_Color);
                    if (p->link()) {
                        p->updateUniforms();
                        scale = p->getUniformLocationForName("u_scale");
                        program = p;
                        return true;
                    }
                }
                p->release();
                failed = true;
                log::warn("[Visual] the panel's shader doesn't compile here");
                return false;
            }

            void draw(ImDrawList& list, float w, float h) {
                if (!ready() || list.VtxBuffer.empty())
                    return;
                program->use();
                program->setUniformLocationWith2f(scale, 2.f / w, 2.f / h);
                glEnable(GL_BLEND);
                ccGLBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
                ccGLEnableVertexAttribs(kCCVertexAttribFlag_PosColorTex);
                glBindBuffer(GL_ARRAY_BUFFER, 0);
                glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
                for (auto const& cmd : list.CmdBuffer) {
                    if (!cmd.ElemCount || cmd.UserCallback)
                        continue;
                    ccGLBindTexture2D(static_cast<GLuint>((uintptr_t)cmd.GetTexID()));
                    auto const* v = list.VtxBuffer.Data + cmd.VtxOffset;
                    glVertexAttribPointer(kCCVertexAttrib_Position, 2, GL_FLOAT, GL_FALSE, sizeof(ImDrawVert), &v->pos);
                    glVertexAttribPointer(kCCVertexAttrib_TexCoords, 2, GL_FLOAT, GL_FALSE, sizeof(ImDrawVert), &v->uv);
                    glVertexAttribPointer(kCCVertexAttrib_Color, 4, GL_UNSIGNED_BYTE, GL_TRUE, sizeof(ImDrawVert), &v->col);
                    glDrawElements(GL_TRIANGLES, static_cast<GLsizei>(cmd.ElemCount),
                                   sizeof(ImDrawIdx) == 2 ? GL_UNSIGNED_SHORT : GL_UNSIGNED_INT,
                                   list.IdxBuffer.Data + cmd.IdxOffset);
                }
            }
        };

        Painter& painter() {
            static Painter p;
            return p;
        }

        ImVec4 toneOf(float chance) {
            return look().tone(chance >= 0.75f ? ui::Tone::Good : chance >= 0.45f ? ui::Tone::Warn : ui::Tone::Bad);
        }

        void text(ImDrawList& d, Font f, float px, ImVec2 at, ImU32 c, std::string const& s, float alignX = 0.f) {
            ImFont* font = look().font(f);
            if (px > 40.f)
                if (auto* big = look().bigFont(px))
                    font = big;
            ImVec2 const size = font->CalcTextSizeA(px, FLT_MAX, 0.f, s.c_str());
            d.AddText(font, px, {at.x - size.x * alignX, at.y}, c, s.c_str());
        }

        void chip(ImDrawList& d, float s, ImVec2 mid, ImVec4 const& tone, float chance) {
            auto const label = fmt::format("{:.0f}", chance * 100.f);
            float const px = 17.f * s;
            ImVec2 const size = look().font(Font::Strong)->CalcTextSizeA(px, FLT_MAX, 0.f, label.c_str());
            d.AddRectFilled({mid.x - size.x * 0.5f - 7.f * s, mid.y - size.y * 0.5f - 3.f * s},
                            {mid.x + size.x * 0.5f + 7.f * s, mid.y + size.y * 0.5f + 3.f * s}, IM_COL32(18, 14, 14, 215),
                            6.f * s);
            text(d, Font::Strong, px, {mid.x, mid.y - size.y * 0.5f}, u32(tone), label, 0.5f);
        }

        // What's against the clicks around a moment, the nearest first.
        struct Against {
            float timing = 0.f, late = 0.f, covered = 0.f, blends = 0.f, clutter = 0.f, dark = 0.f;
        };
        Against against(Level const& level, float seconds) {
            Against out;
            constexpr float kWide = 0.25f;
            float all = 0.f;
            auto const from = std::lower_bound(level.clicks.begin(), level.clicks.end(), seconds - 3.f * kWide,
                                               [&](Click const& c, float t) { return c.tick / level.tps < t; });
            for (auto it = from; it != level.clicks.end(); ++it) {
                float const off = (static_cast<float>(it->tick / level.tps) - seconds) / kWide;
                if (off > 3.f)
                    break;
                float const share = std::exp(-0.5f * off * off);
                all += share;
                out.timing += share * (1.f - std::exp(-it->timing));
                out.late += share * it->seen.late, out.covered += share * it->seen.covered;
                out.blends += share * it->seen.blends, out.clutter += share * it->seen.clutter;
                out.dark += share * std::max(it->seen.dark, it->seen.flash);
            }
            all = std::max(all, 0.6f);  // no click near: nothing's against you
            for (float* v : {&out.timing, &out.late, &out.covered, &out.blends, &out.clutter, &out.dark})
                *v /= all;
            return out;
        }

        // How far the panel's top is from the bottom, of 1041.
        constexpr float kPanelTop = 234.f;

        // The panel along the bottom: the number, the seconds around now, what
        // makes it hard, and the whole level. Before the level was measured
        // (meter.hpp) only how well it can be seen.
        void panel(ImDrawList& d, float w, float h, Counter const& counter, Meter const& meter, PlayLayer* pl,
                   uint32_t tick) {
            auto const& pal = look().pal;
            float const s = h / 1041.f;
            float const x = 25.f * s, y = h - kPanelTop * s, right = w - 25.f * s, bottom = h - 22.f * s;
            ImU32 const ink = u32(pal.ink), muted = u32(pal.muted), accent = u32(pal.accent);
            // Timing in white, what's hard to see in the accent.
            ImU32 const timingFill = u32(ui::withAlpha(pal.ink, 0.45f)), seeingFill = u32(ui::withAlpha(pal.accent, 0.75f));
            d.AddRectFilled({x, y}, {right, bottom}, u32(ui::withAlpha(pal.surface, 0.93f)), 14.f * s);
            d.AddRect({x, y}, {right, bottom}, u32(ui::withAlpha(pal.accent, 0.55f)), 14.f * s, 0, 2.f * s);

            bool const measured = meter.of(pl);
            auto const& level = meter.level();
            auto const& all = counter.samples();
            auto const newest = counter.latest();
            float const px = 19.f * s, note = px * 0.92f;
            // Four parts, as wide as in the first drawing of it (1850 x 1041).
            float const unit = (right - x) / 1801.f;
            auto const at = [&](float dx) { return x + dx * unit; };
            // Shapes that touch would show a seam with soft edges.
            auto const quad = [&](ImVec2 a, ImVec2 b, float floorA, float floorB, ImU32 c) {
                auto const flags = d.Flags;
                d.Flags &= ~ImDrawListFlags_AntiAliasedFill;
                d.AddQuadFilled(a, b, {b.x, floorB}, {a.x, floorA}, c);
                d.Flags = flags;
            };
            auto const key = [&](float kx, char const* name, ImU32 c) {
                d.AddRectFilled({kx, y + 27 * s}, {kx + 13 * s, y + 40 * s}, c, 3.f * s);
                text(d, Font::Body, note, {kx + 20 * s, y + 23 * s}, muted, name);
            };

            if (measured) {
                auto const* last = level.at(tick);
                float const all = last ? last->hours : 0.f, timing = last ? last->plain : 0.f;
                text(d, Font::Strong, px, {at(27), y + 22 * s}, muted, "Total difficulty");
                // As big as fits before the curve.
                std::string const number = inShort(all);
                float big = 72.f * s;
                ImFont* const font = look().bigFont(big) ? look().bigFont(big) : look().font(Font::Strong);
                big = std::min(big, big * (at(265) - at(27)) / font->CalcTextSizeA(big, FLT_MAX, 0.f, number.c_str()).x);
                text(d, Font::Strong, big, {at(27), y + 96 * s - big * 0.5f}, accent, number);
                text(d, Font::Body, px, {at(27), y + 150 * s}, ink, "timing " + inShort(timing));
                text(d, Font::Body, px, {at(27), y + 176 * s}, accent, "visuals +" + inShort(std::max(all - timing, 0.f)));
            } else {
                text(d, Font::Strong, px, {at(27), y + 22 * s}, muted, "Can be seen");
                text(d, Font::Strong, 84.f * s, {at(27), y + 54 * s}, accent, fmt::format("{:.0f}%", counter.chance(tick) * 100.f));
                text(d, Font::Body, px, {at(27), y + 150 * s}, ink, "the chance to see");
                text(d, Font::Body, px, {at(27), y + 176 * s}, ink, "what's coming up");
            }

            {   // Four seconds before and after. Not measured: what comes is
                // known once the level was looked at up to there before.
                float const x0 = at(289), x1 = at(880), y0 = y + 52 * s, y1 = y + 168 * s, span = 4.f;
                text(d, Font::Strong, px, {x0, y + 22 * s}, muted, "4 seconds before and after");
                float const now = (x0 + x1) * 0.5f;
                if (measured) {
                    key(x1 - 190 * s, "timing", timingFill), key(x1 - 90 * s, "visuals", seeingFill);
                    auto const& curve = meter.curve();
                    float const seconds = static_cast<float>(tick / level.tps);
                    int const first = std::max(0, static_cast<int>(std::ceil((seconds - span) * Curve::kPerSecond)));
                    int const end = std::min(static_cast<int>(curve.timing.size()),
                                             static_cast<int>((seconds + span) * Curve::kPerSecond) + 1);
                    float top = std::max(curve.most * 0.3f, 1e-4f);  // an easy part stays low
                    for (int i = first; i < end; ++i)
                        top = std::max(top, (curve.timing[i] + curve.visuals[i]) * 1.1f);
                    ImVec2 a, b;
                    for (int i = first; i < end; ++i) {
                        float const px0 = x0 + (x1 - x0) * ((i / Curve::kPerSecond - seconds) / span * 0.5f + 0.5f);
                        float const low = y1 - (y1 - y0) * curve.timing[i] / top;
                        ImVec2 const p{px0, low}, q{px0, low - (y1 - y0) * curve.visuals[i] / top};
                        if (i > first) {
                            quad(a, p, y1, y1, timingFill);
                            quad(b, q, a.y, p.y, seeingFill);
                            d.AddLine(b, q, accent, 2.5f * s);
                        }
                        a = p, b = q;
                    }
                } else {
                    double const seconds = pl->m_gameState.m_levelTime;
                    float top = 0.5f;
                    for (auto const& one : all)
                        if (std::abs(one.seconds - seconds) <= span)
                            top = std::max(top, one.difficulty * 1.15f);
                    auto const place = [&](Sample const& one) {
                        return ImVec2(x0 + (x1 - x0) * (static_cast<float>(one.seconds - seconds) / span * 0.5f + 0.5f),
                                      y1 - (y1 - y0) * std::min(one.difficulty / top, 1.f));
                    };
                    Sample const* last = nullptr;
                    for (auto const& one : all) {
                        if (std::abs(one.seconds - seconds) > span) {
                            last = nullptr;
                            continue;
                        }
                        if (last && one.seconds - last->seconds < 0.5f) {
                            ImVec2 const a = place(*last), b = place(one);
                            quad(a, b, y1, y1, seeingFill);
                            d.AddLine(a, b, accent, 3.f * s);
                        }
                        last = &one;
                    }
                }
                d.AddLine({x0, y1}, {x1, y1}, u32(ui::withAlpha(pal.muted, 0.35f)), 1.5f * s);
                d.AddLine({now, y0 - 4 * s}, {now, y1 + 6 * s}, IM_COL32(255, 255, 255, 235), 3.f * s);
                text(d, Font::Body, note, {x0, y + 179 * s}, muted, "-4 s", 0.5f);
                text(d, Font::Body, note, {now, y + 179 * s}, muted, "now", 0.5f);
                text(d, Font::Body, note, {x1, y + 179 * s}, muted, "+4 s", 0.5f);
            }
            {
                float const x0 = at(949), x1 = at(1069), x2 = at(1280);
                text(d, Font::Strong, px, {x0, y + 22 * s}, muted, "What makes it hard");
                std::vector<std::pair<char const*, float>> rows;
                if (measured) {
                    auto const a = against(level, static_cast<float>(tick / level.tps));
                    rows = {{"Timing", a.timing},   {"Comes late", a.late}, {"Covered", a.covered},
                            {"Blends in", a.blends}, {"Cluttered", a.clutter}, {"Dark, flashes", a.dark}};
                } else if (newest) {
                    rows = {{"Covered", 1.f - newest->visible}, {"Blends in", 1.f - newest->standsOut},
                            {"Cluttered", newest->clutter},     {"Dark", newest->dark},
                            {"Flashing", newest->flash}};
                }
                float ry = y + 50 * s;
                for (auto const& [name, value] : rows) {
                    text(d, Font::Body, px, {x0, ry}, ink, name);
                    float const my = ry + px * 0.55f, r = 6.f * s;
                    d.AddRectFilled({x1, my - r}, {x2, my + r}, u32(ui::withAlpha(pal.muted, 0.25f)), r);
                    d.AddRectFilled({x1, my - r}, {x1 + std::max((x2 - x1) * std::clamp(value, 0.f, 1.f), r * 2.f), my + r},
                                    accent, r);
                    ry += (rows.size() > 5 ? 25.f : 28.f) * s;
                }
            }
            float const x0 = at(1349), x1 = at(1768), y0 = y + 58 * s, y1 = y + 168 * s;
            if (!measured) {
                text(d, Font::Strong, px, {x0, y + 22 * s}, muted, "Total difficulty");
                text(d, Font::Body, px, {x0, y + 58 * s}, ink, "Not measured yet: load a macro of this");
                text(d, Font::Body, px, {x0, y + 84 * s}, ink, "level and press \"Measure this level\"");
                text(d, Font::Body, px, {x0, y + 110 * s}, ink, "on the Calculate page.");
                return;
            }
            text(d, Font::Strong, px, {x0, y + 22 * s}, muted, fmt::format("The whole level: {}", inWords(level.hours)));
            float const top = std::max(level.hours, 0.01f);
            ImVec2 a{x0, y1}, b{x0, y1}, here{x0, y1};
            for (size_t i = 0; i < level.clicks.size(); ++i) {
                auto const& c = level.clicks[i];
                float const cx = x0 + (x1 - x0) * std::clamp(c.seen.percent / 100.f, 0.f, 1.f);
                if (cx - a.x < 1.f && i + 1 < level.clicks.size())
                    continue;
                ImVec2 const p{cx, y1 - (y1 - y0) * c.plain / top}, q{cx, y1 - (y1 - y0) * c.hours / top};
                bool const past = c.tick <= tick;
                quad(a, p, y1, y1, past ? timingFill : u32(ui::withAlpha(pal.muted, 0.18f)));
                quad(b, q, a.y, p.y, past ? seeingFill : u32(ui::withAlpha(pal.muted, 0.3f)));
                d.AddLine(b, q, past ? accent : u32(ui::withAlpha(pal.muted, 0.6f)), 2.5f * s);
                a = p, b = q;
                if (past)
                    here = q;
            }
            here.x = std::max(here.x, x0 + (x1 - x0) * std::clamp(pl->getCurrentPercent() / 100.f, 0.f, 1.f));
            d.AddCircleFilled(here, 7.f * s, IM_COL32(255, 255, 255, 240), 20);
            for (int q = 25; q < 100; q += 25)
                text(d, Font::Body, note, {x0 + (x1 - x0) * q / 100.f, y + 179 * s}, muted, fmt::format("{}%", q), 0.5f);
        }

        // Along GD's progress bar, or where it would be: green where the level
        // is easy, red at its hardest.
        void bar(ImDrawList& d, float w, float h, PlayLayer* pl, Curve const& curve) {
            auto const win = CCDirector::get()->getWinSize();
            CCPoint a{win.width * 0.5f - 100.f, win.height - 12.f}, b{win.width * 0.5f + 100.f, win.height - 5.f};
            if (auto* gd = pl->m_progressBar; gd && gd->getParent() && gd->isVisible()) {
                auto const size = gd->getContentSize();
                a = gd->convertToWorldSpace({0.f, 0.f}), b = gd->convertToWorldSpace({size.width, size.height});
            }
            float const s = h / 1041.f, x0 = a.x * w / win.width, x1 = b.x * w / win.width;
            float const y = h - a.y * h / win.height + 3.f * s, tall = 7.f * s;
            auto const& pal = look().pal;
            d.AddRectFilled({x0 - 2.f * s, y - 2.f * s}, {x1 + 2.f * s, y + tall + 2.f * s}, IM_COL32(0, 0, 0, 150), 4.f * s);
            for (int i = 0; i < Curve::kParts; ++i) {
                float const hard = std::clamp(curve.timingAt[i] + curve.visualsAt[i], 0.f, 1.f);
                ImVec4 const &from = hard < 0.5f ? pal.good : pal.warn, &to = hard < 0.5f ? pal.warn : pal.bad;
                float const part = hard < 0.5f ? hard * 2.f : hard * 2.f - 1.f;
                auto const mix = [&](float p, float q) { return p + (q - p) * part; };
                ImVec4 const c{mix(from.x, to.x), mix(from.y, to.y), mix(from.z, to.z), 0.95f};
                d.AddRectFilled({x0 + (x1 - x0) * i / Curve::kParts, y}, {x0 + (x1 - x0) * (i + 1) / Curve::kParts + 0.6f, y + tall},
                                u32(c));
            }
        }

    } // namespace

    Overlay& Overlay::get() {
        static Overlay o;
        return o;
    }

    void Overlay::load() {
        auto* mod = Mod::get();
        outlines = mod->getSavedValue<bool>("visual_outlines", true);
        numbers = mod->getSavedValue<bool>("visual_numbers", true);
        panel = mod->getSavedValue<bool>("visual_panel", true);
        bar = mod->getSavedValue<bool>("visual_bar", false);
        Counter::get().setOn(mod->getSavedValue<bool>("visual_difficulty", false));
    }

    // Only the card calls it, and its switch can't be moved while Legit only
    // holds it off. While a level is measured it's on for that, whatever the
    // player had. So what's saved is always the player's own choice.
    void Overlay::save() const {
        auto* mod = Mod::get();
        mod->setSavedValue<bool>("visual_outlines", outlines);
        mod->setSavedValue<bool>("visual_numbers", numbers);
        mod->setSavedValue<bool>("visual_panel", panel);
        mod->setSavedValue<bool>("visual_bar", bar);
        if (!legit::on() && !Meter::get().playing())
            mod->setSavedValue<bool>("visual_difficulty", Counter::get().on());
    }

    void Overlay::release() {
        painter().release();
    }

    float Overlay::panelShare() const {
        return panel && Counter::get().looking() ? kPanelTop / 1041.f : 0.f;
    }

    void Overlay::draw(PlayLayer* pl) {
        auto& counter = Counter::get();
        auto& meter = Meter::get();
        bool const colors = bar && meter.of(pl) && !pl->m_isPlatformer, marks = counter.looking();
        if ((!marks && !colors) || !pl || !ImGui::GetCurrentContext() || !ImGui::GetIO().Fonts->TexID)
            return;
        GLint vp[4] = {0, 0, 0, 0};
        glGetIntegerv(GL_VIEWPORT, vp);
        float const w = static_cast<float>(vp[2]), h = static_cast<float>(vp[3]), s = h / 1041.f;
        if (w < 64.f || h < 64.f)
            return;
        auto const newest = counter.latest();

        static ImDrawList* list = nullptr;
        if (!list)
            list = IM_NEW(ImDrawList)(ImGui::GetDrawListSharedData());
        list->_Data = ImGui::GetDrawListSharedData();
        list->_ResetForNewFrame();
        list->PushTextureID(ImGui::GetIO().Fonts->TexID);
        list->PushClipRect({0.f, 0.f}, {w, h});

        if (marks && newest) {
            std::unordered_map<int32_t, uint16_t> group;
            for (auto const& [uid, i] : newest->of)
                group.emplace(uid, i);
            // Walls and floors are marked only when they're hard to see: every
            // one of them in an outline would hide the level.
            auto const marked = [&](Seen const& t) { return t.kind != Kind::Block || t.chance < 0.75f; };
            auto const color = [&](int32_t uid, Kind kind) -> uint32_t {
                if (kind == Kind::Icon)
                    return 0u;  // a number is enough
                auto const it = group.find(uid);
                if (it == group.end() || !marked(newest->things[it->second]))
                    return 0u;
                return u32(toneOf(newest->things[it->second].chance)) | 0xFF000000u;
            };
            static std::vector<eyes::OnScreen> seen;
            if (eyes::outlines(pl, color, outlines ? std::max(1.6f * s, 1.f) : 0.f, seen)) {
                struct Box {
                    float x0 = 9.f, y0 = 9.f, x1 = -9.f, y1 = -9.f;
                };
                std::vector<Box> boxes(newest->things.size());
                for (auto const& o : seen)
                    if (auto const it = group.find(o.uid); it != group.end()) {
                        auto& b = boxes[it->second];
                        b.x0 = std::min(b.x0, o.x0), b.x1 = std::max(b.x1, o.x1);
                        b.y0 = std::min(b.y0, o.y0), b.y1 = std::max(b.y1, o.y1);
                    }
                for (size_t i = 0; i < boxes.size(); ++i) {
                    auto const& b = boxes[i];
                    if (b.x1 <= b.x0 || b.x1 < 0.f || b.x0 > 1.f || b.y1 < 0.f || b.y0 > 1.f)
                        continue;
                    auto const& one = newest->things[i];
                    if (!marked(one))
                        continue;
                    ImVec4 const tone = toneOf(one.chance);
                    // The middle of what's on screen of it.
                    float const mx = (std::max(b.x0, 0.f) + std::min(b.x1, 1.f)) * 0.5f * w;
                    if (!outlines && one.kind != Kind::Icon) {
                        ImVec2 const mid{(b.x0 + b.x1) * 0.5f * w, (b.y0 + b.y1) * 0.5f * h};
                        float const r = std::min(std::hypot((b.x1 - b.x0) * w, (b.y1 - b.y0) * h) * 0.5f + 5.f * s, 0.2f * h);
                        list->AddCircle(mid, r, IM_COL32(0, 0, 0, 190), 48, 6.f * s);
                        list->AddCircle(mid, r, u32(tone), 48, 3.f * s);
                    }
                    if (numbers && one.kind != Kind::Block)
                        chip(*list, s, {mx, std::max(b.y0 * h - 20.f * s, 16.f * s)}, tone, one.chance);
                }
            }
        }
        if (colors)
            visual::bar(*list, w, h, pl, meter.curve());
        if (marks && panel)
            visual::panel(*list, w, h, counter, meter, pl, GucciEngine::get()->updater.getFrame());
        list->PopClipRect();
        list->PopTextureID();
        painter().draw(*list, w, h);
    }

} // namespace gucci::visual

$on_mod(Loaded) {
    gucci::visual::Overlay::get().load();
}
