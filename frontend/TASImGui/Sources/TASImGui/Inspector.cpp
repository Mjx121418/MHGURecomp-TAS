#include "App.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <iomanip>
#include <locale>
#include <sstream>

namespace {
using Json = nlohmann::json;
const Json missing;

const Json &field(const Json &object, const char *key) {
    const auto found = object.find(key);
    return found == object.end() ? missing : *found;
}

std::string float_value(const Json &encoded) {
    if (!encoded.is_number_unsigned()) return "-";
    uint32_t bits = encoded.get<uint32_t>();
    float value;
    std::memcpy(&value, &bits, sizeof value);
    char result[32];
    std::snprintf(result, sizeof result, "%.2f", double(value));
    return result;
}

std::string mask(uint16_t value) {
    char text[9];
    std::snprintf(text, sizeof text, "0x%04X", unsigned(value));
    return text;
}

void text(const std::string &value) { tas_ui_text(value.c_str()); }
void note(const std::string &value) { tas_ui_note(value.c_str()); }

void metric(const char *label, const Json &object, const char *key) {
    const auto &item = field(object, key);
    if (!item.is_null()) text(std::string(label) + "   " + item.dump());
}

void rng(const char *label, const Json &words, const Json &draws) {
    if (!draws.is_null()) text(std::string(label) + " draws   " + draws.dump());
    if (!words.is_array()) return;
    std::string message;
    for (const auto &word : words) {
        char hex[10];
        std::snprintf(hex, sizeof hex, "%08X", word.get<uint32_t>());
        if (!message.empty()) message += ' ';
        message += hex;
    }
    note(message);
}

void entity(const Json &actor) {
    const auto &hp = field(actor, "hp_bits"), &max = field(actor, "max_hp");
    if (!hp.is_null()) text("HP   " + hp.dump() + (max.is_null() ? "" : " / " + max.dump()));
    metric("Zone", actor, "zone");
    metric("Action", actor, "action");
    metric("Action number", actor, "action_no");
    const auto &position = field(actor, "position_bits");
    if (position.is_array() && position.size() == 3)
        note("XYZ   " + float_value(position[0]) + ", " + float_value(position[1]) + ", " + float_value(position[2]));
}

void hunter(const Json &actor) {
    entity(actor);
    const auto &rate = field(actor, "motion_rate_bits");
    if (!rate.is_null()) text("Animation rate   " + float_value(rate));
    const auto &attack = field(actor, "melee_attack");
    if (attack.is_object()) {
        text("Melee attack #" + field(attack, "number").dump() + "   MV " + field(attack, "motion_value").dump());
        note("Opens in " + float_value(field(attack, "opens_in_bits")) +
             "   Active time " + float_value(field(attack, "active_time_bits")));
    }
    const auto &table = field(actor, "command_table");
    if (!table.is_object() || !table.value("active", false)) return;
    const auto label = "Command table #" + field(table, "table_id").dump();
    if (!tas_ui_section(label.c_str())) return;
    const auto &timing = field(table, "frame_step_bits");
    if (timing.is_array() && timing.size() == 2)
        text("Frame " + float_value(timing[0]) + "   Step " + float_value(timing[1]));
    const auto &delay = field(table, "delay_bits");
    if (!delay.is_null()) text("Delay   " + float_value(delay));
    const auto &entries = field(table, "entry_timing_bits"), &matched = field(table, "matched_entries");
    for (size_t i = 0; i < entries.size(); i++) {
        const auto &row = entries[i];
        if (!row.is_array() || row.size() != 3) continue;
        const bool latched = std::find(matched.begin(), matched.end(), Json(i)) != matched.end();
        text("Entry " + std::to_string(i) + (latched ? "   Latched" : ""));
        note("Pre " + float_value(row[0]) + "   Start " + float_value(row[1]) + "   End " + float_value(row[2]));
    }
}

void monster_combat(const Json &monster, const std::string &label) {
    const auto &stamina = field(monster, "stamina"), &cap = field(monster, "max_stamina");
    if (!stamina.is_null() && !cap.is_null()) text("Stamina   " + stamina.dump() + " / " + cap.dump());
    const auto &buildup = field(monster, "buildup");
    if (!buildup.is_array() || buildup.empty() || !tas_ui_section(("Status buildup##" + label).c_str())) return;
    for (const auto &status : buildup) {
        auto kind = status.value("kind", std::string());
        if (kind.empty()) continue;
        kind.front() = static_cast<char>(std::toupper(static_cast<unsigned char>(kind.front())));
        text(kind + "   " + field(status, "amount").dump() + " / " + field(status, "threshold").dump() +
             (status.value("active", false) ? "   Active" : ""));
    }
}

std::string profile_number(const Json &sample, const std::string &type, int precision) {
    if (sample.is_boolean()) return sample.get<bool>() ? "Yes" : "No";
    if (!sample.is_number()) return {};
    std::ostringstream formatted;
    formatted.imbue(std::locale::classic());
    formatted << std::fixed << std::setprecision(type == "integer" ? 0 : precision) << sample.get<double>();
    return formatted.str();
}

const Json &at_slot(const Json &slots, size_t index) {
    return slots.is_array() && index < slots.size() ? slots[index] : missing;
}

void profile_rows(const Json &actor, const Json &before, const std::shared_ptr<const Json> &groups) {
    const auto &values = field(actor, "profile_rows");
    if (!groups || !values.is_object()) return;
    const auto &lifetime = field(actor, "lifetime");
    const auto &previous = !lifetime.is_null() && lifetime == field(before, "lifetime") ?
                           field(before, "profile_rows") : missing;
    for (const auto &group : *groups) {
        const auto id = group.value("id", std::string{});
        const auto &current = field(values, id.c_str()), &old = field(previous, id.c_str());
        if (!current.is_object() || current.empty()) continue;
        note(group.value("label", std::string{}));
        for (const auto &row : field(group, "rows")) {
            const auto key = row.value("id", std::string{});
            const auto &samples = field(current, key.c_str()), &old_samples = field(old, key.c_str());
            const auto &sample = at_slot(samples, 0), &maximum = at_slot(samples, 1);
            if (sample.is_null()) continue;
            const int precision = std::clamp(row.value("precision", 2), 0, 6);
            const auto type = row.value("type", std::string{});
            auto message = row.value("label", std::string{}) + "   " + profile_number(sample, type, precision);
            if (!maximum.is_null()) message += " / " + profile_number(maximum, row.value("maxType", type), precision);
            const auto unit = row.value("unit", std::string{});
            if (!unit.empty()) message += " " + unit;
            const auto &prior = at_slot(old_samples, 0);
            if (row.value("delta", false) && sample.is_number() && prior.is_number()) {
                const double difference = sample.get<double>() - prior.get<double>();
                if (difference != 0)
                    message += std::string(" (") + (difference > 0 ? "+" : "") +
                               profile_number(Json(difference), type, precision) + ")";
            }
            text(message);
        }
    }
}

std::string display_label(std::string label, int index) {
    if (index < 0) return label;
    for (const auto &token : {std::string("{index}"), std::string("{slot}")}) {
        const auto replacement = std::to_string(index + (token == "{slot}"));
        for (size_t pos = 0; (pos = label.find(token, pos)) != std::string::npos; pos += replacement.size())
            label.replace(pos, token.size(), replacement);
    }
    return label;
}

class InspectorTree {
    const Json &types_;

