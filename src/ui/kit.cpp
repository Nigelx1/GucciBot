#include "ui/kit.hpp"
#include "hacks/legit.hpp"
#include "ui/layout.hpp"
#include "ui/probe.hpp"
#include "ui/search.hpp"
#include "ui/switch_keys.hpp"
#include "ui/state.hpp"
#include "ui/ui.hpp"

#include <imgui_internal.h>  // a disabled button's flags and alpha (Button)

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <string>
#include <unordered_map>
#include <vector>

namespace gucci::ui::kit {

    namespace {
        // LegitGates open around the rows being drawn (the depth of them
        // that are greying a cheat out).
        int g_legitDepth = 0;

        // Eased per-control values (a switch's knob position), by ImGui id.
        float ease(ImGuiID id, float target, float speed = 16.f) {
            static std::unordered_map<ImGuiID, float> s_values;
            auto [it, fresh] = s_values.try_emplace(id, target);
            float& v = it->second;
            if (fresh || !look().effects) {
                v = target;
                return v;
            }
            float const k = std::min(1.f, ImGui::GetIO().DeltaTime * speed);
            v += (target - v) * k;
            if (std::fabs(target - v) < 0.002f)
                v = target;
            return v;
        }

        struct RowFrame {
            ImVec2 start;       // screen position where the row began
            float labelBottom;  // screen y the label column reached
            std::string hint;   // still to be drawn, under both (beginRow's `below`)
            ImGuiWindow* window;  // what it's drawn in
            float want = 0.f;     // the widest of its controls that can't be narrower (needsWidth)
        };
        std::vector<RowFrame>& rowStack() {
            static std::vector<RowFrame> s;
            return s;
        }

        std::vector<ImVec2>& featureStack() {
            static std::vector<ImVec2> s;
            return s;
        }

        // GucciBot (2026-12-22): a control of the row being drawn that is cut
        // off when it has less than this: its words, for a button, a chip or a
        // label. beginRow puts the row's controls under its label then, from
        // the next frame on (past 1.40x Text size). A menu or a list opened in
        // the row has a width of its own, so what's in there doesn't count.
        void needsWidth(float w) {
            if (!rowStack().empty() && rowStack().back().window == ImGui::GetCurrentWindow())
                rowStack().back().want = std::max(rowStack().back().want, w);
        }

        // NextLineIfFull for what fills the rest of its line (a slider, a box,
        // a list): `buttons` of ImGui's - and + take their room first.
        void nextLineIfTight(int buttons = 0) {
            NextLineIfFull(100.f * look().roomScale() + static_cast<float>(buttons) *
                                                             (ImGui::GetFrameHeight() + ImGui::GetStyle().ItemInnerSpacing.x));
        }

        int growString(ImGuiInputTextCallbackData* data) {
            if (data->EventFlag == ImGuiInputTextFlags_CallbackResize) {
                auto* s = static_cast<std::string*>(data->UserData);
                s->resize(static_cast<size_t>(data->BufTextLen));
                data->Buf = s->data();
            }
            return 0;
        }

    } // namespace

    // ---- layout

    float Avail() {
        return std::max(1.f, ImGui::GetContentRegionAvail().x);
    }

