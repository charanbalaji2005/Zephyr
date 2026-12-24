// src/shell/line_editor.cpp
#include "line_editor.hpp"
#include "autosuggest_engine.hpp"
#include "../dev/git_intel.hpp"
#include "../dev/icon_provider.hpp"
#include "../core/icons/icon_registry.hpp"
#include "../core/icons/animated_glyph.hpp"
#include "../dev/command_palette.hpp"
#include "../dev/universal_search.hpp"
#include "../dev/rich_history.hpp"
#include "../core/vt/screen_buffer.hpp"
#include "../workspace/pane_tree.hpp"
#include "../core/art_gallery.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <iomanip>
#include <poll.h>
#include <pwd.h>
#include <sstream>
#include <sys/ioctl.h>
#include <termios.h>
#include <fstream>
#include <sys/ioctl.h>
#include <unistd.h>

namespace zephyr::shell {

namespace {

// ─── Raw Mode ───────────────────────────────────────────────────────────────

struct RawModeScope {
    struct termios original_termios;
    bool active = false;

    RawModeScope() {
        if (isatty(STDIN_FILENO)) {
            if (tcgetattr(STDIN_FILENO, &original_termios) == 0) {
                struct termios raw = original_termios;
                raw.c_lflag &= ~(ICANON | ECHO);
                raw.c_cc[VMIN] = 1;
                raw.c_cc[VTIME] = 0;
                if (tcsetattr(STDIN_FILENO, TCSANOW, &raw) == 0) {
                    active = true;
                }
            }
        }
    }

    ~RawModeScope() {
        if (active) {
            tcsetattr(STDIN_FILENO, TCSANOW, &original_termios);
        }
    }
};

struct BracketedPasteScope {
    std::ostream& out;
    bool active = false;

    BracketedPasteScope(std::ostream& os, bool enabled) : out(os), active(enabled) {
        if (active) {
            out << "\033[?2004h";
            out.flush();
        }
    }

