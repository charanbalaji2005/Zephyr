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
#include <cctype>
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
                // ISIG off: the shell ignores SIGINT, so Ctrl+C must reach
                // read_line() as a byte (3) instead of becoming a signal.
                raw.c_lflag &= ~(ICANON | ECHO | ISIG);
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

// ─── UTF-8 / cursor helpers (positions are byte offsets into the line) ──────

bool is_continuation(char c) { return (static_cast<unsigned char>(c) & 0xC0) == 0x80; }

int prev_char(const std::string& s, int pos) {
    if (pos <= 0) return 0;
    --pos;
    while (pos > 0 && is_continuation(s[pos])) --pos;
    return pos;
}

int next_char(const std::string& s, int pos) {
    const int n = static_cast<int>(s.size());
    if (pos >= n) return n;
    ++pos;
    while (pos < n && is_continuation(s[pos])) ++pos;
    return pos;
}

// Columns taken by the character starting at s[i]: wide for CJK and emoji.
int char_cols(const std::string& s, std::size_t i) {
    const auto b = [&](std::size_t k) { return i + k < s.size() ? static_cast<unsigned char>(s[i + k]) & 0x3Fu : 0u; };
    const unsigned char c = static_cast<unsigned char>(s[i]);
    unsigned cp = c;
    if (c >= 0xF0) cp = ((c & 0x07u) << 18) | (b(1) << 12) | (b(2) << 6) | b(3);
    else if (c >= 0xE0) cp = ((c & 0x0Fu) << 12) | (b(1) << 6) | b(2);
    else if (c >= 0xC0) cp = ((c & 0x1Fu) << 6) | b(1);
    if ((cp >= 0x0300 && cp <= 0x036F) || cp == 0x200D || (cp >= 0xFE00 && cp <= 0xFE0F)) return 0;
    const bool wide = (cp >= 0x1100 && cp <= 0x115F) || (cp >= 0x2E80 && cp <= 0xA4CF) ||
                      (cp >= 0xAC00 && cp <= 0xD7A3) || (cp >= 0xF900 && cp <= 0xFAFF) ||
                      (cp >= 0xFE30 && cp <= 0xFE6F) || (cp >= 0xFF00 && cp <= 0xFF60) ||
                      (cp >= 0x1F300 && cp <= 0x1F64F) || (cp >= 0x1F900 && cp <= 0x1F9FF) ||
                      (cp >= 0x20000 && cp <= 0x3FFFD);
    return wide ? 2 : 1;
}

int terminal_columns() {
    struct winsize ws{};
    if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == 0 && ws.ws_col > 0) return ws.ws_col;
    return 80;
}

// Columns of a prompt, ignoring its SGR color sequences.
int prompt_columns(const std::string& prompt) {
    int cols = 0;
    for (std::size_t i = 0; i < prompt.size();) {
        if (prompt[i] == '\033') {
            while (i < prompt.size() && prompt[i] != 'm') ++i;
            ++i;
            continue;
        }
        cols += char_cols(prompt, i);
        i = static_cast<std::size_t>(next_char(prompt, static_cast<int>(i)));
    }
    return cols;
}

// Draws prompt + input + ghost suggestion over as many rows as needed, for
// input containing newlines as well as input wider than the terminal, and
// remembers where the cursor is so the next draw starts from the top row.
class InputRenderer {
public:
    InputRenderer(std::ostream& out, const std::string& prompt)
        : out_(out), prompt_(prompt), indent_(prompt_columns(prompt)) {}

