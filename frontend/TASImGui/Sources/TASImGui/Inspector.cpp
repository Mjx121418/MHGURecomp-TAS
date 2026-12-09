#include "App.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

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

void draw_inspector(const tas::State &state) {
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
    if (players.is_array() && slot.is_number_unsigned() && slot.get<size_t>() < players.size()) {
        const auto &actor = players[slot.get<size_t>()];
        if (actor.is_object() && actor.value("readable", false) && tas_ui_section("Hunter")) hunter(actor);
    }
    if (tas_ui_section("Monsters")) {
        const auto &enemies = field(data, "enemies");
        bool any = false;
        for (size_t i = 0; enemies.is_array() && i < enemies.size(); i++) {
            const auto &monster = enemies[i];
            if (!monster.is_object() || !monster.value("readable", false)) continue;
            any = true;
            auto label = "Monster " + std::to_string(i + 1);
            if (!tas_ui_section(label.c_str())) continue;
            entity(monster);
            for (const auto &part : field(monster, "parts")) {
                if (part.value("remaining", 0) == 0 && part.value("cycles", 0) == 0) continue;
                note("Part " + field(part, "slot").dump() + "   " + field(part, "remaining").dump() +
                     " remaining   " + field(part, "cycles").dump() + " cycles");
            }
        }
        if (!any) tas_ui_note("No active monsters.");
    }
}