    ~BracketedPasteScope() {
        if (active) {
            out << "\033[?2004l";
            out.flush();
        }
    }
};

bool has_pending_input(int fd, int timeout_ms) {
    struct pollfd pfd;
    pfd.fd = fd;
    pfd.events = POLLIN;
    pfd.revents = 0;
    return poll(&pfd, 1, timeout_ms) > 0 && (pfd.revents & POLLIN);
}

// ─── CWD Helpers ────────────────────────────────────────────────────────────

std::string format_cwd(const std::string& cwd) {
    std::string dir = cwd.empty() ? "~" : cwd;
    const char* home = std::getenv("HOME");
    if (home && dir.rfind(home, 0) == 0) {
        dir = "~" + dir.substr(std::strlen(home));
    }
    return dir;
}

static std::string detect_project_language(const std::string& dir) {
    std::string d = dir.empty() ? "." : dir;
    if (access((d + "/CMakeLists.txt").c_str(), F_OK) == 0 ||
        access((d + "/Makefile").c_str(), F_OK) == 0)       return " ";
    if (access((d + "/Cargo.toml").c_str(), F_OK) == 0)     return " ";
    if (access((d + "/pyproject.toml").c_str(), F_OK) == 0 ||
        access((d + "/requirements.txt").c_str(), F_OK) == 0 ||
        access((d + "/setup.py").c_str(), F_OK) == 0)       return " ";
    if (access((d + "/package.json").c_str(), F_OK) == 0 ||
        access((d + "/tsconfig.json").c_str(), F_OK) == 0)  return " ";
    if (access((d + "/go.mod").c_str(), F_OK) == 0)         return " ";
    if (access((d + "/pom.xml").c_str(), F_OK) == 0 ||
        access((d + "/build.gradle").c_str(), F_OK) == 0)   return " ";
    if (access((d + "/Dockerfile").c_str(), F_OK) == 0 ||
        access((d + "/compose.yaml").c_str(), F_OK) == 0)   return "󰡨 ";
    if (access((d + "/flake.nix").c_str(), F_OK) == 0)      return " ";
    return "";
}

// ─── Gradient / color helpers ─────────────────────────────────────────────────

// 64 bytes fits the worst case (three 11-char ints) without truncation.
static std::string fg_rgb(int r, int g, int b) {
    char buf[64];
    snprintf(buf, sizeof(buf), "\033[38;2;%d;%d;%dm", r, g, b);
    return buf;
}
static std::string bg_rgb(int r, int g, int b) {
    char buf[64];
    snprintf(buf, sizeof(buf), "\033[48;2;%d;%d;%dm", r, g, b);
    return buf;
}

// Renders prompt + user_input + dim ghost suffix in one line.
// cursor_pos is the position within user_input (0-based).
static void render_prompt_with_suggestion(
    std::ostream& out,
    const std::string& prompt,
    const std::string& user_input,
    const std::string& suggestion_suffix,
    int cursor_pos
) {
    out << "\r\033[K" << prompt << "\033[0m" << user_input;

    if (!suggestion_suffix.empty()) {
        // Dim ghost color: dark grey, dim attribute
        out << "\033[38;2;85;95;115;2m" << suggestion_suffix << "\033[0m";
    }

    int input_len = static_cast<int>(user_input.size());
    int back = input_len - cursor_pos;
    if (!suggestion_suffix.empty()) back += static_cast<int>(suggestion_suffix.size());
    if (back > 0) {
        out << "\033[" << back << "D";
    }
    out.flush();
}

// ─── Tab Completion Menu ─────────────────────────────────────────────────────

static int draw_completion_menu(
    std::ostream& out,
    const std::vector<std::string>& candidates,
    int max_show = 8
) {
    if (candidates.empty()) return 0;

    int show = std::min(static_cast<int>(candidates.size()), max_show);
    int lines = 0;

    out << "\r\n";
    lines++;

    if (candidates.size() == 1) {
        out << "\033[38;2;80;90;110m  " << candidates[0] << "\033[0m\r\n";
        lines++;
    } else {
        for (int i = 0; i < show; ++i) {
            out << "  " << candidates[i];
            if (i < show - 1) out << "   ";
            if ((i + 1) % 3 == 0 && i < show - 1) {
                out << "\r\n";
                lines++;
            }
        }
        if (candidates.size() > static_cast<size_t>(max_show)) {
            out << "  \033[38;2;100;110;130m(+" << (candidates.size() - max_show)
                << " more, press Tab again)\033[0m";
        }
        out << "\r\n";
        lines++;
    }

    out << "\033[" << lines << "A\r";
    out.flush();
    return lines;
}

static void clear_completion_menu(std::ostream& out, int lines_drawn) {
    if (lines_drawn <= 0) return;
    for (int i = 0; i < lines_drawn; ++i) {
        out << "\n\033[2K\r";
    }
    out << "\033[" << lines_drawn << "A\r";
    out.flush();
}

} // namespace

// ─── LineEditor Interface ─────────────────────────────────────────────────────

bool LineEditor::is_terminal_interactive() {
    return isatty(STDIN_FILENO) && isatty(STDOUT_FILENO);
}

namespace {

std::string detect_os_nerd_icon() {
    std::ifstream osrel("/etc/os-release");
    std::string line;
    while (std::getline(osrel, line)) {
        if (line.rfind("ID=", 0) == 0) {
            std::string id = line.substr(3);
            if (id.find("fedora") != std::string::npos) return "\uf30a ";
            if (id.find("arch") != std::string::npos) return "\uf303 ";
            if (id.find("ubuntu") != std::string::npos) return "\uf31b ";
            if (id.find("debian") != std::string::npos) return "\uf306 ";
            if (id.find("nixos") != std::string::npos) return "\uf313 ";
            if (id.find("opensuse") != std::string::npos) return "\uf314 ";
            break;
        }
    }
    return "\uf31a ";
}

std::string shorten_path_3(const std::string& dir) {
    if (dir.empty() || dir == "~" || dir == "/") return dir;
    std::vector<std::string> parts;
    std::istringstream ss(dir);
    std::string seg;
    while (std::getline(ss, seg, '/')) {
        if (!seg.empty()) parts.push_back(seg);
    }
    if (parts.size() <= 3) return dir;
    return ".../" + parts[parts.size() - 2] + "/" + parts.back();
}

int utf8_cols(const std::string& s) {
    int count = 0;
    for (unsigned char c : s) {
        if ((c & 0xC0) != 0x80) ++count;
    }
    return count;
}

} // namespace

std::string LineEditor::build_date_badge(const std::string& cwd, int last_exit, long long duration_sec) {
    std::string dir = shorten_path_3(format_cwd(cwd));

    // User & Host
    std::string user = "user";
    if (struct passwd* pw = getpwuid(geteuid()); pw && pw->pw_name) user = pw->pw_name;
    char hname[256] = "localhost";
    gethostname(hname, sizeof(hname));
    std::string host(hname);
    if (auto dot = host.find('.'); dot != std::string::npos) host = host.substr(0, dot);

    // Time HH:MM:SS
    std::time_t now_t = std::time(nullptr);
    std::tm* local_tm = std::localtime(&now_t);
    char time_buf[16];
    std::strftime(time_buf, sizeof(time_buf), "%H:%M:%S", local_tm);

    // Git context
    auto git_status = dev::GitIntel::inspect_directory(cwd.empty() ? "." : cwd);
    std::string git_text;
    bool git_dirty = false;
    if (git_status.is_git_repo && !git_status.branch_name.empty()) {
        git_text = git_status.branch_name;
        if (git_status.staged_count > 0) { git_text += "+"; git_dirty = true; }
        if (git_status.unstaged_count > 0 || git_status.untracked_count > 0) { git_text += "!"; git_dirty = true; }
    }

    // Nerd Font glyphs (enabled by default unless ZEPHYR_NERD=0)
    const char* nerd_env = std::getenv("ZEPHYR_NERD");
    bool nerd = (!nerd_env || std::string(nerd_env) != "0");
    std::string sep = nerd ? "\ue0b0" : "";
    std::string end_cap = nerd ? "\ue0b0" : "▌";
    std::string os_icon = nerd ? detect_os_nerd_icon() : "";
    std::string dir_icon = nerd ? "\uf07b " : "";
    std::string git_icon = nerd ? "\ue0a0 " : "⎇ ";

    // Catppuccin Mocha palette matching ZshIntegration
    const std::string c1 = fg_rgb(203, 166, 247);     // #cba6f7
    const std::string bg_c1 = bg_rgb(203, 166, 247);
    const std::string c2 = fg_rgb(137, 180, 250);     // #89b4fa
    const std::string bg_c2 = bg_rgb(137, 180, 250);
    const std::string c3 = git_dirty ? fg_rgb(249, 226, 175) : fg_rgb(166, 227, 161);
    const std::string bg_c3 = git_dirty ? bg_rgb(249, 226, 175) : bg_rgb(166, 227, 161);
    const std::string ok_fg = fg_rgb(166, 227, 161);  // #a6e3a1
    const std::string ink = fg_rgb(17, 17, 27);       // #11111b
    const std::string err = fg_rgb(243, 139, 168);    // #f38ba8
    const std::string warn = fg_rgb(249, 226, 175);   // #f9e2af
    const std::string line = fg_rgb(69, 71, 90);      // #45475a
    const std::string muted = fg_rgb(127, 132, 156);  // #7f849c

    std::ostringstream left;
    left << line << "╭─\033[0m"
         << c1 << "░▒▓"
         << bg_c1 << ink << "\033[1m " << os_icon << user << "@" << host << " \033[22m"
         << bg_c2 << c1 << sep << ink << " " << dir_icon << dir << " ";

    int left_cols = 2 + 3 + utf8_cols(os_icon) + utf8_cols(user) + 1 + utf8_cols(host) + 2
                    + utf8_cols(sep) + 1 + utf8_cols(dir_icon) + utf8_cols(dir) + 1;

    std::string last_fg = c2;
    if (!git_text.empty()) {
        left << bg_c3 << c2 << sep << ink << " " << git_icon << git_text << " ";
        left_cols += utf8_cols(sep) + 1 + utf8_cols(git_icon) + utf8_cols(git_text) + 1;
        last_fg = c3;
    }
    left << "\033[49m" << last_fg << end_cap << "\033[0m";
    left_cols += utf8_cols(end_cap);

    // Right status: ✔ / ✘ ec, optional duration, HH:MM:SS
    std::ostringstream right;
    int right_cols = 0;
    if (last_exit == 0) {
        right << ok_fg << "✔\033[0m";
        right_cols += 1;
    } else {
        std::string ec_s = std::to_string(last_exit);
        right << err << "✘ " << ec_s << "\033[0m";
        right_cols += 2 + static_cast<int>(ec_s.size());
    }
    if (duration_sec >= 2) {
        std::string dur;
        if (duration_sec >= 3600) {
            dur = std::to_string(duration_sec / 3600) + "h" + std::to_string((duration_sec % 3600) / 60) + "m";
        } else if (duration_sec >= 60) {
            dur = std::to_string(duration_sec / 60) + "m" + std::to_string(duration_sec % 60) + "s";
        } else {
            dur = std::to_string(duration_sec) + "s";
        }
        right << " " << warn << dur << "\033[0m";
        right_cols += 1 + static_cast<int>(dur.size());
    }
    right << " " << muted << time_buf << "\033[0m";
    right_cols += 1 + 8;

    int term_cols = 80;
    struct winsize ws{};
    if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == 0 && ws.ws_col > 0) {
        term_cols = ws.ws_col;
    }
    int fill = std::max(1, term_cols - left_cols - right_cols - 2);