    const Json &type(const Json &id) const {
        const Json *definition = &missing;
        const Json *index = &id;
        for (size_t i = 0; i < types_.size() && index->is_number_unsigned(); i++) {
            definition = &at_slot(types_, index->get<size_t>());
            index = &field(*definition, "target");
            if (index->is_null()) return *definition;
        }
        return missing;
    }

    Json presentation(const Json &definition, const Json &override) const {
        const auto &defaults = field(definition, "view");
        if (!defaults.is_object()) return override.is_object() ? override : Json::object();
        auto style = defaults;
        if (override.is_object()) style.update(override);
        return style;
    }

    // A list forwards numeric formatting to its direct scalar children.
    Json element_style(const Json &style) const {
        Json result = Json::object();
        for (const char *key : {"format", "precision"})
            if (style.contains(key)) result[key] = style[key];
        return result;
    }

    template<typename Visitor>
    void children(const Json &definition, const Json &style, const Json &sample, const Json &before,
                  int index, Visitor visit) const {
        const auto &element = field(definition, "element");
        if (!element.is_null() && sample.is_array()) {
            const auto &item = type(element);
            const auto fallback = element_style(style);
            const auto tracked = !field(definition, "track").is_null();
            for (size_t i = 0; i < sample.size(); i++) {
                const auto &value = sample[i], &old = at_slot(before, i);
                const auto &lifetime = field(value, "_lifetime");
                const bool same = !tracked || (!lifetime.is_null() && lifetime == field(old, "_lifetime"));
                const auto key = tracked && !lifetime.is_null() ?
                                 std::to_string(i) + "." + lifetime.dump() : std::to_string(i);
                visit(item, fallback, value, same ? old : missing, static_cast<int>(i), key);
            }
        } else {
            for (const auto &child : field(definition, "fields")) {
                const auto id = child.value("id", std::string{});
                visit(type(field(child, "type")), field(child, "view"), field(sample, id.c_str()),
                      field(before, id.c_str()), index, id);
            }
        }
    }

