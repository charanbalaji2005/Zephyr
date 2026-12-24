#pragma once
// zephyr-config / dotfile_theme.hpp
//
// Reads colors, appearance mode, and opacity from the user's OS and desktop
// dotfiles so Zephyr can adapt automatically without external scripts.
// Pure C++ (no Qt) so it is unit-testable and reusable.

#include "theme.hpp"

#include <optional>
#include <string>
#include <vector>

namespace zephyr::config {

struct DotfileTheme {
    bool found = false;
    std::string source;        // "aether", "pywal", "kitty", "ghostty"
    std::string source_path;   // primary file that supplied the palette
    Theme theme;
    std::optional<Rgb> accent;
    std::optional<Rgb> accent2;
    std::optional<Rgb> surface;
    std::optional<Rgb> surface_alt;
    std::optional<Rgb> border;
    std::optional<Rgb> muted;
    std::optional<int> opacity; // percent, 30..100
    std::optional<bool> dark;
};

// Parses a dotfile color/opacity configuration from explicit text helpers.
// Exposed for unit testing.
bool parse_aether_palette_json(const std::string& json, DotfileTheme& out);
bool parse_pywal_colors_json(const std::string& json, DotfileTheme& out);
bool parse_kitty_conf(const std::string& text, DotfileTheme& out);
bool parse_ghostty_conf(const std::string& text, DotfileTheme& out);

// Returns candidate dotfile paths that should be watched for live reloads.
std::vector<std::string> dotfile_theme_watch_paths(const std::string& home_override = "",
                                                   const std::string& xdg_config_override = "",
                                                   const std::string& xdg_cache_override = "");

// Loads the highest-priority dotfile theme found on disk, and fills opacity
// from terminal dotfile configs when available.
DotfileTheme load_dotfile_theme(const std::string& home_override = "",
                                const std::string& xdg_config_override = "",
                                const std::string& xdg_cache_override = "");

// Returns a short OS name from /etc/os-release (e.g. "Fedora Linux 45").
std::string detect_os_name();

// Returns the active desktop/compositor name from the environment
// (e.g. "Hyprland", "Sway", "GNOME", "KDE").
std::string detect_desktop_env();

} // namespace zephyr::config

