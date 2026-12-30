#pragma once
/* Pure helpers for the in-game Level Select and Cheats pages.
 *
 * Kept free of SDL and runtime dependencies so the PC host test can compile
 * and exercise the same navigation / persistence logic as the PS5 build. */
#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <string>
#include <vector>

namespace herc_menu {

/* ---------------------------------------------------------------- levels */
/* The packaged hercules.level-select launcher screen offers these ten start
 * choices (game numbers): normal start (game level 1) and levels 2,3,5..11.
 * Game level 0 (outside a run) and 4 (not startable) are deliberately absent;
 * the names are the launcher's real kStrings "levels.0".."levels.9" entries. */
struct LevelEntry {
    const char* value;      /* launcher.ini start_level / mod option "level" */
    const char* name_key;   /* hl_strings.h key of the disc level name */
};
inline const std::vector<LevelEntry>& levels() {
    static const std::vector<LevelEntry> v = {
        {"off", "levels.0"}, {"2", "levels.1"}, {"3", "levels.2"}, {"5", "levels.3"},
        {"6", "levels.4"},   {"7", "levels.5"}, {"8", "levels.6"}, {"9", "levels.7"},
        {"10", "levels.8"},  {"11", "levels.9"},
    };
    return v;
}
inline int level_count() { return (int)levels().size(); }
inline bool level_value_supported(const std::string& value) {
    for (const auto& e : levels())
        if (value == e.value) return true;
    return false;
}
inline int level_index(const std::string& value) {
    for (size_t i = 0; i < levels().size(); ++i)
        if (value == levels()[i].value || (value == "1" && i == 0)) return (int)i;
    return 0;
}
inline const char* level_value_at(int idx) {
    if (idx < 0 || idx >= level_count()) idx = 0;
    return levels()[(size_t)idx].value;
}
inline std::string level_name_key_at(int idx) {
    if (idx < 0 || idx >= level_count()) idx = 0;
    return levels()[(size_t)idx].name_key;
}
/* Game number written to mods/state.toml for hercules.level-select; "off" for
 * a normal New Game (the game starts at level 1). */
inline bool level_mod_target(const std::string& value, int* target) {
    if (value == "off" || value == "1" || value.empty()) { if (target) *target = -1; return false; }
    if (!level_value_supported(value)) { if (target) *target = -1; return false; }
    if (target) *target = std::atoi(value.c_str());
    return true;
}

/* Wrap a list cursor by delta d (usually -1/+1). */
inline int wrap_index(int cur, int count, int d) {
    if (count <= 0) return 0;
    int v = (cur + d) % count;
    if (v < 0) v += count;
    return v;
}

/* ------------------------------------------------- mods/state.toml editor */
namespace detail {
inline std::string trim(const std::string& s) {
    size_t a = 0, b = s.size();
    while (a < b && std::isspace((unsigned char)s[a])) ++a;
    while (b > a && std::isspace((unsigned char)s[b - 1])) --b;
    return s.substr(a, b - a);
}
inline bool is_table_header(const std::string& line) {
    return !line.empty() && line[0] == '[' && line.back() == ']';
}
inline bool is_array_table_header(const std::string& line) {
    return line.size() >= 4 && line.compare(0, 2, "[[") == 0 && line.compare(line.size() - 2, 2, "]]") == 0;
}
inline std::string table_name(const std::string& line) {
    if (is_array_table_header(line)) return trim(line.substr(2, line.size() - 4));
    if (is_table_header(line)) return trim(line.substr(1, line.size() - 2));
    return {};
}
/* Split "key = value"; returns false for blank/comment/header lines. */
inline bool key_value(const std::string& line, std::string* key, std::string* value) {
    const std::string t = trim(line);
    if (t.empty() || t[0] == '#' || t[0] == '[') return false;
    const size_t eq = t.find('=');
    if (eq == std::string::npos) return false;
    *key = trim(t.substr(0, eq));
    std::string v = trim(t.substr(eq + 1));
    /* Strip an unquoted trailing comment. */
    if (!v.empty() && v[0] != '"' && v[0] != '\'') {
        const size_t hash = v.find('#');
        if (hash != std::string::npos) v = trim(v.substr(0, hash));
    }
    *value = v;
    return true;
}
inline std::string unquote(std::string v) {
    v = trim(v);
    if (v.size() >= 2 && ((v.front() == '"' && v.back() == '"') || (v.front() == '\'' && v.back() == '\'')))
        v = v.substr(1, v.size() - 2);
    return v;
}
inline std::string quote(const std::string& v) {
    std::string o = "\"";
    for (char c : v) {
        if (c == '"' || c == '\\') o.push_back('\\');
        o.push_back(c);
    }
    o.push_back('"');
    return o;
}
struct FeatureBlock {
    size_t start = 0, end = 0;           /* [start, end) lines */
    size_t values_header = std::string::npos; /* index of [feature.values] */
    bool match = false;
};
/* Collect the [[feature]] blocks; a block runs until the next top-level table
 * header other than its own [feature.values] subtable. */
inline std::vector<std::string> split_lines(const std::string& text) {
    std::vector<std::string> lines;
    size_t pos = 0;
    while (pos <= text.size()) {
        size_t nl = text.find('\n', pos);
        if (nl == std::string::npos) { if (pos < text.size()) lines.push_back(text.substr(pos)); break; }
        lines.push_back(text.substr(pos, nl - pos));
        pos = nl + 1;
        if (pos == text.size()) break;
    }
    return lines;
}
inline std::string join_lines(const std::vector<std::string>& lines, bool trailing_newline) {
    std::string out;
    for (size_t i = 0; i < lines.size(); ++i) {
        out += lines[i];
        if (i + 1 < lines.size() || trailing_newline) out.push_back('\n');
    }
    return out;
}
inline FeatureBlock find_level_select(const std::vector<std::string>& lines) {
    FeatureBlock found;
    for (size_t i = 0; i < lines.size();) {
        const std::string t = trim(lines[i]);
        if (t != "[[feature]]") { ++i; continue; }
        FeatureBlock b; b.start = i;
        size_t j = i + 1;
        while (j < lines.size()) {
            const std::string tj = trim(lines[j]);
            if (!tj.empty() && tj[0] == '[') {
                if (table_name(tj) == "feature.values") { ++j; continue; }
                break;
            }
            ++j;
        }
        b.end = j;
        std::string pkg, fid;
        for (size_t k = b.start + 1; k < b.end; ++k) {
            const std::string tk = trim(lines[k]);
            if (!tk.empty() && tk[0] == '[') {
                if (table_name(tk) == "feature.values") b.values_header = k;
                break; /* keys after a subtable belong to that subtable */
            }
            std::string key, value;
            if (!key_value(lines[k], &key, &value)) continue;
            if (key == "package_id") pkg = unquote(value);
            else if (key == "id") fid = unquote(value);
        }
        if (pkg == "hercules.level-select" && fid == "level-select") {
            b.match = true;
            /* locate a possible [feature.values] subtable declared in the block */
            for (size_t k = b.start + 1; k < b.end; ++k) {
                const std::string tk = trim(lines[k]);
                if (!tk.empty() && tk[0] == '[' && table_name(tk) == "feature.values") {
                    b.values_header = k; break;
                }
            }
            return b;
        }
        i = b.end;
    }
    return found;
}
} // namespace detail

/* Read the packaged hercules.level-select feature from mods/state.toml.
 * Returns true when the [[feature]] block exists; *enabled gets its enabled
 * flag and *level its option string ("off" when absent). */
inline bool state_toml_read_level(const std::string& text, bool* enabled, std::string* level) {
    const auto lines = detail::split_lines(text);
    const auto b = detail::find_level_select(lines);
    if (!b.match) return false;
    bool en = false;
    std::string lv = "off";
    bool in_values = false;
    for (size_t k = b.start + 1; k < b.end; ++k) {
        const std::string tk = detail::trim(lines[k]);
        if (!tk.empty() && tk[0] == '[') { in_values = detail::table_name(tk) == "feature.values"; continue; }
        std::string key, value;
        if (!detail::key_value(lines[k], &key, &value)) continue;
        if (!in_values && key == "enabled") en = (detail::unquote(value) == "true");
        if (in_values && key == "level") lv = detail::unquote(value);
    }
    if (enabled) *enabled = en;
    if (level) *level = lv;
    return true;
}

/* Return a copy of mods/state.toml with ONLY the hercules.level-select
 * feature's enabled flag and level option changed. Every other line (HD,
 * widescreen, NTSC, other features and their values) is preserved verbatim. */
inline std::string state_toml_with_level(const std::string& text, bool enabled, const std::string& level,
                                         bool* changed = nullptr) {
    const bool trailing = !text.empty() && text.back() == '\n';
    std::vector<std::string> lines = detail::split_lines(text);
    /* split_lines drops a final empty line; keep CR out of the way */
    for (auto& l : lines) if (!l.empty() && l.back() == '\r') l.pop_back();
    const std::string enabled_line = std::string("enabled = ") + (enabled ? "true" : "false");
    const std::string level_line = "level = " + detail::quote(level);

    const auto b = detail::find_level_select(lines);
    if (b.match) {
        /* 1. enabled in the [[feature]] header (before [feature.values]) */
        size_t header_end = b.values_header != std::string::npos ? b.values_header : b.end;
        size_t enabled_at = std::string::npos, id_at = std::string::npos;
        for (size_t k = b.start + 1; k < header_end; ++k) {
            std::string key, value;
            if (!detail::key_value(lines[k], &key, &value)) continue;
            if (key == "enabled") enabled_at = k;
            if (key == "id") id_at = k;
        }
        if (enabled_at != std::string::npos) lines[enabled_at] = enabled_line;
        else lines.insert(lines.begin() + (long)(id_at != std::string::npos ? id_at + 1 : b.start + 1), enabled_line);

        /* recompute block end after possible insertion */
        const size_t shift = (enabled_at == std::string::npos) ? 1 : 0;
        size_t block_end = b.end + shift;
        size_t values_at = b.values_header != std::string::npos ? b.values_header + shift : std::string::npos;
        if (values_at != std::string::npos) {
            /* 2. level in [feature.values], before the next table header */
            size_t values_end = values_at + 1;
            while (values_end < block_end) {
                const std::string t = detail::trim(lines[values_end]);
                if (!t.empty() && t[0] == '[') break;
                ++values_end;
            }
            size_t level_at = std::string::npos;
            for (size_t k = values_at + 1; k < values_end; ++k) {
                std::string key, value;
                if (detail::key_value(lines[k], &key, &value) && key == "level") level_at = k;
            }
            if (level_at != std::string::npos) lines[level_at] = level_line;
            else lines.insert(lines.begin() + (long)(values_at + 1), level_line);
        } else {
            /* 3. append a [feature.values] subtable at the end of the block,
             *    before trailing blank lines that separate the next block */
            size_t ins = block_end;
            while (ins > b.start + 1 && detail::trim(lines[ins - 1]).empty()) --ins;
            std::vector<std::string> add;
            if (ins > 0 && !detail::trim(lines[ins - 1]).empty()) add.push_back("");
            add.push_back("[feature.values]");
            add.push_back(level_line);
            lines.insert(lines.begin() + (long)ins, add.begin(), add.end());
        }
    } else {
        /* Append a new feature block. */
        if (!lines.empty() && !detail::trim(lines.back()).empty()) lines.push_back("");
        lines.push_back("[[feature]]");
        lines.push_back("package_id = \"hercules.level-select\"");
        lines.push_back("id = \"level-select\"");
        lines.push_back(enabled_line);
        lines.push_back("");
        lines.push_back("[feature.values]");
        lines.push_back(level_line);
    }
    std::string out = detail::join_lines(lines, trailing || !text.empty() || !lines.empty());
    if (!out.empty() && out.back() != '\n') out.push_back('\n');
    if (changed) *changed = (out != text);
    return out;
}

/* ---------------------------------------------------------------- cheats */
enum class CheatKind { Toggle, Grant };

/* Backend callbacks; compiled=false when herc_cheats.h was not present at
 * build time, in which case every row renders disabled/pending. */
struct CheatBackend {
    bool compiled = false;
    int (*available)(int) = nullptr;   /* 1 = this build/version supports it */
    int (*enabled)(int) = nullptr;
    int (*set)(int, int) = nullptr;
    int (*grant)(int) = nullptr;
};

struct CheatResult {
    bool ok = false;
    bool pending = false;
    bool on = false;
    std::string state;      /* short right-aligned status label */
};

/* Status for display. A negative enabled() means the backend reports the
 * cheat as unavailable/pending. Grants stay "GRANTED" once accepted. */
inline CheatResult cheat_state(const CheatBackend& b, int id, CheatKind kind,
                               bool locally_granted, bool locally_pending) {
    CheatResult r;
    if (!b.compiled || !b.enabled) { r.pending = true; r.state = "PENDING"; return r; }
    if (b.available && !b.available(id)) { r.pending = true; r.state = "PENDING"; return r; }
    if (locally_pending) { r.pending = true; r.state = "PENDING"; return r; }
    const int e = b.enabled(id);
    if (e < 0) { r.pending = true; r.state = "PENDING"; return r; }
    if (kind == CheatKind::Grant) {
        r.ok = true;
        r.on = (e > 0) || locally_granted;
        r.state = e > 0 ? "QUEUED" : (locally_granted ? "GRANTED" : "PRESS X TO GRANT");
        return r;
    }
    r.ok = true;
    r.on = (e > 0);
    r.state = r.on ? "ON" : "OFF";
    return r;
}

inline CheatResult cheat_toggle(const CheatBackend& b, int id, bool want_on) {
    CheatResult r;
    if (!b.compiled || !b.set) { r.pending = true; r.state = "PENDING"; return r; }
    if (b.available && !b.available(id)) { r.pending = true; r.state = "PENDING"; return r; }
    const int rc = b.set(id, want_on ? 1 : 0);
    if (rc <= 0) { r.pending = true; r.state = "PENDING"; return r; }
    r.ok = true;
    r.on = want_on;
    if (b.enabled) {
        const int e = b.enabled(id);
        if (e < 0) { r.ok = false; r.pending = true; r.state = "PENDING"; return r; }
        r.on = e > 0;
    }
    r.state = r.on ? "ON" : "OFF";
    return r;
}

inline CheatResult cheat_grant(const CheatBackend& b, int id) {
    CheatResult r;
    if (!b.compiled || !b.grant) { r.pending = true; r.state = "PENDING"; return r; }
    if (b.available && !b.available(id)) { r.pending = true; r.state = "PENDING"; return r; }
    const int rc = b.grant(id);
    if (rc <= 0) { r.pending = true; r.state = "PENDING"; return r; }
    r.ok = true;
    r.on = true;
    r.state = "GRANTED";
    return r;
}

} // namespace herc_menu