    std::string scalar(const Json &definition, const Json &style, const Json &sample, const Json &prior) const {
        if (style.value("format", std::string{}) == "hex32" && sample.is_number_unsigned()) {
            char hex[9];
            std::snprintf(hex, sizeof hex, "%08X", sample.get<unsigned>());
            return hex;
        }
        int precision = std::clamp(style.value("precision", 2), 0, 6);
        const auto kind = definition.value("scalar", std::string{});
        auto result = profile_number(sample, kind, precision);
        if (style.value("delta", false) && sample.is_number() && prior.is_number()) {
            const auto change = sample.get<double>() - prior.get<double>();
            if (change != 0) result += std::string(" (") + (change > 0 ? "+" : "") +
                                       profile_number(Json(change), kind, precision) + ")";
        }
        return result;
    }

    bool content(const Json &definition, const Json &override, const Json &sample, unsigned depth) const {
        if (definition.is_null() || sample.is_null() || depth >= 24) return false;
        const auto style = presentation(definition, override);
        if (style.value("layout", std::string{}) == "hidden") return false;
        if (style.contains("text") || style.contains("empty") || sample.is_primitive()) return true;
        bool any = false;
        children(definition, style, sample, missing, -1,
                 [&](const Json &item, const Json &hint, const Json &value, const Json &, int, const std::string &) {
            if (!any) any = content(item, hint, value, depth + 1);
        });
        return any;
    }

    std::string fragment(const Json &definition, const Json &override, const Json &sample, const Json &before,
                         int index, bool include_label, unsigned depth) const {
        if (definition.is_null() || sample.is_null() || depth >= 24) return {};
        const auto style = presentation(definition, override);
        if (style.value("layout", std::string{}) == "hidden") return {};
        std::string result;
        if (style.contains("text")) result = display_label(style.value("text", std::string{}), index);
        else if (sample.is_primitive()) result = scalar(definition, style, sample, before);
        else {
            const auto separator = style.value("separator", std::string(" "));
            children(definition, style, sample, before, index,
                     [&](const Json &item, const Json &hint, const Json &value, const Json &old, int slot, const std::string &) {
                const auto child = fragment(item, hint, value, old, slot, true, depth + 1);
                if (child.empty()) return;
                if (!result.empty()) result += separator;
                result += child;
            });
        }
        if (result.empty()) result = style.value("empty", std::string{});
        if (result.empty()) return {};
        result = style.value("prefix", std::string{}) + result + style.value("suffix", std::string{});
        const auto label = display_label(style.value("label", std::string{}), index);
        return include_label && !label.empty() ? label + " " + result : result;
    }

    void draw_node(const Json &definition, const Json &override, const Json &sample, const Json &before,
                   int index, const std::string &path, unsigned depth) const {
        if (!content(definition, override, sample, depth)) return;
        const auto style = presentation(definition, override);
        const auto layout = style.value("layout", std::string{});
        const auto label = display_label(style.value("label", std::string{}), index);
        if (layout == "inline" || style.contains("text") || sample.is_primitive()) {
            const auto value = fragment(definition, override, sample, before, index, false, depth);
            if (!value.empty()) text(label.empty() ? value : label + "   " + value);
            return;
        }
        if (layout == "section" && !label.empty()) {
            if (!tas_ui_inspector_section(label.c_str(), path.c_str(), style.value("open", true))) return;
        } else if (!label.empty()) note(label);
        bool any = false;
        children(definition, style, sample, before, index,
                 [&](const Json &item, const Json &hint, const Json &value, const Json &old, int slot, const std::string &id) {
            if (!content(item, hint, value, depth + 1)) return;
            any = true;
            draw_node(item, hint, value, old, slot, path + "." + id, depth + 1);
        });
        const auto empty = style.value("empty", std::string{});
        if (!any && !empty.empty()) note(empty);
    }

public:
    explicit InspectorTree(const Json &metadata) : types_(field(metadata, "types")) {}