    std::ostringstream ss;
    ss << left.str() << line;
    for (int i = 0; i < fill; ++i) ss << "─";
    ss << " \033[0m" << right.str();
    return ss.str();
}

std::string LineEditor::build_powerline_prompt(const std::string& /*cwd*/, int last_exit) {
    const std::string line = fg_rgb(69, 71, 90);
    const std::string arrow = (last_exit == 0) ? fg_rgb(203, 166, 247) : fg_rgb(243, 139, 168);
    return "\033[0m" + line + "╰─\033[0m" + arrow + "❯\033[0m ";
}

void LineEditor::draw_history_preview(
    std::ostream& out,
    const std::vector<std::string>& history,
    int selected_idx,
    int visible_count
) {
    if (history.empty()) return;

    out << "\n\033[2K\r\033[1;36m┌─── Command History Preview (↑/↓ to navigate, Enter to run, Esc to close) ───┐\033[0m";
    int total = static_cast<int>(history.size());
    int start = std::max(0, total - visible_count);

    for (int i = start; i < total; ++i) {
        bool is_selected = (i == selected_idx);
        std::string cmd = history[i];
        if (cmd.size() > 56) cmd = cmd.substr(0, 53) + "...";

        out << "\n\033[2K\r";
        if (is_selected) {
            out << "\033[1;33m  ▶ \033[48;2;40;44;52m\033[1;37m " << std::setw(2) << (i + 1)
                << "  " << cmd << " \033[0m";
        } else {
            out << "\033[38;2;120;130;150m    " << std::setw(2) << (i + 1)
                << "  " << cmd << "\033[0m";
        }
    }
    out << "\n\033[2K\r\033[1;36m└─────────────────────────────────────────────────────────────────────────────┘\033[0m";
    out.flush();
}

