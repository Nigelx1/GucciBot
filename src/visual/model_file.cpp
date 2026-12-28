#include "visual/model.hpp"

#include "core/geode_compat.hpp"
#include "tools/json_parse.hpp"

#include <Geode/Geode.hpp>
#include <Geode/utils/file.hpp>

#include <cmath>

using namespace geode::prelude;

namespace gucci::visual {
    namespace {

        Model read() {
            Model m;
            auto const path = Mod::get()->getSaveDir() / "visual_model.json";
            auto const text = geode::utils::file::readString(path);
            if (!text)
                return m;  // there usually is none
            auto parsed = gucci::jsonguard::parse(text.unwrap());
            if (!parsed.isOk() || !parsed.unwrap().isObject()) {
                log::warn("[difficulty] visual_model.json isn't JSON: the built-in numbers are used");
                return m;
            }
            auto const root = std::move(parsed).unwrap();
            int changed = 0;
            for (auto const& [name, at] : kModelNumbers)
                if (auto const v = root[name].asDouble(); v.isOk() && std::isfinite(v.unwrap()) && std::abs(v.unwrap()) < 1e6)
                    m.*at = static_cast<float>(v.unwrap()), ++changed;
            m.version = static_cast<int>(root["version"].asInt().unwrapOr(1000));
            m.name = root["name"].asString().unwrapOr("visual_model.json");
            log::info("[difficulty] {} number(s) from visual_model.json (\"{}\", version {})", changed, m.name, m.version);
            return m;
        }

    } // namespace

    Model const& model() {
        static Model const m = read();
        return m;
    }

} // namespace gucci::visual