    void draw(const std::string& input, const std::string& suggestion, int cursor_pos) {
        const int cols = terminal_columns();
        std::string buf;
        if (cursor_row_ > 0) buf += "\033[" + std::to_string(cursor_row_) + "A";
        buf += "\r\033[J" + prompt_ + "\033[0m";

        int row = 0, col = indent_, cur_row = 0, cur_col = indent_;
        auto put = [&](const std::string& text, bool track_cursor) {
            for (std::size_t i = 0; i <= text.size();) {
                if (track_cursor && static_cast<int>(i) == cursor_pos) { cur_row = row; cur_col = col; }
                if (i == text.size()) break;
                const std::size_t n = static_cast<std::size_t>(next_char(text, static_cast<int>(i)));
                if (text[i] == '\n') {
                    // Continuation rows line up under the first one.
                    buf += "\r\n" + std::string(static_cast<std::size_t>(indent_), ' ');
                    ++row;
                    col = indent_;
                } else {
                    const bool tab = text[i] == '\t';
                    const int w = tab ? 1 : char_cols(text, i);
                    for (int k = 0; k < (tab ? 4 : 1); ++k) {
                        if (col + w > cols) { ++row; col = 0; } // the terminal wraps by itself
                        if (tab) buf += ' ';
                        else buf.append(text, i, n - i);
                        col += w;
                    }
                }
                i = n;
            }
        };
        put(input, true);
        if (!suggestion.empty()) {
            buf += "\033[38;2;85;95;115;2m";
            put(suggestion, false);
            buf += "\033[0m";
        }
        // A full last row leaves the wrap pending; force it so rows add up.
        if (col >= cols) { buf += "\r\n"; ++row; col = 0; }
        if (cur_col >= cols) { ++cur_row; cur_col = 0; }

        last_row_ = row;
        cursor_row_ = row;
        cursor_col_ = col;
        move_to(buf, cur_row, cur_col);
        out_ << buf;
        out_.flush();
    }

    // Leaves the cursor below the input, ready for command output.
    void finish(const std::string& input) {
        draw(input, "", static_cast<int>(input.size()));
        out_ << "\r\n";
        out_.flush();
        reset();
    }

    // Runs `draw_menu` with the cursor on the last input row; it must come
    // back to that row. The next draw() erases whatever it printed.
    template <typename Fn>
    void below(Fn draw_menu) {
        const int row = cursor_row_, col = cursor_col_;
        std::string buf;
        move_to(buf, last_row_, 0);
        out_ << buf;
        draw_menu();
        buf.clear();
        move_to(buf, row, col);
        out_ << buf;
        out_.flush();
    }

    void reset() { cursor_row_ = cursor_col_ = last_row_ = 0; }

private:
    void move_to(std::string& buf, int row, int col) {
        if (row < cursor_row_) buf += "\033[" + std::to_string(cursor_row_ - row) + "A";
        if (row > cursor_row_) buf += "\033[" + std::to_string(row - cursor_row_) + "B";
        buf += "\r";
        if (col > 0) buf += "\033[" + std::to_string(col) + "C";
        cursor_row_ = row;
        cursor_col_ = col;
    }

    std::ostream& out_;
    const std::string& prompt_;
    int indent_;
    int cursor_row_ = 0, cursor_col_ = 0, last_row_ = 0;
};

// Word characters for Ctrl+Left/Right; UTF-8 bytes count as letters.
bool is_word_char(char c) {
    return std::isalnum(static_cast<unsigned char>(c)) || c == '_' || (static_cast<unsigned char>(c) & 0x80);
}

std::string strip_colors(const std::string& s) {
    std::string out;
    for (std::size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '\033') { while (i < s.size() && s[i] != 'm') ++i; }
        else out.push_back(s[i]);
    }
    return out;
}

// ─── Escape sequences ─────────────────────────────────────────────────────────

struct EscapeSequence {
    std::string params;  // "1;5" in ESC [ 1 ; 5 D
    char final_byte = 0; // 'D'; 0 if the input ended early
    int number() const { return std::atoi(params.c_str()); }
    // Ctrl, Alt or any combination other than plain Shift: "word" movement.
    bool by_word() const {
        const auto semi = params.find(';');
        if (semi == std::string::npos) return false;
        const int mods = std::atoi(params.c_str() + semi + 1) - 1;
        return mods > 0 && (mods & (2 | 4)) != 0;
    }
};

// Reads the rest of a CSI sequence (after ESC [). Always consumes it up to its
// final byte, so an unsupported key can never leak characters into the line.
EscapeSequence read_csi() {
    EscapeSequence seq;
    char ch = 0;
    while (read(STDIN_FILENO, &ch, 1) > 0) {
        const unsigned char uc = static_cast<unsigned char>(ch);
        if (uc >= 0x40 && uc <= 0x7E) { seq.final_byte = ch; break; }
        if (seq.params.size() < 64) seq.params.push_back(ch);
    }
    return seq;
}

// Reads a bracketed paste up to its ESC [ 201 ~ terminator.
std::string read_paste() {
    static const std::string kEnd = "\033[201~";
    std::string text;
    char ch = 0;
    while (read(STDIN_FILENO, &ch, 1) > 0) {
        text.push_back(ch);
        if (text.size() >= kEnd.size() && text.compare(text.size() - kEnd.size(), kEnd.size(), kEnd) == 0) {
            text.resize(text.size() - kEnd.size());
            break;
        }
    }
    return text;
}

