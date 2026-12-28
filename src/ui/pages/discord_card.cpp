// The Discord card on the Settings page (core/discord_status.hpp).

#include "ui/pages.hpp"
#include "ui/kit.hpp"
#include "ui/ui.hpp"

#include "core/discord_status.hpp"

#include <imgui.h>

namespace gucci::ui::pages {

    void discordCard() {
        // It would name the mod.
        if (!discord::available() || disguised())
            return;
        kit::BeginCard(
            "Discord",
            "Shows \"Playing GucciBot\" on your Discord profile, and what you're doing: recording, "
            "playing a macro, rendering.");
        bool on = discord::on();
        if (kit::SwitchRow("Show it on my profile",
                           "Off by default. Needs Discord's desktop app on this computer",
                           &on))
            discord::setOn(on);
        ImGui::BeginDisabled(!on);
        bool level = discord::showsLevel();
        if (kit::SwitchRow("Show the level's name", "Off, it only says what you're doing", &level))
            discord::setShowsLevel(level);
        ImGui::EndDisabled();
        if (on)
            kit::Hint(discord::connected()
                          ? "It's on your profile. If you don't see it, look at Activity Privacy "
                            "in Discord's own settings."
                          : "Waiting for Discord's desktop app. It can take a few seconds.");
        kit::EndCard();
    }

} // namespace gucci::ui::pages
