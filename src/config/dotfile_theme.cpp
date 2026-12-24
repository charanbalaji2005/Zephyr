// zephyr-config / dotfile_theme.cpp
#include "dotfile_theme.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string_view>

namespace zephyr::config {

namespace {

std::string trim(std::string_view sv) {
    std::size_t a = 0;
    while (a < sv.size() && std::isspace(static_cast<unsigned char>(sv[a]))) ++a;
    std::size_t b = sv.size();
    while (b > a && std::isspace(static_cast<unsigned char>(sv[b - 1]))) --b;
    return std::string(sv.substr(a, b - a));
}

std::string read_file(const std::string& path) {
    std::ifstream in(path);
    if (!in) return {};
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

std::string env_or(const char* name, const std::string& fallback = {}) {
    const char* v = std::getenv(name);
    return (v && *v) ? std::string(v) : fallback;
}

std::string resolve_home(const std::string& override_val) {
    return override_val.empty() ? env_or("HOME") : override_val;
}

std::string resolve_xdg_config(const std::string& home, const std::string& override_val) {
    if (!override_val.empty()) return override_val;
    std::string xdg = env_or("XDG_CONFIG_HOME");
    if (!xdg.empty()) return xdg;
    return home.empty() ? std::string() : (home + "/.config");
}

std::string resolve_xdg_cache(const std::string& home, const std::string& override_val) {
    if (!override_val.empty()) return override_val;
    std::string xdg = env_or("XDG_CACHE_HOME");
    if (!xdg.empty()) return xdg;
    return home.empty() ? std::string() : (home + "/.cache");
}

bool is_dark_color(const Rgb& c) {
    // Perceived luminance (Rec. 709)
    const double lum = 0.2126 * c.r + 0.7152 * c.g + 0.0722 * c.b;
    return lum < 128.0;
}

std::optional<int> parse_opacity_value(const std::string& raw) {
    std::string s = trim(raw);
    if (s.empty()) return std::nullopt;
    char* end = nullptr;
    double v = std::strtod(s.c_str(), &end);
    if (!end || end == s.c_str() || !std::isfinite(v)) return std::nullopt;
    int pct = (v <= 1.0 && v >= 0.0) ? static_cast<int>(std::lround(v * 100.0))
                                     : static_cast<int>(std::lround(v));
    return std::clamp(pct, 30, 100);
}

// Extracts the string value of `"key": "value"` from a flat or nested JSON section.
// Sufficient for Aether palette.json and pywal colors.json without pulling in a parser.
std::optional<std::string> json_string_value(const std::string& json, const std::string& key,
                                             std::size_t search_from = 0) {
    const std::string needle = "\"" + key + "\"";
    std::size_t pos = json.find(needle, search_from);
    while (pos != std::string::npos) {
        std::size_t after = pos + needle.size();
        while (after < json.size() && std::isspace(static_cast<unsigned char>(json[after]))) ++after;
        if (after < json.size() && json[after] == ':') {
            ++after;
            while (after < json.size() && std::isspace(static_cast<unsigned char>(json[after]))) ++after;
            if (after < json.size() && json[after] == '"') {
                ++after;
                std::size_t end = json.find('"', after);
                if (end != std::string::npos) return json.substr(after, end - after);
            }
            return std::nullopt;
        }
        pos = json.find(needle, after);
    }
    return std::nullopt;
}

std::optional<Rgb> json_color(const std::string& json, const std::string& key, std::size_t from = 0) {
    auto s = json_string_value(json, key, from);
    if (!s) return std::nullopt;
    return parse_hex_color(*s);
}

std::string strip_quotes(std::string_view sv) {
    std::string s = trim(sv);
    if (s.size() >= 2 && ((s.front() == '"' && s.back() == '"') || (s.front() == '\'' && s.back() == '\''))) {
        return s.substr(1, s.size() - 2);
    }
    return s;
}

void finalize_theme(DotfileTheme& dt, const std::string& id, const std::string& name) {
    dt.theme.id = id;
    dt.theme.display_name = name;
    if (dt.dark.has_value()) {
        dt.theme.dark = *dt.dark;
    } else {
        dt.theme.dark = is_dark_color(dt.theme.background);
        dt.dark = dt.theme.dark;
    }
}

void fill_missing_ansi(Theme& t, const Theme& fallback) {
    for (std::size_t i = 0; i < 16; ++i) {
        if (t.ansi[i].r == 0 && t.ansi[i].g == 0 && t.ansi[i].b == 0 &&
            !(fallback.ansi[i].r == 0 && fallback.ansi[i].g == 0 && fallback.ansi[i].b == 0)) {
            t.ansi[i] = fallback.ansi[i];
        }
    }
}

} // namespace

bool parse_aether_palette_json(const std::string& json, DotfileTheme& out) {
    auto bg = json_color(json, "background");
    auto fg = json_color(json, "foreground");
    if (!fg) fg = json_color(json, "text");
    if (!bg || !fg) return false;

    const Theme& base = theme_or_default("zephyr-mocha", is_dark_color(*bg));
    DotfileTheme dt;
    dt.theme = base;
    dt.theme.background = *bg;
    dt.theme.foreground = *fg;
    if (auto c = json_color(json, "cursor")) dt.theme.cursor = *c;
    else if (auto a = json_color(json, "accent")) dt.theme.cursor = *a;
    if (auto a = json_color(json, "accent")) {
        dt.accent = *a;
        dt.theme.selection = *a;
    }
    if (auto a2 = json_color(json, "accent2")) dt.accent2 = *a2;
    if (auto s = json_color(json, "surface")) dt.surface = *s;
    if (auto s2 = json_color(json, "surface2")) {
        dt.surface_alt = *s2;
        dt.theme.selection = *s2;
    }
    if (auto b = json_color(json, "border")) dt.border = *b;
    if (auto m = json_color(json, "muted")) dt.muted = *m;
    if (auto mode = json_string_value(json, "mode")) {
        if (*mode == "dark") dt.dark = true;
        else if (*mode == "light") dt.dark = false;
    }
    for (int i = 0; i < 16; ++i) {
        if (auto c = json_color(json, "color" + std::to_string(i))) {
            dt.theme.ansi[static_cast<std::size_t>(i)] = *c;
        }
    }
    dt.found = true;
    dt.source = "aether";
    finalize_theme(dt, "dotfiles", "Follow OS & dotfiles (Aether)");
    out = std::move(dt);
    return true;
}

bool parse_pywal_colors_json(const std::string& json, DotfileTheme& out) {
    const std::size_t special_pos = json.find("\"special\"");
    const std::size_t colors_pos = json.find("\"colors\"");
    const std::size_t sfrom = special_pos == std::string::npos ? 0 : special_pos;
    const std::size_t cfrom = colors_pos == std::string::npos ? 0 : colors_pos;

    auto bg = json_color(json, "background", sfrom);
    auto fg = json_color(json, "foreground", sfrom);
    if (!bg || !fg) return false;

    const Theme& base = theme_or_default("zephyr-mocha", is_dark_color(*bg));
    DotfileTheme dt;
    dt.theme = base;
    dt.theme.background = *bg;
    dt.theme.foreground = *fg;
    if (auto c = json_color(json, "cursor", sfrom)) dt.theme.cursor = *c;
    if (auto op = json_string_value(json, "alpha")) {
        dt.opacity = parse_opacity_value(*op);
    }
    for (int i = 0; i < 16; ++i) {
        if (auto c = json_color(json, "color" + std::to_string(i), cfrom)) {
            dt.theme.ansi[static_cast<std::size_t>(i)] = *c;
        }
    }
    dt.accent = dt.theme.ansi[4];
    dt.accent2 = dt.theme.ansi[5];
    dt.muted = dt.theme.ansi[8];
    dt.theme.selection = dt.theme.ansi[8];
    dt.found = true;
    dt.source = "pywal";
    finalize_theme(dt, "dotfiles", "Follow OS & dotfiles (pywal)");
    out = std::move(dt);
    return true;
}

bool parse_kitty_conf(const std::string& text, DotfileTheme& out) {
    std::istringstream iss(text);
    std::string line;
    DotfileTheme dt;
    bool got_bg = false, got_fg = false;
    bool got_any_ansi = false;
    std::array<bool, 16> ansi_set{};

    while (std::getline(iss, line)) {
        std::string t = trim(line);
        if (t.empty() || t[0] == '#') continue;
        // Split on first whitespace run
        std::size_t sp = 0;
        while (sp < t.size() && !std::isspace(static_cast<unsigned char>(t[sp]))) ++sp;
        std::string key = t.substr(0, sp);
        std::string val = trim(t.substr(sp));
        if (key == "include") continue;

        if (key == "background_opacity") {
            if (auto op = parse_opacity_value(val)) dt.opacity = *op;
        } else if (key == "background") {
            if (auto c = parse_hex_color(val)) { dt.theme.background = *c; got_bg = true; }
        } else if (key == "foreground") {
            if (auto c = parse_hex_color(val)) { dt.theme.foreground = *c; got_fg = true; }
        } else if (key == "cursor") {
            if (auto c = parse_hex_color(val)) dt.theme.cursor = *c;
        } else if (key == "selection_background") {
            if (auto c = parse_hex_color(val)) dt.theme.selection = *c;
        } else if (key == "active_border_color") {
            if (auto c = parse_hex_color(val)) dt.accent = *c;
        } else if (key == "url_color") {
            if (auto c = parse_hex_color(val)) dt.accent2 = *c;
        } else if (key == "inactive_border_color") {
            if (auto c = parse_hex_color(val)) dt.border = *c;
        } else if (key == "inactive_tab_background") {
            if (auto c = parse_hex_color(val)) dt.surface = *c;
        } else if (key.rfind("color", 0) == 0 && key.size() > 5) {
            char* end = nullptr;
            long idx = std::strtol(key.c_str() + 5, &end, 10);
            if (end && *end == '\0' && idx >= 0 && idx < 16) {
                if (auto c = parse_hex_color(val)) {
                    dt.theme.ansi[static_cast<std::size_t>(idx)] = *c;
                    ansi_set[static_cast<std::size_t>(idx)] = true;
                    got_any_ansi = true;
                }
            }
        }
    }

    if (!got_bg || !got_fg) {
        if (dt.opacity.has_value()) {
            out.opacity = dt.opacity;
        }
        return false;
    }
    const Theme& base = theme_or_default("zephyr-mocha", is_dark_color(dt.theme.background));
    if (!got_any_ansi) dt.theme.ansi = base.ansi;
    else {
        for (std::size_t i = 0; i < 16; ++i) {
            if (!ansi_set[i]) dt.theme.ansi[i] = base.ansi[i];
        }
    }
    if (dt.theme.cursor == Rgb{} && dt.accent) dt.theme.cursor = *dt.accent;
    if (!dt.accent) dt.accent = dt.theme.ansi[4];
    if (!dt.accent2) dt.accent2 = dt.theme.ansi[5];
    if (!dt.muted) dt.muted = dt.theme.ansi[8];
    fill_missing_ansi(dt.theme, base);
    dt.found = true;
    dt.source = "kitty";
    finalize_theme(dt, "dotfiles", "Follow OS & dotfiles (Kitty)");
    out = std::move(dt);
    return true;
}

bool parse_ghostty_conf(const std::string& text, DotfileTheme& out) {
    std::istringstream iss(text);
    std::string line;
    DotfileTheme dt;
    bool got_bg = false, got_fg = false;
    std::array<bool, 16> ansi_set{};
    bool got_any_ansi = false;

    while (std::getline(iss, line)) {
        std::string t = trim(line);
        if (t.empty() || t[0] == '#') continue;
        std::size_t eq = t.find('=');
        if (eq == std::string::npos) continue;
        std::string key = trim(t.substr(0, eq));
        std::string val = strip_quotes(t.substr(eq + 1));

        if (key == "background-opacity") {
            if (auto op = parse_opacity_value(val)) dt.opacity = *op;
        } else if (key == "background") {
            if (auto c = parse_hex_color(val)) { dt.theme.background = *c; got_bg = true; }
        } else if (key == "foreground") {
            if (auto c = parse_hex_color(val)) { dt.theme.foreground = *c; got_fg = true; }
        } else if (key == "cursor-color") {
            if (auto c = parse_hex_color(val)) dt.theme.cursor = *c;
        } else if (key == "selection-background") {
            if (auto c = parse_hex_color(val)) dt.theme.selection = *c;
        } else if (key == "palette") {
            std::size_t inner_eq = val.find('=');
            if (inner_eq != std::string::npos) {
                std::string idx_s = trim(val.substr(0, inner_eq));
                std::string col_s = trim(val.substr(inner_eq + 1));
                char* end = nullptr;
                long idx = std::strtol(idx_s.c_str(), &end, 10);
                if (end && *end == '\0' && idx >= 0 && idx < 16) {
                    if (auto c = parse_hex_color(col_s)) {
                        dt.theme.ansi[static_cast<std::size_t>(idx)] = *c;
                        ansi_set[static_cast<std::size_t>(idx)] = true;
                        got_any_ansi = true;
                    }
                }
            }
        }
    }

    if (!got_bg || !got_fg) {
        if (dt.opacity.has_value()) {
            out.opacity = dt.opacity;
        }
        return false;
    }
    const Theme& base = theme_or_default("zephyr-mocha", is_dark_color(dt.theme.background));
    for (std::size_t i = 0; i < 16; ++i) {
        if (!got_any_ansi || !ansi_set[i]) dt.theme.ansi[i] = base.ansi[i];
    }
    dt.accent = dt.theme.ansi[4];
    dt.accent2 = dt.theme.ansi[5];
    dt.muted = dt.theme.ansi[8];
    dt.found = true;
    dt.source = "ghostty";
    finalize_theme(dt, "dotfiles", "Follow OS & dotfiles (Ghostty)");
    out = std::move(dt);
    return true;
}

std::vector<std::string> dotfile_theme_watch_paths(const std::string& home_override,
                                                   const std::string& xdg_config_override,
                                                   const std::string& xdg_cache_override) {
    const std::string home = resolve_home(home_override);
    const std::string cfg = resolve_xdg_config(home, xdg_config_override);
    const std::string cache = resolve_xdg_cache(home, xdg_cache_override);
    std::vector<std::string> paths;
    if (!cfg.empty()) {
        paths.push_back(cfg + "/aether-shell/classic/colors/palette.json");
        paths.push_back(cfg + "/aether-shell/classic/colors/wallust.json");
        paths.push_back(cfg + "/aether-shell/terminal/kitty-theme.conf");
        paths.push_back(cfg + "/aether-shell/terminal/kitty-local.conf");
        paths.push_back(cfg + "/aether-shell/terminal/ghostty-theme");
        paths.push_back(cfg + "/kitty/kitty.conf");
        paths.push_back(cfg + "/ghostty/config.ghostty");
    }
    if (!cache.empty()) {
        paths.push_back(cache + "/wal/colors.json");
    }
    return paths;
}

DotfileTheme load_dotfile_theme(const std::string& home_override,
                                const std::string& xdg_config_override,
                                const std::string& xdg_cache_override) {
    const std::string home = resolve_home(home_override);
    const std::string cfg = resolve_xdg_config(home, xdg_config_override);
    const std::string cache = resolve_xdg_cache(home, xdg_cache_override);

    DotfileTheme dt;

    // 1. Primary palette lookup (most specific / live-generated first).
    if (!cfg.empty()) {
        const std::string aether_json = cfg + "/aether-shell/classic/colors/palette.json";
        if (const std::string text = read_file(aether_json); !text.empty() && parse_aether_palette_json(text, dt)) {
            dt.source_path = aether_json;
        }
    }
    if (!dt.found && !cfg.empty()) {
        const std::string kitty_theme = cfg + "/aether-shell/terminal/kitty-theme.conf";
        if (const std::string text = read_file(kitty_theme); !text.empty() && parse_kitty_conf(text, dt)) {
            dt.source_path = kitty_theme;
        }
    }
    if (!dt.found && !cache.empty()) {
        const std::string wal_json = cache + "/wal/colors.json";
        if (const std::string text = read_file(wal_json); !text.empty() && parse_pywal_colors_json(text, dt)) {
            dt.source_path = wal_json;
        }
    }
    if (!dt.found && !cfg.empty()) {
        const std::string ghostty_theme = cfg + "/aether-shell/terminal/ghostty-theme";
        if (const std::string text = read_file(ghostty_theme); !text.empty() && parse_ghostty_conf(text, dt)) {
            dt.source_path = ghostty_theme;
        }
    }
    if (!dt.found && !cfg.empty()) {
        const std::string kitty_conf = cfg + "/kitty/kitty.conf";
        if (const std::string text = read_file(kitty_conf); !text.empty() && parse_kitty_conf(text, dt)) {
            dt.source_path = kitty_conf;
        }
    }
    if (!dt.found && !cfg.empty()) {
        const std::string ghostty_conf = cfg + "/ghostty/config.ghostty";
        if (const std::string text = read_file(ghostty_conf); !text.empty() && parse_ghostty_conf(text, dt)) {
            dt.source_path = ghostty_conf;
        }
    }

    // 2. Opacity lookup from terminal dotfiles if the palette file didn't include it.
    if (!dt.opacity.has_value() && !cfg.empty()) {
        const char* opacity_files[][2] = {
            {"/aether-shell/terminal/kitty-theme.conf", "kitty"},
            {"/aether-shell/terminal/kitty-local.conf", "kitty"},
            {"/kitty/kitty.conf", "kitty"},
            {"/ghostty/config.ghostty", "ghostty"},
        };
        for (const auto& entry : opacity_files) {
            const std::string path = cfg + entry[0];
            const std::string text = read_file(path);
            if (text.empty()) continue;
            DotfileTheme probe;
            if (std::string_view(entry[1]) == "kitty") parse_kitty_conf(text, probe);
            else parse_ghostty_conf(text, probe);
            if (probe.opacity.has_value()) {
                dt.opacity = probe.opacity;
                break;
            }
        }
    }

    return dt;
}

std::string detect_os_name() {
    std::string text = read_file("/etc/os-release");
    if (text.empty()) return "Linux";
    std::istringstream iss(text);
    std::string line, name;
    while (std::getline(iss, line)) {
        if (line.rfind("PRETTY_NAME=", 0) == 0) return strip_quotes(line.substr(12));
        if (line.rfind("NAME=", 0) == 0 && name.empty()) name = strip_quotes(line.substr(5));
    }
    return name.empty() ? "Linux" : name;
}

std::string detect_desktop_env() {
    if (!env_or("HYPRLAND_INSTANCE_SIGNATURE").empty()) return "Hyprland";
    if (!env_or("SWAYSOCK").empty()) return "Sway";
    if (!env_or("NIRI_SOCKET").empty()) return "Niri";
    std::string xdg = env_or("XDG_CURRENT_DESKTOP");
    if (!xdg.empty()) return xdg;
    std::string session = env_or("DESKTOP_SESSION");
    if (!session.empty()) return session;
    if (!env_or("WAYLAND_DISPLAY").empty()) return "Wayland";
    if (!env_or("DISPLAY").empty()) return "X11";
    return {};
}

} // namespace zephyr::config