    void BeginCard(const char* title, const char* caption) {
        auto const& pal = look().pal;
        // The Windows layout (ui/layout.hpp): a page's card in a window of
        // its own, the card itself drawn inside it as here.
        bool const own = layout::cardBegin(title);
        ImGui::PushID(title ? title : "card");
        ImGui::PushStyleColor(ImGuiCol_ChildBg, pal.surface);
        ImGui::PushStyleColor(ImGuiCol_Border, outline(pal));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(14.f, 11.f));
        ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, pal.radius + 3.f);
        ImGui::BeginChild("##card", ImVec2(0.f, 0.f),
                          ImGuiChildFlags_AutoResizeY | ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding,
                          ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
        ImGui::PopStyleVar(2);
        ImGui::PopStyleColor(2);
        if (probe::on())
            probe::card(title, caption);
        if (search::recording())
            search::card(title, caption);
        switchkeys::card(title);
        if (title && *title) {
            // In a window of its own the title bar says it.
            if (!own) {
                UseFont f(Font::Strong);
                ImGui::TextUnformatted(title);
            }
            if (caption && *caption) {
                UseFont f(Font::Small);
                ImGui::PushStyleColor(ImGuiCol_Text, pal.muted);
                ImGui::PushTextWrapPos(0.f);
                ImGui::TextUnformatted(caption);
                ImGui::PopTextWrapPos();
                ImGui::PopStyleColor();
            }
            ImGui::Dummy(ImVec2(0.f, 3.f));
        }
    }

    void EndCard() {
        // A scene's second line just inside the card's edge (SolarBot's gold),
        // where ImGui draws a child's border: clipped to what the page shows.
        if (auto const& edge = look().pal.cardEdge; edge.on) {
            ImGuiWindow* card = ImGui::GetCurrentWindow();
            ImVec2 const p0 = card->Pos;
            ImVec2 const p1(card->Pos.x + card->Size.x, card->Pos.y + card->Size.y);
            ImRect clip(p0, p1);
            if (card->ParentWindow)
                clip.ClipWith(card->ParentWindow->ClipRect);
            if (clip.Max.x > clip.Min.x && clip.Max.y > clip.Min.y) {
                card->DrawList->PushClipRect(clip.Min, clip.Max, false);
                card->DrawList->AddRect(ImVec2(p0.x + 1.f, p0.y + 1.f), ImVec2(p1.x - 1.f, p1.y - 1.f), u32(edge.inner),
                                        std::max(0.f, card->WindowRounding - 1.f), 0, 1.f);
                card->DrawList->PopClipRect();
            }
        }
        if (search::recording())
            search::endCard();
        ImGui::EndChild();
        if (probe::on())
            probe::endCard();
        ImGui::PopID();
        if (!layout::cardEnd())
            ImGui::Dummy(ImVec2(0.f, 3.f));
    }

    void Gap(float lines) {
        // Between cards in their own windows, nothing to space out.
        if (layout::atPageLevel())
            return;
        ImGui::Dummy(ImVec2(0.f, ImGui::GetTextLineHeight() * std::max(0.f, lines)));
    }

    void Divider() {
        if (layout::atPageLevel())
            return;
        ImVec2 const p = ImGui::GetCursorScreenPos();
        float const w = Avail();
        ImGui::GetWindowDrawList()->AddLine(ImVec2(p.x, p.y + 4.f), ImVec2(p.x + w, p.y + 4.f), u32(look().pal.line));
        ImGui::Dummy(ImVec2(w, 8.f));
    }

    void Section(const char* text) {
        probe::Text probed(probe::TextKind::Section, text, Tone::Accent);
        ImGui::Dummy(ImVec2(0.f, 2.f));
        UseFont f(Font::Small);
        ImGui::PushStyleColor(ImGuiCol_Text, look().pal.accent);
        ImGui::TextUnformatted(text);
        ImGui::PopStyleColor();
    }

    // GucciBot (2026-12-22): past 1.40x Text size a line of buttons, chips and
    // boxes can be wider than its card: what doesn't fit goes on to the next
    // line, under the first. At 1.40x and under it's cut off at the card's
    // edge, as it always was.
    void NextLineIfFull(float need) {
        if (look().roomScale() > 1.f && ImGui::GetCurrentWindow()->DC.IsSameLine && need > Avail() + 0.5f)
            ImGui::NewLine();
    }

    void Label(const char* text, Tone tone) {
        float const width = ImGui::CalcTextSize(text).x;
        needsWidth(width);
        NextLineIfFull(width);
        probe::Text probed(probe::TextKind::Label, text, tone);
        // Wider than all of its line past 1.40x Text size: it takes more.
        bool const wrap = look().roomScale() > 1.f && width > Avail() + 0.5f;
        ImGui::PushStyleColor(ImGuiCol_Text, look().tone(tone));
        if (wrap)
            ImGui::PushTextWrapPos(0.f);
        ImGui::TextUnformatted(text);
        if (wrap)
            ImGui::PopTextWrapPos();
        ImGui::PopStyleColor();
    }

    void Paragraph(const char* text, Tone tone) {
        probe::Text probed(probe::TextKind::Paragraph, text, tone);
        ImGui::PushStyleColor(ImGuiCol_Text, look().tone(tone));
        ImGui::PushTextWrapPos(0.f);
        ImGui::TextUnformatted(text);
        ImGui::PopTextWrapPos();
        ImGui::PopStyleColor();
    }

    void Hint(const char* text) {
        probe::Text probed(probe::TextKind::Hint, text, Tone::Muted);
        UseFont f(Font::Small);
        Paragraph(text, Tone::Muted);
    }

    void Note(const char* text, Tone tone) {
        if (!text || !*text)
            return;
        auto const& pal = look().pal;
        ImVec4 const edge = tone == Tone::Plain ? pal.line : look().tone(tone);
        UseFont f(Font::Small);
        float const width = Avail();
        ImVec2 const pad(10.f, 7.f);
        float const wrap = std::max(10.f, width - pad.x * 2.f - 3.f);
        ImVec2 const textSize = ImGui::CalcTextSize(text, nullptr, false, wrap);
        ImVec2 const a = ImGui::GetCursorScreenPos();
        ImVec2 const b(a.x + width, a.y + textSize.y + pad.y * 2.f);
        auto* dl = ImGui::GetWindowDrawList();
        dl->AddRectFilled(a, b, u32(pal.solidTints ? pal.tint : withAlpha(edge, 0.11f)), pal.radius);
        dl->AddRectFilled(a, ImVec2(a.x + 3.f, b.y), u32(edge), pal.radius, ImDrawFlags_RoundCornersLeft);
        dl->AddText(ImGui::GetFont(), ImGui::GetFontSize(), ImVec2(a.x + 3.f + pad.x, a.y + pad.y),
                    u32(tone == Tone::Muted ? pal.muted : pal.ink), text, nullptr, wrap);
        ImGui::Dummy(ImVec2(width, b.y - a.y));
        if (probe::on())
            probe::note(text, tone, a, b);
    }

    void Chip(const char* text, Tone tone) {
        UseFont f(Font::Small);
        auto const& pal = look().pal;
        ImVec4 c = look().tone(tone);
        ImVec2 const pad(7.f, 2.f);
        ImVec2 textSize = ImGui::CalcTextSize(text);
        float const round = (textSize.y + pad.y * 2.f) * 0.5f;
        needsWidth(textSize.x + pad.x * 2.f);
        NextLineIfFull(textSize.x + pad.x * 2.f);
        // Past 1.40x Text size one wider than its card (a theme's tag, a long
        // macro name, in a small window) takes more lines.
        float wrap = 0.f;
        if (look().roomScale() > 1.f && textSize.x + pad.x * 2.f > Avail() + 0.5f) {
            wrap = std::max(10.f, Avail() - pad.x * 2.f);
            textSize = ImGui::CalcTextSize(text, nullptr, false, wrap);
        }
        ImVec2 const size(textSize.x + pad.x * 2.f, textSize.y + pad.y * 2.f);
        ImVec2 const a = ImGui::GetCursorScreenPos();
        ImVec2 const b(a.x + size.x, a.y + size.y);
        auto* dl = ImGui::GetWindowDrawList();
        // A dark theme whose cards are darker than its backdrop (SolarBot's
        // brown on orange until 2026-11-02; now only a custom theme can be):
        // a tint of the tone over such a backdrop may not read (none reached
        // 3:1 on that orange), so the chip is a card-coloured pill in the
        // tone's outline, where the tones read at 4.5:1 and up. The other
        // themes keep the tint, but for a look whose tints go grey (the JMF
        // look's yellow over indigo), whose chips are filled with its solid
        // tint.
        // A good chip there (SAFE, PLAYING) is green as in JupiterBot's
        // mockup (Nigel, 2026-11-02: "green is ok"): its mint on a deep
        // teal pill (#7DF0B0 on #0C4440, 7.8:1), not good over the indigo.
        if (pal.solidTints && tone == Tone::Good) {
            c = ImVec4(0.490f, 0.941f, 0.690f, 1.f);  // #7DF0B0
            dl->AddRectFilled(a, b, u32(ImVec4(0.047f, 0.267f, 0.251f, 1.f)), round);  // #0C4440
        } else if (pal.solidTints) {
            dl->AddRectFilled(a, b, u32(pal.tint), round);
        } else if (!pal.light && luminance(pal.surface) < luminance(pal.backdrop)) {
            dl->AddRectFilled(a, b, u32(pal.surface), round);
            dl->AddRect(a, b, u32(withAlpha(c, 0.6f)), round);
        } else {
            dl->AddRectFilled(a, b, u32(withAlpha(c, 0.17f)), round);
        }
        dl->AddText(ImGui::GetFont(), ImGui::GetFontSize(), ImVec2(a.x + pad.x, a.y + pad.y), u32(c), text, nullptr, wrap);
        ImGui::Dummy(size);
        if (probe::on())
            probe::chip(text, tone, a, b);
    }

    void Quote(const char* text, const char* by) {
        if (!text || !*text)
            return;
        ImVec2 const top = ImGui::GetCursorScreenPos();
        ImGui::Indent(12.f);
        Paragraph(text, Tone::Plain);
        if (by && *by) {
            UseFont f(Font::Small);
            Label(by, Tone::Muted);
        }
        ImGui::Unindent(12.f);
        float const bottom = ImGui::GetItemRectMax().y;
        ImGui::GetWindowDrawList()->AddRectFilled(top, ImVec2(top.x + 3.f, bottom), u32(look().pal.accent), 1.5f);
    }

    void Progress(float fraction, const char* overlay) {
        ImGui::PushStyleColor(ImGuiCol_PlotHistogram, look().pal.accent);
        ImGui::PushStyleColor(ImGuiCol_FrameBg, look().pal.raised);
        ImGui::ProgressBar(std::clamp(fraction, 0.f, 1.f), ImVec2(Avail(), 0.f), overlay);
        if (probe::on())
            probe::progress(fraction, overlay);
        ImGui::PopStyleColor(2);
    }

    // `need`: the least room its control can do with.
    static void beginRow(const char* label, const char* hint, float need) {
        ImGui::PushID(label);
        float const avail = Avail();
        float const grow = look().roomScale();  // past 1.40x Text size, as the label grows
        float const labelWidth = std::clamp(avail * 0.44f, 110.f * grow, 300.f * grow);
        // GucciBot (2026-12-22): a page can be too narrow for the two side by
        // side then (a tablet, a small game window): the control goes under
        // its label. So it does when one of its buttons was cut off beside it
        // the frame before (needsWidth), and a row without a label takes the
        // whole line. Never at 1.40x and under.
        bool const narrow = grow > 1.f && labelWidth < ImGui::GetFontSize() * 8.f;
        if (grow > 1.f)
            need = std::max(need, ImGui::GetStateStorage()->GetFloat(ImGui::GetID("##want"), 0.f));
        bool const under = grow > 1.f && (avail - labelWidth < need || (narrow && !*label));
        bool const nameless = under && !*label;
        // Nor does its hint read well in a column a dozen letters wide: on a
        // narrow page a long one took three screens. It goes under the label
        // and the control then, as wide as the card (RowEnd).
        bool const below = narrow && !under;
        ImVec2 const start = ImGui::GetCursorScreenPos();
        float const startLocalX = ImGui::GetCursorPosX();

        ImGui::BeginGroup();
        ImGui::PushTextWrapPos(under ? 0.f : startLocalX + labelWidth - 12.f);
        if (!nameless)
            ImGui::AlignTextToFramePadding();
        // The search's index keeps the row's own hint, not Legit only's.
        if (search::recording())
            search::row(label, hint);
        switchkeys::row(label);
        if (g_legitDepth > 0)
            hint = legit::kReason;  // a cheat's row while Legit only is on
        if (probe::on())
            probe::row(label, hint);
        if (!nameless)
            ImGui::TextUnformatted(label);
        if (hint && *hint && !below) {
            UseFont f(Font::Small);
            ImGui::PushStyleColor(ImGuiCol_Text, look().pal.muted);
            probe::Quiet quiet;  // said after the row's controls instead
            ImGui::TextUnformatted(hint);
            ImGui::PopStyleColor();
        }
        ImGui::PopTextWrapPos();
        ImGui::EndGroup();
        bool const bare = nameless && !(hint && *hint);  // nothing above it
        float const labelBottom = bare ? start.y : ImGui::GetItemRectMax().y;

        ImGui::SetCursorScreenPos(bare    ? start
                                  : under ? ImVec2(start.x, labelBottom + ImGui::GetStyle().ItemInnerSpacing.y)
                                          : ImVec2(start.x + labelWidth, start.y));
        ImGui::BeginGroup();
        rowStack().push_back({start, labelBottom, below && hint ? hint : "", ImGui::GetCurrentWindow()});
    }

    void RowBegin(const char* label, const char* hint, float need) {
        beginRow(label, hint, need * look().roomScale());
    }

    // The last finished row's rectangle, label and control (RowTooltip): a
    // row ends in a zero-size Dummy, so ImGui::IsItemHovered() right after a
    // row never sees the mouse (2026-11-20: the sound sliders' tooltips never
    // showed).
    static ImVec2 g_lastRowMin, g_lastRowMax;

    void RowTooltip(const char* tip) {
        if (!tip || !*tip)
            return;
        if (ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows | ImGuiHoveredFlags_AllowWhenBlockedByActiveItem) &&
            ImGui::IsMouseHoveringRect(g_lastRowMin, g_lastRowMax))
            Tooltip("%s", tip);
    }

    void Tooltip(const char* fmt, ...) {
        va_list args;
        va_start(args, fmt);
        if (look().roomScale() > 1.f) {
            // Past 1.40x Text size a long one (Calculate's suggestion, 190
            // letters) ran far off a 1280-pixel screen: wrapped, as wide as
            // 35 letters' height or 90% of the screen. ImGui's own SetTooltip
            // with its own wrap, as BeginTooltipEx below is what it calls.
            if (ImGui::BeginTooltipEx(ImGuiTooltipFlags_OverridePrevious, ImGuiWindowFlags_None)) {
                float const fontPx = ImGui::GetFontSize();
                ImGui::PushTextWrapPos(
                    std::max(fontPx * 10.f, std::min(fontPx * 35.f, ImGui::GetIO().DisplaySize.x * 0.9f)));
                ImGui::TextV(fmt, args);
                ImGui::PopTextWrapPos();
                ImGui::EndTooltip();
            }
        } else {
            ImGui::SetTooltipV(fmt, args);
        }
        va_end(args);
    }

    void RowEnd() {
        ImGui::EndGroup();
        switchkeys::row(nullptr);
        if (probe::on())
            probe::endRow();
        float const controlBottom = ImGui::GetItemRectMax().y;
        float const controlRight = ImGui::GetItemRectMax().x;
        if (rowStack().empty()) {
            if (search::recording())
                search::endRow(ImGui::GetCursorScreenPos(), controlBottom);
            ImGui::PopID();
            return;
        }
        RowFrame const row = rowStack().back();
        rowStack().pop_back();
        if (look().roomScale() > 1.f)
            ImGui::GetStateStorage()->SetFloat(ImGui::GetID("##want"), row.want);
        float bottom = std::max(row.labelBottom, controlBottom);
        float right = controlRight;
        if (!row.hint.empty()) {
            ImGui::SetCursorScreenPos(ImVec2(row.start.x, bottom + ImGui::GetStyle().ItemInnerSpacing.y));
            UseFont f(Font::Small);
            ImGui::PushStyleColor(ImGuiCol_Text, look().pal.muted);
            ImGui::PushTextWrapPos(0.f);
            probe::Quiet quiet;  // said with the row (beginRow)
            ImGui::TextUnformatted(row.hint.c_str());
            ImGui::PopTextWrapPos();
            ImGui::PopStyleColor();
            bottom = ImGui::GetItemRectMax().y;
            right = std::max(right, ImGui::GetItemRectMax().x);
        }
        g_lastRowMin = row.start;
        g_lastRowMax = ImVec2(right, bottom);
        if (search::recording())
            search::endRow(row.start, bottom);
        ImGui::SetCursorScreenPos(ImVec2(row.start.x, bottom));
        ImGui::Dummy(ImVec2(0.f, 0.f));
        ImGui::PopID();
    }

    // ---- controls

    float SwitchWidth() {
        return std::round(std::round(ImGui::GetFrameHeight() * 0.78f) * 1.85f);
    }

    bool Switch(const char* id, bool* value) {
        float const frame = ImGui::GetFrameHeight();
        float const h = std::round(frame * 0.78f);
        float const w = SwitchWidth();
        NextLineIfFull(w);
        ImVec2 const p = ImGui::GetCursorScreenPos();
        bool clicked = ImGui::InvisibleButton(id, ImVec2(w, frame));
        // Its own hotkey, if the player gave it one (ui/switch_keys.hpp).
        if (switchkeys::pressedByKey(!*value))
            clicked = true;
        if (clicked)
            *value = !*value;
        if (probe::on())
            probe::toggle(*value);
        bool const hovered = ImGui::IsItemHovered();
        float const t = ease(ImGui::GetItemID(), *value ? 1.f : 0.f);
        // Greyed out while disabled (Legit only, kit::LegitGate), as ImGui's
        // own widgets are: its drawing faded by the disabled alpha.
        float const fade = (ImGui::GetCurrentContext()->CurrentItemFlags & ImGuiItemFlags_Disabled) != 0
                               ? ImGui::GetStyle().Alpha
                               : 1.f;

        auto const& pal = look().pal;
        ImVec2 const a(p.x, p.y + (frame - h) * 0.5f);
        ImVec2 const b(a.x + w, a.y + h);
        // Off, a track the white knob stands out on: a step past the controls
        // on a dark theme; on a light one that step is pale too, so the muted
        // text's colour instead.
        ImVec4 const off = pal.light ? mix(pal.raised, pal.muted, 0.55f) : mix(pal.raised, pal.line, 0.7f);
        ImVec4 track = mix(off, pal.accent, t);
        if (hovered)
            track = shade(track, 0.05f);
        auto* dl = ImGui::GetWindowDrawList();
        dl->AddRectFilled(a, b, u32(track, fade), h * 0.5f);
        float const r = h * 0.5f - 2.5f;
        ImVec2 const knob(a.x + h * 0.5f + t * (w - h), a.y + h * 0.5f);
        dl->AddCircleFilled(ImVec2(knob.x, knob.y + 0.8f), r, u32(ImVec4(0.f, 0.f, 0.f, 0.25f), fade));
        dl->AddCircleFilled(knob, r, u32(ImVec4(0.97f, 0.97f, 0.96f, 1.f), fade));
        if (pal.light)  // the knob's edge, so it keeps its shape over a pale accent too
            dl->AddCircle(knob, r, u32(pal.ink, 0.25f * fade), 0, 1.f);
        switchkeys::rightClick();
        return clicked;
    }

    bool Choice(const char* id, int* index, const char* const* options, int count) {
        if (count <= 0)
            return false;
        ImGui::PushID(id);
        auto const& pal = look().pal;
        float const frame = ImGui::GetFrameHeight();
        float const width = Avail();
        float const segment = width / static_cast<float>(count);
        float widest = 0.f;
        for (int i = 0; i < count; ++i)
            widest = std::max(widest, ImGui::CalcTextSize(options[i]).x);
        needsWidth((widest + 8.f) * static_cast<float>(count));
        ImVec2 const p = ImGui::GetCursorScreenPos();
        auto* dl = ImGui::GetWindowDrawList();
        // Faded while disabled, as Switch is.
        float const fade = (ImGui::GetCurrentContext()->CurrentItemFlags & ImGuiItemFlags_Disabled) != 0
                               ? ImGui::GetStyle().Alpha
                               : 1.f;
        dl->AddRectFilled(p, ImVec2(p.x + width, p.y + frame), u32(pal.raised, fade), pal.radius);

        bool changed = false;
        for (int i = 0; i < count; ++i) {
            ImGui::PushID(i);
            ImVec2 const a(p.x + segment * static_cast<float>(i), p.y);
            ImGui::SetCursorScreenPos(a);
            if (ImGui::InvisibleButton("##part", ImVec2(segment, frame)) && *index != i) {
                *index = i;
                changed = true;
            }
            bool const hovered = ImGui::IsItemHovered();
            bool const selected = *index == i;
            ImVec2 const in0(a.x + 2.f, a.y + 2.f);
            ImVec2 const in1(a.x + segment - 2.f, a.y + frame - 2.f);
            float const rounding = std::max(0.f, pal.radius - 1.f);
            if (selected)
                dl->AddRectFilled(in0, in1, u32(pal.accent, fade), rounding);
            else if (hovered)
                dl->AddRectFilled(in0, in1, u32(shade(pal.raised, 0.06f), fade), rounding);
            ImVec2 const textSize = ImGui::CalcTextSize(options[i]);
            ImVec2 const at(a.x + std::max(4.f, (segment - textSize.x) * 0.5f), a.y + (frame - textSize.y) * 0.5f);
            dl->PushClipRect(in0, in1, true);
            dl->AddText(at, u32(selected ? pal.onAccent : (hovered ? pal.ink : pal.muted), fade), options[i]);
            dl->PopClipRect();
            ImGui::PopID();
        }
        ImGui::SetCursorScreenPos(p);
        ImGui::Dummy(ImVec2(width, frame));
        if (probe::on())
            probe::choice(*index, options, count);
        ImGui::PopID();
        return changed;
    }

    bool Dropdown(const char* id, int* index, const char* const* options, int count) {
        nextLineIfTight();
        ImGui::PushID(id);
        ImGui::SetNextItemWidth(Avail());
        bool const changed = ImGui::Combo("##pick", index, options, count);
        if (probe::on())
            probe::dropdown(*index, options, count);
        ImGui::PopID();
        return changed;
    }

    bool Dropdown(const char* id, int* index, const std::vector<std::string>& options, const char* placeholder) {
        nextLineIfTight();
        ImGui::PushID(id);
        ImGui::SetNextItemWidth(Avail());
        bool const valid = *index >= 0 && *index < static_cast<int>(options.size());
        bool changed = false;
        // The preview is drawn inside BeginCombo, so the muted color is only
        // for it (ImGui allows a push before a Begin popped inside it).
        bool const hinting = !valid && placeholder;
        if (hinting)
            ImGui::PushStyleColor(ImGuiCol_Text, look().pal.muted);
        bool const open = ImGui::BeginCombo(
            "##pick", valid ? options[static_cast<size_t>(*index)].c_str() : (placeholder ? placeholder : ""));
        if (hinting)
            ImGui::PopStyleColor();
        if (open) {
            for (int i = 0; i < static_cast<int>(options.size()); ++i) {
                bool const selected = i == *index;
                if (ImGui::Selectable(options[static_cast<size_t>(i)].c_str(), selected) && !selected) {
                    *index = i;
                    changed = true;
                }
                if (selected)
                    ImGui::SetItemDefaultFocus();
            }
            ImGui::EndCombo();
        }
        if (probe::on())
            probe::dropdown(*index, options, placeholder);
        ImGui::PopID();
        return changed;
    }

    bool SliderFloat(const char* id, float* v, float lo, float hi, const char* fmt) {
        nextLineIfTight();
        ImGui::PushID(id);
        ImGui::SetNextItemWidth(Avail());
        bool const changed = ImGui::SliderFloat("##value", v, lo, hi, fmt);
        if (probe::on())
            probe::slider("##value", *v, lo, hi);
        ImGui::PopID();
        return changed;
    }

    bool SliderInt(const char* id, int* v, int lo, int hi, const char* fmt) {
        nextLineIfTight();
        ImGui::PushID(id);
        ImGui::SetNextItemWidth(Avail());
        bool const changed = ImGui::SliderInt("##value", v, lo, hi, fmt);
        if (probe::on())
            probe::slider("##value", *v, lo, hi);
        ImGui::PopID();
        return changed;
    }

    bool InputFloat(const char* id, float* v, float step, const char* fmt) {
        nextLineIfTight(2);
        ImGui::PushID(id);
        ImGui::SetNextItemWidth(Avail());
        bool const changed = ImGui::InputFloat("##value", v, step, step * 10.f, fmt);
        if (probe::on())
            probe::input("##value", static_cast<double>(*v));
        ImGui::PopID();
        return changed;
    }

    bool InputFloatCommit(const char* id, float* v, float step, const char* fmt) {
        nextLineIfTight(2);
        ImGui::PushID(id);
        ImGui::SetNextItemWidth(Avail());
        ImGuiStorage* store = ImGui::GetStateStorage();
        ImGuiID const pendingKey = ImGui::GetID("##pending");
        ImGuiID const hasKey = ImGui::GetID("##hasPending");
        float shown = *v;
        bool const edited = ImGui::InputFloat("##value", &shown, step, step * 10.f, fmt);
        // InputScalar's text box is "" under the label's ID (imgui_widgets.cpp).
        ImGui::PushID("##value");
        ImGuiID const boxId = ImGui::GetID("");
        ImGui::PopID();
        bool const typing = ImGui::GetActiveID() == boxId;
        bool changed = false;
        if (edited && typing) {
            // Mid-typing: hold it until the box lets go.
            store->SetFloat(pendingKey, shown);
            store->SetBool(hasKey, true);
        } else if (edited) {
            // A - or + step.
            store->SetBool(hasKey, false);
            *v = shown;
            changed = true;
        } else if (!typing && store->GetBool(hasKey, false)) {
            store->SetBool(hasKey, false);
            *v = store->GetFloat(pendingKey, *v);
            changed = true;
        }
        if (probe::on())
            probe::input("##value", static_cast<double>(*v));
        ImGui::PopID();
        return changed;
    }

    bool InputDouble(const char* id, double* v, double step, const char* fmt) {
        nextLineIfTight(2);
        ImGui::PushID(id);
        ImGui::SetNextItemWidth(Avail());
        bool const changed = ImGui::InputDouble("##value", v, step, step * 10.0, fmt);
        if (probe::on())
            probe::input("##value", *v);
        ImGui::PopID();
        return changed;
    }

    bool InputInt(const char* id, int* v, int step) {
        nextLineIfTight(2);
        ImGui::PushID(id);
        ImGui::SetNextItemWidth(Avail());
        bool const changed = ImGui::InputInt("##value", v, step, step * 10);
        if (probe::on())
            probe::input("##value", static_cast<int64_t>(*v));
        ImGui::PopID();
        return changed;
    }

    bool InputText(const char* id, char* buf, size_t size, const char* placeholder, ImGuiInputTextFlags flags) {
        nextLineIfTight();
        ImGui::PushID(id);
        ImGui::SetNextItemWidth(Avail());
        bool const changed = placeholder ? ImGui::InputTextWithHint("##text", placeholder, buf, size, flags)
                                         : ImGui::InputText("##text", buf, size, flags);
        if (probe::on())
            probe::input("##text", std::string(buf), placeholder);
        ImGui::PopID();
        return changed;
    }

    bool InputText(const char* id, std::string* s, const char* placeholder, ImGuiInputTextFlags flags, float width) {
        if (width > 0.f)
            NextLineIfFull(width);
        else
            nextLineIfTight();
        ImGui::PushID(id);
        ImGui::SetNextItemWidth(width > 0.f ? width : Avail());
        flags |= ImGuiInputTextFlags_CallbackResize;
        bool const changed = placeholder
                                 ? ImGui::InputTextWithHint("##text", placeholder, s->data(), s->capacity() + 1, flags,
                                                            growString, s)
                                 : ImGui::InputText("##text", s->data(), s->capacity() + 1, flags, growString, s);
        if (probe::on())
            probe::input("##text", *s, placeholder);
        ImGui::PopID();
        return changed;
    }

    bool Button(const char* label, Tone tone, float width) {
        auto const& pal = look().pal;
        ImVec4 base = pal.raised;
        ImVec4 text = pal.ink;
        switch (tone) {
            case Tone::Accent:
                base = pal.accent;
                text = pal.onAccent;
                break;
            case Tone::Good:
            case Tone::Warn:
            case Tone::Bad:
                // A tint of the tone, lighter on a light theme, where the text
                // over it is dark.
                base = mix(pal.raised, look().tone(tone), pal.light ? 0.20f : 0.38f);
                break;
            case Tone::Muted:
                // Quieter than a plain one, but not so grey that it looks
                // switched off (Nigel, 2026-12-25).
                text = mix(pal.muted, pal.ink, 0.6f);
                break;
            case Tone::Plain:
                break;
        }
        // Disabled under a look whose faded colours go grey (the JMF look:
        // its yellow Save, faded over indigo, was olive): the solid tint with
        // muted text, at full strength, rather than the button faded out. It
        // stays disabled.
        ImGuiContext const& g = *ImGui::GetCurrentContext();
        bool const solidOff = pal.solidTints && (g.CurrentItemFlags & ImGuiItemFlags_Disabled) != 0;
        if (solidOff) {
            base = pal.tint;
            text = mix(pal.muted, pal.tint, 0.35f);
            ImGui::PushStyleVar(ImGuiStyleVar_Alpha, g.DisabledAlphaBackup);
        }
        ImGui::PushStyleColor(ImGuiCol_Button, base);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, shade(base, 0.06f));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, shade(base, 0.12f));
        ImGui::PushStyleColor(ImGuiCol_Text, text);
        float const words = ImGui::CalcTextSize(label, nullptr, true).x + ImGui::GetStyle().FramePadding.x * 2.f;
        needsWidth(words);
        NextLineIfFull(width > 0.f ? width : words);
        bool const pressed = ImGui::Button(label, ImVec2(width < 0.f ? Avail() : width, 0.f));
        ImGui::PopStyleColor(4);
        if (solidOff)
            ImGui::PopStyleVar();
        if (probe::on())
            probe::button(label, tone);
        if (search::recording())
            search::button(label);
        return pressed;
    }

    bool Arrow(const char* id, ImGuiDir dir, const char* name) {
        NextLineIfFull(ImGui::GetFrameHeight());
        bool const pressed = ImGui::ArrowButton(id, dir);
        if (probe::on())
            probe::arrow(name);
        return pressed;
    }

    bool Color(const char* id, ImVec4* c, bool alpha) {
        ImGui::PushID(id);
        ImGuiColorEditFlags flags = ImGuiColorEditFlags_NoInputs | ImGuiColorEditFlags_NoLabel;
        flags |= alpha ? (ImGuiColorEditFlags_AlphaBar | ImGuiColorEditFlags_AlphaPreviewHalf) : ImGuiColorEditFlags_NoAlpha;
        bool const changed = ImGui::ColorEdit4("##colour", &c->x, flags);
        if (probe::on())
            probe::color(*c);
        ImGui::PopID();
        return changed;
    }

    bool Key(const char* id, int* keyCode) {
        ImGui::PushID(id);
        // The search's hidden index pass draws every page: a key just
        // captured is the live control's to report, not that copy's.
        bool changed = search::indexing() ? false : detail::takeCaptured(keyCode);
        search::Mute mute;  // its button isn't a button of its own
        if (search::recording())
            search::hotkey();
        bool const waiting = detail::captureTarget() == keyCode;
        if (waiting && !search::indexing())
            detail::captureShown();
        int const soFar = waiting ? detail::capturedSoFar() : 0;
        std::string const shown =
            !waiting ? keyName(*keyCode) : soFar ? keyName(soFar) + "..." : std::string("Press a key...");
        std::string const text = shown + "##key";
        float const wide = 140.f * look().roomScale();
        NextLineIfFull(wide);
        if (Button(text.c_str(), waiting ? Tone::Accent : Tone::Plain, std::min(Avail(), wide)))
            detail::setCaptureTarget(waiting ? nullptr : keyCode);
        if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) {
            if (waiting)
                detail::setCaptureTarget(nullptr);
            if (*keyCode != 0) {
                *keyCode = 0;
                changed = true;
            }
        }
        if (ImGui::IsItemHovered() && !waiting)
            Tooltip("Click, then press a key, or hold two or three together. Right-click, or click and press Esc, "
                    "to unbind.");
        if (probe::on())
            probe::key(shown, waiting);
        ImGui::PopID();
        return changed;
    }

    // ---- one-control rows

    bool SwitchRow(const char* label, const char* hint, bool* value) {
        beginRow(label, hint, SwitchWidth());
        bool const changed = Switch("##on", value);
        RowEnd();
        return changed;
    }

    bool ChoiceRow(const char* label, const char* hint, int* index, const char* const* options, int count) {
        RowBegin(label, hint);
        // Too narrow for every option's name in its part (a card's own
        // window in the Windows layout, a small screen): a dropdown instead.
        float widest = 0.f;
        for (int i = 0; i < count; ++i)
            widest = std::max(widest, ImGui::CalcTextSize(options[i]).x);
        bool const fits = count <= 0 || Avail() / static_cast<float>(count) >= widest + 8.f;
        bool const changed = fits ? Choice("##choice", index, options, count)
                                  : Dropdown("##choice", index, options, count);
        RowEnd();
        return changed;
    }

    bool DropdownRow(const char* label, const char* hint, int* index, const char* const* options, int count) {
        RowBegin(label, hint);
        bool const changed = Dropdown("##dropdown", index, options, count);
        RowEnd();
        return changed;
    }

    bool SliderRow(const char* label, const char* hint, float* v, float lo, float hi, const char* fmt) {
        RowBegin(label, hint);
        bool const changed = SliderFloat("##slider", v, lo, hi, fmt);
        RowEnd();
        return changed;
    }

    bool SliderRow(const char* label, const char* hint, int* v, int lo, int hi, const char* fmt) {
        RowBegin(label, hint);
        bool const changed = SliderInt("##slider", v, lo, hi, fmt);
        RowEnd();
        return changed;
    }

    bool KeyRow(const char* label, const char* hint, int* keyCode) {
        RowBegin(label, hint);
        bool const changed = Key("##key", keyCode);
        RowEnd();
        return changed;
    }

    bool ColorRow(const char* label, const char* hint, ImVec4* c, bool alpha) {
        RowBegin(label, hint);
        bool const changed = Color("##colour", c, alpha);
        RowEnd();
        return changed;
    }

    bool TextRow(const char* label, const char* hint, char* buf, size_t size, const char* placeholder) {
        RowBegin(label, hint);
        bool const changed = InputText("##text", buf, size, placeholder);
        RowEnd();
        return changed;
    }

    bool FeatureBegin(const char* label, const char* hint, bool* enabled, int* keyCode, bool* changed) {
        beginRow(label, hint, SwitchWidth());
        bool const flipped = Switch("##on", enabled);
        if (keyCode) {
            ImGui::SameLine(0.f, 12.f);
            // A right-click unbind is saved now, not when the menu closes (a
            // new key is saved as it is captured).
            if (Key("##key", keyCode))
                saveSettings();
        }
        RowEnd();
        if (changed)
            *changed = flipped;
        // The search's index pass opens the options of a switch that's off
        // too (drawn off screen; the switch isn't changed), so they're found.
        if (!*enabled && !search::indexing())
            return false;
        featureStack().push_back(ImGui::GetCursorScreenPos());
        switchkeys::feature(label);
        ImGui::Indent(16.f);
        if (probe::on())
            probe::feature(true);
        if (search::recording())
            search::featureBody(true);
        return true;
    }

    void FeatureEnd() {
        ImGui::Unindent(16.f);
        switchkeys::featureEnd();
        if (probe::on())
            probe::feature(false);
        if (search::recording())
            search::featureBody(false);
        if (featureStack().empty())
            return;
        ImVec2 const top = featureStack().back();
        featureStack().pop_back();
        float const bottom = ImGui::GetCursorScreenPos().y - ImGui::GetStyle().ItemSpacing.y;
        if (bottom > top.y)
            ImGui::GetWindowDrawList()->AddRectFilled(ImVec2(top.x + 4.f, top.y), ImVec2(top.x + 6.f, bottom),
                                                      u32(withAlpha(look().pal.accent, 0.45f)), 1.f);
    }

    void OpenConfirm(const char* id) {
        ImGui::OpenPopup(id);
    }

    int Confirm(const char* id, const char* title, const char* message, const char* confirmLabel, Tone tone,
                const char* cancelLabel) {
        int result = 0;
        // Past 1.40x Text size it grows with the text, as far as the screen.
        float const width = std::max(360.f, std::min(360.f * look().roomScale(), ImGui::GetIO().DisplaySize.x - 32.f));
        ImGui::SetNextWindowSize(ImVec2(width, 0.f), ImGuiCond_Always);
        if (ImGui::BeginPopupModal(id, nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize)) {
            {
                UseFont f(Font::Strong);
                ImGui::TextUnformatted(title);
            }
            Gap(0.3f);
            Paragraph(message);
            Gap(0.5f);
            float const half = (Avail() - ImGui::GetStyle().ItemSpacing.x) * 0.5f;
            if (Button(cancelLabel ? cancelLabel : "Cancel", Tone::Plain, half)) {
                result = -1;
                ImGui::CloseCurrentPopup();
            }
            ImGui::SameLine();
            if (Button(confirmLabel, tone, half)) {
                result = 1;
                ImGui::CloseCurrentPopup();
            }
            ImGui::EndPopup();
        }
        return result;
    }

    bool CheatFeatureBegin(const char* label, const char* hint, bool* enabled, int* keyCode, bool* changed) {
        LegitGate gate;
        return FeatureBegin(label, hint, enabled, keyCode, changed);
    }

    LegitGate::LegitGate(bool cheat) : m_on(cheat && gucci::legit::on()) {
        if (!m_on)
            return;
        ImGui::BeginDisabled();
        ++g_legitDepth;
    }

    LegitGate::~LegitGate() {
        if (!m_on)
            return;
        --g_legitDepth;
        ImGui::EndDisabled();
    }

} // namespace gucci::ui::kit