void LineEditor::clear_history_preview(std::ostream& out, int lines_drawn) {
    if (lines_drawn <= 0) return;
    for (int i = 0; i < lines_drawn; ++i) {
        out << "\n\033[2K\r";
    }
    out << "\033[" << lines_drawn << "A\r";
    out.flush();
}

std::string LineEditor::read_line(
    std::istream& in,
    std::ostream& out,
    const std::string& prompt,
    const std::vector<std::string>& history
) {
    if (!is_terminal_interactive()) {
        std::string line;
        if (std::getline(in, line)) {
            return line;
        }
        return "";
    }

    char cwd_buf[4096] = "";
    getcwd(cwd_buf, sizeof(cwd_buf));
    std::string cwd = cwd_buf;

    RawModeScope raw;
    BracketedPasteScope bracketed_paste(out, raw.active);
    std::string current_line;
    std::string original_line;
    std::string current_suggestion;
    int cursor_pos = 0;
    int history_idx = static_cast<int>(history.size());
    int completion_lines_drawn = 0;

    auto update_suggestion = [&]() {
        if (current_line.empty()) {
            current_suggestion = "";
            return;
        }
        current_suggestion = AutosuggestEngine::get_suggestion(current_line, history, cwd);
    };

    auto redraw = [&]() {
        if (completion_lines_drawn > 0) {
            clear_completion_menu(out, completion_lines_drawn);
            completion_lines_drawn = 0;
        }
        std::string suffix = AutosuggestEngine::get_suggestion_suffix(current_line, current_suggestion);
        render_prompt_with_suggestion(out, prompt, current_line, suffix, cursor_pos);
    };

    redraw();

    while (true) {
        char c = 0;
        if (read(STDIN_FILENO, &c, 1) <= 0) {
            break;
        }

        // Enter / Return
        if (c == '\n' || c == '\r') {
            out << "\r\033[K" << prompt << "\033[0m" << current_line << "\r\n";
            out.flush();
            return current_line;
        }

        // Ctrl+D (EOF on empty line)
        if (c == 4) {
            if (current_line.empty()) {
                out << "\r\n";
                out.flush();
                return "exit";
            }
            continue;
        }

        // Ctrl+C (Cancel)
        if (c == 3) {
            out << "^C\r\n";
            out.flush();
            return "";
        }

        // Ctrl+L (Clear screen)
        if (c == 12) {
            out << "\033[H\033[2J\033[3J";
            out.flush();
            redraw();
            continue;
        }

        // Tab (Completion)
        if (c == '\t') {
            auto comps = AutosuggestEngine::get_tab_completions_for_line(current_line, cwd);
            if (!comps.empty()) {
                if (comps.size() == 1) {
                    current_line = comps[0];
                    cursor_pos = static_cast<int>(current_line.size());
                    update_suggestion();
                    redraw();
                } else {
                    std::vector<std::string> formatted;
                    for (const auto& item : comps) {
                        bool is_dir = (!item.empty() && item.back() == '/');
                        std::string icon = dev::IconProvider::colored_icon_for_file(item, is_dir, false, ' ');
                        formatted.push_back(icon + item);
                    }
                    completion_lines_drawn = draw_completion_menu(out, formatted, 9);
                }
            }
            continue;
        }

        // Backspace / Delete
        if (c == 127 || c == 8) {
            if (cursor_pos > 0 && !current_line.empty()) {
                current_line.erase(cursor_pos - 1, 1);
                cursor_pos--;
                update_suggestion();
                redraw();
            }
            continue;
        }

        // Escape sequence (Arrow keys, Home, End, Ctrl+Arrow)
        if (c == 27) {
            if (!has_pending_input(STDIN_FILENO, 20)) {
                // Standalone Esc -> dismiss suggestion
                current_suggestion = "";
                redraw();
                continue;
            }

            char seq[5] = {0};
            if (read(STDIN_FILENO, &seq[0], 1) <= 0) continue;

            if (seq[0] == '[') {
                if (read(STDIN_FILENO, &seq[1], 1) <= 0) continue;

                // Up Arrow
                if (seq[1] == 'A') {
                    if (history_idx == static_cast<int>(history.size())) {
                        original_line = current_line;
                    }
                    if (history_idx > 0) {
                        history_idx--;
                        current_line = history[history_idx];
                        cursor_pos = static_cast<int>(current_line.size());
                        update_suggestion();
                        redraw();
                    }
                    continue;
                }

                // Down Arrow
                if (seq[1] == 'B') {
                    if (history_idx < static_cast<int>(history.size()) - 1) {
                        history_idx++;
                        current_line = history[history_idx];
                        cursor_pos = static_cast<int>(current_line.size());
                        update_suggestion();
                        redraw();
                    } else if (history_idx == static_cast<int>(history.size()) - 1) {
                        history_idx = static_cast<int>(history.size());
                        current_line = original_line;
                        cursor_pos = static_cast<int>(current_line.size());
                        update_suggestion();
                        redraw();
                    }
                    continue;
                }

                // Right Arrow -> Accept suggestion or move cursor
                if (seq[1] == 'C') {
                    if (cursor_pos == static_cast<int>(current_line.size()) && !current_suggestion.empty()) {
                        current_line = current_suggestion;
                        cursor_pos = static_cast<int>(current_line.size());
                        update_suggestion();
                        redraw();
                    } else if (cursor_pos < static_cast<int>(current_line.size())) {
                        cursor_pos++;
                        redraw();
                    }
                    continue;
                }

                // Left Arrow
                if (seq[1] == 'D') {
                    if (cursor_pos > 0) {
                        cursor_pos--;
                        redraw();
                    }
                    continue;
                }

                // Home
                if (seq[1] == 'H' || seq[1] == '1') {
                    cursor_pos = 0;
                    redraw();
                    continue;
                }

                // End -> Accept suggestion
                if (seq[1] == 'F' || seq[1] == '4') {
                    if (!current_suggestion.empty()) {
                        current_line = current_suggestion;
                    }
                    cursor_pos = static_cast<int>(current_line.size());
                    update_suggestion();
                    redraw();
                    continue;
                }

                // Bracketed paste: \033[200~ ... \033[201~
                if (seq[1] == '2') {
                    std::string tail;
                    char ch = 0;
                    while (tail.size() < 8 && read(STDIN_FILENO, &ch, 1) > 0) {
                        tail.push_back(ch);
                        if (static_cast<unsigned char>(ch) >= 0x40 && static_cast<unsigned char>(ch) <= 0x7E) {
                            break;
                        }
                    }
                    if (tail == "00~") {
                        std::string pasted;
                        constexpr char kEnd[] = "\033[201~";
                        constexpr std::size_t kEndLen = sizeof(kEnd) - 1;
                        while (read(STDIN_FILENO, &ch, 1) > 0) {
                            pasted.push_back(ch);
                            if (pasted.size() >= kEndLen &&
                                pasted.compare(pasted.size() - kEndLen, kEndLen, kEnd) == 0) {
                                pasted.resize(pasted.size() - kEndLen);
                                break;
                            }
                        }
                        // Strip trailing newlines and collapse internal newlines to single
                        // spaces so multi-line pastes stay on one line and never auto-run.
                        while (!pasted.empty() && (pasted.back() == '\n' || pasted.back() == '\r')) {
                            pasted.pop_back();
                        }
                        std::string sanitized;
                        sanitized.reserve(pasted.size());
                        bool prev_space = false;
                        for (std::size_t i = 0; i < pasted.size(); ++i) {
                            unsigned char uc = static_cast<unsigned char>(pasted[i]);
                            if (uc == '\r' || uc == '\n') {
                                if (uc == '\r' && i + 1 < pasted.size() && pasted[i + 1] == '\n') ++i;
                                if (!prev_space && !sanitized.empty()) {
                                    sanitized.push_back(' ');
                                    prev_space = true;
                                }
                                continue;
                            }
                            if (uc == '\t') {
                                sanitized.push_back(' ');
                                prev_space = true;
                                continue;
                            }
                            if (uc < 0x20 || uc == 0x7F) continue;
                            sanitized.push_back(static_cast<char>(uc));
                            prev_space = (uc == ' ');
                        }
                        if (!sanitized.empty()) {
                            current_line.insert(static_cast<std::size_t>(cursor_pos), sanitized);
                            cursor_pos += static_cast<int>(sanitized.size());
                            update_suggestion();
                            redraw();
                        }
                    }
                    continue;
                }

                // Ctrl+Right: \033[1;5C
                if (seq[1] == '1') {
                    char extra[3] = {0};
                    if (read(STDIN_FILENO, &extra[0], 1) > 0 && extra[0] == ';' &&
                        read(STDIN_FILENO, &extra[1], 1) > 0 && extra[1] == '5' &&
                        read(STDIN_FILENO, &extra[2], 1) > 0 && extra[2] == 'C') {
                        if (!current_suggestion.empty()) {
                            current_line = AutosuggestEngine::accept_next_word(current_line, current_suggestion);
                            cursor_pos = static_cast<int>(current_line.size());
                            update_suggestion();
                            redraw();
                        }
                    }
                    continue;
                }
            }
            continue;
        }

        // Printable Character
        if (static_cast<unsigned char>(c) >= 32) {
            current_line.insert(cursor_pos, 1, c);
            cursor_pos++;
            update_suggestion();
            redraw();
        }
    }

    return current_line;
}

} // namespace zephyr::shell