    void draw(const Json &root, const Json &sample, const Json &before) const {
        draw_node(type(root), missing, sample, before, -1, "guest", 0);
    }
};

template<typename Axes>
void sticks(const Axes &axes) {
    std::string coordinates;
    for (int16_t axis : axes) {
        if (!coordinates.empty()) coordinates += ", ";
        coordinates += std::to_string(axis);
    }
    note(coordinates);
}
}

void draw_inspector(const tas::State &state, const nlohmann::json &previous) {
    tas_ui_heading("Inspector");
    const auto &data = state.inspection;
    if (!data.is_object()) {
        tas_ui_note("Checkpoint data will appear when the game starts.");
        return;
    }
    if (tas_ui_section("Input")) {
        text("Staged   " + mask(state.input.buttons));
        sticks(state.input.sticks);
        if (const auto &applied = state.applied_input) {
            text("Applied #" + std::to_string(applied->interval) + "   " + mask(applied->input.buttons));
            sticks(applied->input.sticks);
        }
    }
    if (state.inspector_tree) {
        const auto &sample = field(data, "profile_tree");
        if (sample.is_null()) tas_ui_note("Inspector data is unavailable at this checkpoint.");
        else InspectorTree(*state.inspector_tree).draw(field(*state.inspector_tree, "root"), sample, field(previous, "profile_tree"));
        const auto &draws = field(data, "rng_draws");
        if (draws.is_object() && tas_ui_section("RNG draws")) {
            metric("Game", draws, "game");
            metric("Global", draws, "global");
        }
        return;
    }
    if (tas_ui_section("Quest")) {
        metric("Town", data, "town");
        metric("Number", data, "quest_number");
        metric("Phase", data, "quest_phase");
        metric("Stage", data, "quest_stage");
    }
    if (tas_ui_section("Random state")) {
        const auto &draws = field(data, "rng_draws");
        rng("Game", field(data, "game_rng"), field(draws, "game"));
        rng("Global", field(data, "global_rng"), field(draws, "global"));
    }
    const auto &players = field(data, "players"), &slot = field(data, "local_slot");
    const auto &old_players = field(previous, "players");
    for (size_t i = 0; players.is_array() && i < players.size(); i++) {
        const auto &actor = players[i];
        if (!actor.is_object() || !actor.value("readable", false)) continue;
        const bool local = slot.is_number_unsigned() && slot.get<size_t>() == i;
        if (!local && !field(actor, "profile_rows").is_object()) continue;
        const auto label = local ? "Hunter" : "Hunter " + std::to_string(i + 1);
        if (!tas_ui_section(label.c_str())) continue;
        hunter(actor);
        profile_rows(actor, at_slot(old_players, i), state.inspector_groups);
    }
    if (tas_ui_section("Monsters")) {
        const auto &enemies = field(data, "enemies"), &old_enemies = field(previous, "enemies");
        bool any = false;
        for (size_t i = 0; enemies.is_array() && i < enemies.size(); i++) {
            const auto &monster = enemies[i];
            if (!monster.is_object() || !monster.value("readable", false)) continue;
            any = true;
            auto label = "Monster " + std::to_string(i + 1);
            if (!tas_ui_section(label.c_str())) continue;
            entity(monster);
            monster_combat(monster, label);
            profile_rows(monster, at_slot(old_enemies, i), state.inspector_groups);
            for (const auto &part : field(monster, "parts")) {
                const auto &sever = field(part, "sever_remaining");
                if (part.value("remaining", 0) == 0 && part.value("cycles", 0) == 0 && sever.is_null()) continue;
                note("Part " + field(part, "slot").dump() + "   Flinch " + field(part, "remaining").dump() +
                     "   Cycles " + field(part, "cycles").dump() + (sever.is_null() ? "" : "   Sever " + sever.dump()));
            }
        }
        if (!any) tas_ui_note("No active monsters.");
    }
}