// ─── Tab Completion Menu ─────────────────────────────────────────────────────

static void draw_completion_menu(
    std::ostream& out,
    const std::vector<std::string>& candidates,
    int max_show = 8
) {
    if (candidates.empty()) return;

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

std::string LineEditor::normalize_paste(const std::string& raw) {
    std::string text;
    text.reserve(raw.size());
    for (std::size_t i = 0; i < raw.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(raw[i]);
        if (c == '\r') {
            text.push_back('\n');
            if (i + 1 < raw.size() && raw[i + 1] == '\n') ++i;
        } else if (c == 0xC2 && i + 1 < raw.size() && static_cast<unsigned char>(raw[i + 1]) == 0xA0) {
            text.push_back(' '); // web pages use no-break spaces for indentation
            ++i;
        } else if (c == '\n' || c == '\t' || (c >= 0x20 && c != 0x7F)) {
            text.push_back(raw[i]);
        }
    }
    while (!text.empty() && text.back() == '\n') text.pop_back();
    text.erase(0, std::min(text.find_first_not_of('\n'), text.size()));

    // Docs often show commands as "$ cmd": drop that prompt from each line.
    if (text.rfind("$ ", 0) == 0) {
        std::string stripped;
        for (std::size_t i = 0; i < text.size(); ++i) {
            if ((i == 0 || text[i - 1] == '\n') && text.compare(i, 2, "$ ") == 0) { ++i; continue; }
            stripped.push_back(text[i]);
        }
        text = std::move(stripped);
    }
    return text;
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
    InputRenderer renderer(out, prompt);

    auto update_suggestion = [&]() {
        if (current_line.empty() || current_line.find('\n') != std::string::npos) {
            current_suggestion = "";
            return;
        }
        current_suggestion = AutosuggestEngine::get_suggestion(current_line, history, cwd);
    };

    auto redraw = [&]() {
        std::string suffix = AutosuggestEngine::get_suggestion_suffix(current_line, current_suggestion);
        renderer.draw(current_line, suffix, cursor_pos);
    };

    auto word_left = [&]() {
        while (cursor_pos > 0 && !is_word_char(current_line[cursor_pos - 1])) --cursor_pos;
        while (cursor_pos > 0 && is_word_char(current_line[cursor_pos - 1])) --cursor_pos;
    };
    auto word_right = [&]() {
        const int n = static_cast<int>(current_line.size());
        while (cursor_pos < n && !is_word_char(current_line[cursor_pos])) ++cursor_pos;
        while (cursor_pos < n && is_word_char(current_line[cursor_pos])) ++cursor_pos;
    };

    redraw();

    while (true) {
        char c = 0;
        if (read(STDIN_FILENO, &c, 1) <= 0) {
            break;
        }

        // Enter / Return
        if (c == '\n' || c == '\r') {
            renderer.finish(current_line);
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
            renderer.draw(current_line, "", static_cast<int>(current_line.size()));
            out << "^C\r\n";
            out.flush();
            return "";
        }

        // Ctrl+L (Clear screen)
        if (c == 12) {
            out << "\033[H\033[2J\033[3J";
            out.flush();
            renderer.reset();
            redraw();
            continue;
        }

        // Tab (Completion)
        if (c == '\t') {
            auto comps = AutosuggestEngine::get_tab_completions_for_line(current_line, cwd);
            if (!comps.empty()) {
                if (comps.size() == 1) {
                    // Candidates are decorated for display ("<color><icon> name");
                    // the name starts where the typed word does.
                    const auto word_at = current_line.find_last_of(" \t\n") + 1; // npos + 1 == 0
                    const std::string word = current_line.substr(word_at);
                    const std::string name = strip_colors(comps[0]);
                    const auto name_at = name.find(word);
                    if (word.empty() || name_at == std::string::npos) continue;
                    current_line.replace(word_at, std::string::npos, name.substr(name_at));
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
                    renderer.below([&]() { draw_completion_menu(out, formatted, 9); });
                }
            }
            continue;
        }

        // Backspace / Delete
        if (c == 127 || c == 8) {
            if (cursor_pos > 0 && !current_line.empty()) {
                const int from = prev_char(current_line, cursor_pos);
                current_line.erase(from, cursor_pos - from);
                cursor_pos = from;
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

            char kind = 0;
            if (read(STDIN_FILENO, &kind, 1) <= 0) continue;
            EscapeSequence seq;
            if (kind == '[') {
                seq = read_csi();
            } else if (kind == 'O') { // application cursor keys: ESC O A
                if (read(STDIN_FILENO, &seq.final_byte, 1) <= 0) continue;
            } else {
                if (kind == 'b') { word_left(); redraw(); }  // Alt+B
                if (kind == 'f') { word_right(); redraw(); } // Alt+F
                continue;
            }

            // Home/End/Delete also come in the "number ~" form.
            char key = seq.final_byte;
            if (key == '~') {
                switch (seq.number()) {
                    case 1: case 7: key = 'H'; break;
                    case 4: case 8: key = 'F'; break;
                    case 200: key = 'p'; break; // bracketed paste
                    case 3: key = 'x'; break;   // Delete
                    default: break;
                }
            } else if (key == 'p' || key == 'x') {
                continue; // real sequences with these finals are not keys
            }

            const int line_end = static_cast<int>(current_line.size());
            switch (key) {
                case 'A': // Up: older history
                    if (history_idx > 0) {
                        if (history_idx == static_cast<int>(history.size())) original_line = current_line;
                        current_line = history[--history_idx];
                        cursor_pos = static_cast<int>(current_line.size());
                        update_suggestion();
                        redraw();
                    }
                    break;
                case 'B': // Down: newer history, then the line being typed
                    if (history_idx < static_cast<int>(history.size())) {
                        ++history_idx;
                        current_line = history_idx == static_cast<int>(history.size()) ? original_line
                                                                                       : history[history_idx];
                        cursor_pos = static_cast<int>(current_line.size());
                        update_suggestion();
                        redraw();
                    }
                    break;
                case 'C': // Right: move, or accept the suggestion at the end of the line
                    if (cursor_pos < line_end) {
                        if (seq.by_word()) word_right();
                        else cursor_pos = next_char(current_line, cursor_pos);
                        redraw();
                    } else if (!current_suggestion.empty()) {
                        current_line = seq.by_word()
                            ? AutosuggestEngine::accept_next_word(current_line, current_suggestion)
                            : current_suggestion;
                        cursor_pos = static_cast<int>(current_line.size());
                        update_suggestion();
                        redraw();
                    }
                    break;
                case 'D': // Left
                    if (seq.by_word()) word_left();
                    else cursor_pos = prev_char(current_line, cursor_pos);
                    redraw();
                    break;
                case 'H': // Home
                    cursor_pos = 0;
                    redraw();
                    break;
                case 'F': // End: also accepts the suggestion
                    if (!current_suggestion.empty()) current_line = current_suggestion;
                    cursor_pos = static_cast<int>(current_line.size());
                    update_suggestion();
                    redraw();
                    break;
                case 'x': // Delete
                    if (cursor_pos < line_end) {
                        current_line.erase(cursor_pos, next_char(current_line, cursor_pos) - cursor_pos);
                        update_suggestion();
                        redraw();
                    }
                    break;
                case 'p': { // Paste: inserted as-is, newlines included; runs only on Enter
                    const std::string text = LineEditor::normalize_paste(read_paste());
                    if (text.empty()) break;
                    current_line.insert(static_cast<std::size_t>(cursor_pos), text);
                    cursor_pos += static_cast<int>(text.size());
                    update_suggestion();
                    redraw();
                    break;
                }
                default: break;
            }
            continue;
        }

        // Printable Character
        if (static_cast<unsigned char>(c) >= 32) {
            std::string ch(1, c);
            // Take a multi-byte UTF-8 character as a whole.
            const unsigned char lead = static_cast<unsigned char>(c);
            for (int left = lead >= 0xF0 ? 3 : lead >= 0xE0 ? 2 : lead >= 0xC0 ? 1 : 0; left > 0; --left) {
                char more = 0;
                if (read(STDIN_FILENO, &more, 1) <= 0) break;
                ch.push_back(more);
            }
            current_line.insert(static_cast<std::size_t>(cursor_pos), ch);
            cursor_pos += static_cast<int>(ch.size());
            update_suggestion();
            redraw();
        }
    }

    return current_line;
}

} // namespace zephyr::shell
