// src/app/critter_main.cpp
//
// zephyr-critter: a tiny, dependency-free pixel-creature engine for the
// terminal. Every creature is generated procedurally from its dex number
// (1..999), so the same number always draws the same original creature.
// Pixels are packed two per cell with truecolor half blocks (▀ ▄), the
// way colorscript tools do it, and optionally shown next to a small
// system-info panel (fastfetch style). Starts and prints in ~1 ms.
//
//   zephyr-critter                 random creature + info panel
//   zephyr-critter -n 25           dex #25
//   zephyr-critter --no-info       art only
//   zephyr-critter --shiny         force the shiny palette
//   zephyr-critter --dex           print a strip of small creatures

#include <sys/utsname.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

namespace {

// ---- Deterministic RNG -----------------------------------------------------------

struct Rng {
    uint64_t s;
    explicit Rng(uint64_t seed) : s(seed * 0x9E3779B97F4A7C15ull + 0x632BE59BD9B4E019ull) { next(); next(); }
    uint64_t next() {
        s ^= s >> 12; s ^= s << 25; s ^= s >> 27;
        return s * 0x2545F4914F6CDD1Dull;
    }
    double uni() { return (next() >> 11) * (1.0 / 9007199254740992.0); }
    int range(int lo, int hi) { return lo + static_cast<int>(next() % static_cast<uint64_t>(hi - lo + 1)); }
    bool chance(double p) { return uni() < p; }
};

// ---- Color ---------------------------------------------------------------------------

struct Rgb { int r = 0, g = 0, b = 0; };

Rgb hsv(double h, double s, double v) {
    h = std::fmod(std::fmod(h, 1.0) + 1.0, 1.0) * 6.0;
    const int i = static_cast<int>(h);
    const double f = h - i, p = v * (1 - s), q = v * (1 - s * f), t = v * (1 - s * (1 - f));
    double r = v, g = t, b = p;
    switch (i % 6) {
        case 1: r = q; g = v; b = p; break;
        case 2: r = p; g = v; b = t; break;
        case 3: r = p; g = q; b = v; break;
        case 4: r = t; g = p; b = v; break;
        case 5: r = v; g = p; b = q; break;
        default: break;
    }
    return {static_cast<int>(r * 255), static_cast<int>(g * 255), static_cast<int>(b * 255)};
}

// ---- Body templates (left half; the right half is mirrored) ----------------------
//   .  always empty        o  body 45%        x  body 80%
//   B  always body         e  eye             b  belly (always body, belly color)
//   s  spot candidate (body, maybe accent)

constexpr int kHalf = 12;

const std::vector<std::vector<const char*>> kTemplates = {
    // 0: biped (big head, ears, arms, legs)
    {
        "............",
        "..oo........",
        "..ox........",
        "...xo.......",
        "...xxooooooo",
        "...xxBBBBBBB",
        "..oxBBBBBBBB",
        "..oxBBeeBBBB",
        "..oxBBeeBBBB",
        "...xBBBBBBBB",
        "...oxBBBBsBB",
        ".....xxBBBBB",
        "....ooxBBBBB",
        "..ooxxBBbbbb",
        "..ox.xBBbbbb",
        "..o..xBBbbbb",
        ".....xBBbbbb",
        ".....xBBBBBB",
        ".....oBBBBxx",
        ".....oxBBx..",
        "....ooxBBx..",
        "....oxxxxx..",
    },
    // 1: floaty / bird (wings, small feet, crest)
    {
        "...........o",
        "..........ox",
        ".........oxB",
        "........xBBB",
        ".......xBBBB",
        "......xBBBBB",
        "......xBeeBB",
        "......xBeeBB",
        "o.....xBBBBB",
        "oo.....xBBBB",
        "oxo...xBBBBB",
        "oxxo.xxBBbbb",
        ".oxxxxBBBbbb",
        "..oxxxBBBbbb",
        "...oxxsBBbbb",
        "....oxxBBBbb",
        "......xBBBBB",
        ".......xBBBB",
        "........xBxx",
        "........o.x.",
        ".......oo.x.",
        "............",
    },
    // 2: slime / blob (round body, antennae)
    {
        "............",
        "......o.....",
        ".......o....",
        "........o...",
        ".........x..",
        "........oxxx",
        "......oxxBBB",
        ".....oxBBBBB",
        "....oxBBBBBB",
        "....xBBeeBBB",
        "...oxBBeeBBB",
        "...xBBBBBBBB",
        "..oxBBBBBBsB",
        "..xBBBBbbbbb",
        "..xBBBbbbbbb",
        "..xBBBbbbbbb",
        "..xBBBBbbbbb",
        "..oxBBBBBBBB",
        "...xxBBBBBBB",
        "...oxxxxxxxx",
        "............",
        "............",
    },
    // 3: beast (horns, wide jaw, four stubby legs)
    {
        "............",
        ".o..........",
        ".ox.........",
        "..xx........",
        "..oxxoo.....",
        "...xxBBBBBBB",
        "..oxBBBBBBBB",
        ".oxBBeeBBBBB",
        ".oxBBeeBBBBB",
        "..xBBBBBBBBB",
        "..oxBBBBsxxx",
        "...oxBBBBBBB",
        "..ooxBBBBBBB",
        ".oxxBBBBbbbb",
        ".xBBBBBBbbbb",
        ".xBBBBBBbbbb",
        ".oxBBBBBbbbb",
        "..xBBBBBBBBB",
        "..xBBxxxxBBx",
        "..xBBo..oBBx",
        "..xxxo..oxxx",
        "............",
    },
    // 4: bug / moth (antennae, wide wings, thin body)
    {
        "....o.......",
        ".....o......",
        "......o.....",
        ".......o...x",
        "........oxBB",
        "........xBBB",
        "..ooo...xeeB",
        ".oxxxo..xeeB",
        "oxBBBxo.xBBB",
        "oxBsBBxoxBbb",
        "oxBBBBBxxBbb",
        ".oxBBBBBxBbb",
        "..oxBBBBxBbb",
        ".oxBBBBBxBbb",
        "oxBBsBBxxBbb",
        "oxBBBBxo.xBb",
        ".oxBBxo..xBb",
        "..ooo....xBB",
        ".........oxB",
        "..........ox",
        "...........o",
        "............",
    },
};

constexpr int kRows = 22;

enum Px : uint8_t { Empty, Body, Belly, Spot, Eye, Pupil, Outline, Shine };

struct Creature {
    int dex = 1;
    bool shiny = false;
    std::string name;
    std::string type;
    int w = kHalf * 2, h = kRows;
    std::vector<uint8_t> px;   // Px per pixel
    std::vector<Rgb> color;    // final color per pixel
    uint8_t at(int x, int y) const { return (x < 0 || y < 0 || x >= w || y >= h) ? static_cast<uint8_t>(Empty) : px[y * w + x]; }
};

const char* kTypes[] = {"Ember", "Tide", "Leaf", "Volt", "Frost", "Shade", "Stone", "Psy", "Gale", "Fae", "Toxin", "Metal"};
const double kTypeHue[] = {0.03, 0.58, 0.30, 0.14, 0.50, 0.75, 0.08, 0.85, 0.42, 0.92, 0.80, 0.60};

std::string makeName(Rng& r) {
    static const char* a[] = {"Glim", "Pip", "Mor", "Zar", "Flo", "Kri", "Bub", "Vex", "Nim", "Tor", "Lum", "Quil",
                              "Spri", "Oro", "Fen", "Cin", "Wisp", "Dra", "Puf", "Ska", "Bram", "Yon", "Tik", "Muro"};
    static const char* b[] = {"", "ba", "lo", "ri", "ze", "mo", "ka", "lu", "vi", "do", "ne", "ru"};
    static const char* c[] = {"x", "let", "pup", "mite", "dle", "rook", "bit", "fin", "wing", "puff", "tail", "ling",
                              "ox", "ian", "ix", "oon", "ster", "kin", "moth", "claw"};
    std::string n = a[r.next() % std::size(a)];
    if (r.chance(0.5)) n += b[r.next() % std::size(b)];
    n += c[r.next() % std::size(c)];
    return n;
}

Creature generate(int dex, bool force_shiny) {
    Rng r(static_cast<uint64_t>(dex) * 7919u + 17u);
    Creature cr;
    cr.dex = dex;
    cr.name = makeName(r);
    const int type_idx = static_cast<int>(r.next() % std::size(kTypes));
    cr.type = kTypes[type_idx];
    const auto& tpl = kTemplates[r.next() % kTemplates.size()];
    cr.px.assign(cr.w * cr.h, Empty);

    // 1. Fill the left half from the template, mirror to the right.
    std::vector<std::pair<int, int>> eyes;
    for (int y = 0; y < kRows; ++y) {
        for (int x = 0; x < kHalf; ++x) {
            const char t = tpl[y][x];
            uint8_t v = Empty;
            switch (t) {
                case 'o': v = r.chance(0.45) ? Body : Empty; break;
                case 'x': v = r.chance(0.80) ? Body : Empty; break;
                case 'B': v = Body; break;
                case 'b': v = Belly; break;
                case 's': v = r.chance(0.6) ? Spot : Body; break;
                case 'e': v = Eye; break;
                default: break;
            }
            cr.px[y * cr.w + x] = v;
            cr.px[y * cr.w + (cr.w - 1 - x)] = v;
        }
    }
    // 2. Pupils: the inner-lower pixel of each eye block.
    for (int y = 0; y < cr.h; ++y)
        for (int x = 0; x < cr.w; ++x)
            if (cr.at(x, y) == Eye && cr.at(x, y + 1) != Eye) {
                const int inner = x < cr.w / 2 ? x + 1 : x - 1;
                if (cr.at(inner, y) == Eye) cr.px[y * cr.w + x] = Pupil;
            }
    // 3. Spots spread a little (markings), symmetric by construction of rng order.
    if (r.chance(0.45)) {
        const int stripe_rows = r.range(3, 5);
        for (int y = 0; y < cr.h; ++y) {
            if ((y % stripe_rows) != 0) continue;
            for (int x = 0; x < kHalf; ++x) {
                if (cr.at(x, y) == Body && r.chance(0.2)) {
                    cr.px[y * cr.w + x] = Spot;
                    cr.px[y * cr.w + (cr.w - 1 - x)] = Spot;
                }
            }
        }
    }
    // 4. Drop lonely pixels (no 4-neighbour body), keeps silhouettes clean.
    auto solid = [&](int x, int y) { const uint8_t v = cr.at(x, y); return v != Empty && v != Outline; };
    std::vector<uint8_t> copy = cr.px;
    for (int y = 0; y < cr.h; ++y)
        for (int x = 0; x < cr.w; ++x)
            if (solid(x, y) && !solid(x - 1, y) && !solid(x + 1, y) && !solid(x, y - 1) && !solid(x, y + 1))
                copy[y * cr.w + x] = Empty;
    cr.px = copy;
    // 5. Outline every empty pixel touching the body (4-neighbourhood).
    copy = cr.px;
    for (int y = 0; y < cr.h; ++y)
        for (int x = 0; x < cr.w; ++x)
            if (cr.at(x, y) == Empty && (solid(x - 1, y) || solid(x + 1, y) || solid(x, y - 1) || solid(x, y + 1)))
                copy[y * cr.w + x] = Outline;
    cr.px = copy;

    // 6. Palette from the type hue, jittered; shiny swaps hue.
    cr.shiny = force_shiny || r.next() % 64 == 0;
    double hue = kTypeHue[type_idx] + (r.uni() - 0.5) * 0.08;
    if (cr.shiny) hue += 0.33 + r.uni() * 0.33;
    const double sat = 0.55 + r.uni() * 0.3;
    const Rgb body = hsv(hue, sat, 0.92);
    const Rgb body_dark = hsv(hue + 0.02, std::min(1.0, sat + 0.15), 0.62);
    const Rgb body_light = hsv(hue - 0.02, sat * 0.6, 1.0);
    const Rgb belly = hsv(hue + 0.08, sat * 0.35, 0.98);
    const Rgb spot = hsv(hue + 0.45 + r.uni() * 0.15, 0.7, 0.85);
    const Rgb outline = hsv(hue, 0.6, 0.16);
    const Rgb eye{250, 250, 250}, pupil{20, 18, 30};

    cr.color.assign(cr.w * cr.h, Rgb{});
    for (int y = 0; y < cr.h; ++y) {
        for (int x = 0; x < cr.w; ++x) {
            Rgb c;
            switch (cr.at(x, y)) {
                case Body: {
                    // light from the top-left: highlight top edges, shade the bottom / right.
                    const bool top_edge = !solid(x, y - 1);
                    const bool bottom_edge = !solid(x, y + 1) || !solid(x + 1, y) || y > cr.h * 3 / 4;
                    c = top_edge ? body_light : (bottom_edge ? body_dark : body);
                    break;
                }
                case Belly: c = belly; break;
                case Spot: c = spot; break;
                case Eye: c = eye; break;
                case Pupil: c = pupil; break;
                case Outline: c = outline; break;
                default: break;
            }
            cr.color[y * cr.w + x] = c;
        }
    }
    return cr;
}

// ---- Rendering -----------------------------------------------------------------------

std::vector<std::string> render(const Creature& cr) {
    // Trim empty rows / columns.
    int y0 = 0, y1 = cr.h - 1, x0 = 0, x1 = cr.w - 1;
    auto row_empty = [&](int y) { for (int x = 0; x < cr.w; ++x) if (cr.at(x, y) != Empty) return false; return true; };
    auto col_empty = [&](int x) { for (int y = 0; y < cr.h; ++y) if (cr.at(x, y) != Empty) return false; return true; };
    while (y0 < y1 && row_empty(y0)) ++y0;
    while (y1 > y0 && row_empty(y1)) --y1;
    while (x0 < x1 && col_empty(x0)) ++x0;
    while (x1 > x0 && col_empty(x1)) --x1;

    std::vector<std::string> lines;
    char buf[64];
    for (int y = y0; y <= y1; y += 2) {
        std::string line;
        for (int x = x0; x <= x1; ++x) {
            const bool top = cr.at(x, y) != Empty;
            const bool bot = y + 1 <= y1 && cr.at(x, y + 1) != Empty;
            const Rgb t = cr.color[y * cr.w + x];
            if (top && bot) {
                const Rgb b = cr.color[(y + 1) * cr.w + x];
                std::snprintf(buf, sizeof buf, "\x1b[38;2;%d;%d;%d;48;2;%d;%d;%dm\u2580", t.r, t.g, t.b, b.r, b.g, b.b);
            } else if (top) {
                std::snprintf(buf, sizeof buf, "\x1b[49;38;2;%d;%d;%dm\u2580", t.r, t.g, t.b);
            } else if (bot) {
                const Rgb b = cr.color[(y + 1) * cr.w + x];
                std::snprintf(buf, sizeof buf, "\x1b[49;38;2;%d;%d;%dm\u2584", b.r, b.g, b.b);
            } else {
                std::snprintf(buf, sizeof buf, "\x1b[0m ");
            }
            line += buf;
        }
        line += "\x1b[0m";
        lines.push_back(std::move(line));
    }
    return lines;
}

int visibleWidth(const Creature& cr) {
    int x0 = cr.w, x1 = -1;
    for (int y = 0; y < cr.h; ++y)
        for (int x = 0; x < cr.w; ++x)
            if (cr.at(x, y) != Empty) { x0 = std::min(x0, x); x1 = std::max(x1, x); }
    return x1 >= x0 ? x1 - x0 + 1 : 0;
}

// ---- System info (read straight from /proc, no subprocesses) ------------------------

std::string readFirstLine(const char* path) {
    std::ifstream f(path);
    std::string s;
    std::getline(f, s);
    return s;
}

std::string osName() {
    std::ifstream f("/etc/os-release");
    std::string line;
    while (std::getline(f, line)) {
        if (line.rfind("PRETTY_NAME=", 0) == 0) {
            std::string v = line.substr(12);
            if (v.size() >= 2 && v.front() == '"') v = v.substr(1, v.size() - 2);
            return v;
        }
    }
    return "Linux";
}

std::string cpuName() {
    std::ifstream f("/proc/cpuinfo");
    std::string line;
    while (std::getline(f, line)) {
        if (line.rfind("model name", 0) == 0) {
            auto p = line.find(':');
            if (p != std::string::npos) {
                std::string v = line.substr(p + 2);
                for (const char* junk : {"(R)", "(TM)", " CPU", " Processor"}) {
                    for (auto q = v.find(junk); q != std::string::npos; q = v.find(junk)) v.erase(q, std::strlen(junk));
                }
                if (auto at = v.find(" @"); at != std::string::npos) v.erase(at);
                return v + " (" + std::to_string(sysconf(_SC_NPROCESSORS_ONLN)) + ")";
            }
        }
    }
    return "unknown";
}

std::string memory() {
    std::ifstream f("/proc/meminfo");
    std::string key;
    long total = 0, avail = 0, v = 0;
    std::string unit;
    while (f >> key >> v >> unit) {
        if (key == "MemTotal:") total = v;
        else if (key == "MemAvailable:") avail = v;
    }
    char buf[64];
    std::snprintf(buf, sizeof buf, "%.1f GiB / %.1f GiB", (total - avail) / 1048576.0, total / 1048576.0);
    return buf;
}

std::string uptime() {
    const double secs = std::atof(readFirstLine("/proc/uptime").c_str());
    const long m = static_cast<long>(secs) / 60, h = m / 60, d = h / 24;
    char buf[64];
    if (d) std::snprintf(buf, sizeof buf, "%ldd %ldh %ldm", d, h % 24, m % 60);
    else if (h) std::snprintf(buf, sizeof buf, "%ldh %ldm", h, m % 60);
    else std::snprintf(buf, sizeof buf, "%ldm", m);
    return buf;
}

std::string envOr(const char* k, const char* def) {
    const char* v = std::getenv(k);
    return (v && *v) ? v : def;
}

std::vector<std::string> infoPanel(const Creature& cr, Rgb accent) {
    char key_color[48];
    std::snprintf(key_color, sizeof key_color, "\x1b[1;38;2;%d;%d;%dm", accent.r, accent.g, accent.b);
    struct utsname u{};
    uname(&u);
    const std::string user = envOr("USER", "user");
    std::string host = u.nodename;
    std::string shell = envOr("SHELL", "sh");
    if (auto p = shell.rfind('/'); p != std::string::npos) shell = shell.substr(p + 1);

    std::vector<std::string> out;
    out.push_back(std::string(key_color) + user + "\x1b[0m@" + key_color + host + "\x1b[0m");
    out.push_back("\x1b[2m" + std::string(user.size() + host.size() + 1, '-') + "\x1b[0m");
    auto kv = [&](const char* k, const std::string& v) { out.push_back(std::string(key_color) + k + "\x1b[0m " + v); };
    kv("OS      ", osName());
    kv("Kernel  ", u.release);
    kv("Uptime  ", uptime());
    kv("Shell   ", shell);
    kv("Terminal", "zephyr " + envOr("ZEPHYR_TERMINAL_VERSION", ""));
    kv("CPU     ", cpuName());
    kv("Memory  ", memory());
    char dex[160];
    std::snprintf(dex, sizeof dex, "#%03d %s%s \x1b[2m(%s type)\x1b[0m", cr.dex, cr.name.c_str(),
                  cr.shiny ? " \x1b[1;33m\u2605 shiny\x1b[0m" : "", cr.type.c_str());
    kv("Critter ", dex);
    out.emplace_back();
    std::string blocks, bright;
    for (int i = 0; i < 8; ++i) {
        blocks += "\x1b[4" + std::to_string(i) + "m   ";
        bright += "\x1b[10" + std::to_string(i) + "m   ";
    }
    out.push_back(blocks + "\x1b[0m");
    out.push_back(bright + "\x1b[0m");
    return out;
}

void usage() {
    std::puts("usage: zephyr-critter [-n DEX] [--shiny] [--no-info] [--dex]\n"
              "  -n, --number N   draw creature #N (1-999); default: random\n"
              "      --shiny      use the rare shiny palette\n"
              "      --no-info    print only the creature\n"
              "      --dex        print a row of random creatures\n"
              "  -h, --help       this help");
}

} // namespace

int main(int argc, char** argv) {
    int dex = 0;
    bool shiny = false, info = true, strip = false;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if ((a == "-n" || a == "--number") && i + 1 < argc) dex = std::atoi(argv[++i]);
        else if (a == "--shiny") shiny = true;
        else if (a == "--no-info") info = false;
        else if (a == "--dex") strip = true;
        else if (a == "-h" || a == "--help") { usage(); return 0; }
        else { usage(); return 2; }
    }
    const auto now = static_cast<uint64_t>(std::chrono::steady_clock::now().time_since_epoch().count());
    Rng pick(now ^ static_cast<uint64_t>(getpid()) << 20);
    if (dex <= 0 || dex > 999) dex = pick.range(1, 999);

    std::string out;
    out.reserve(32 * 1024);
    out += "\n";
    if (strip) {
        // Up to 4 creatures side by side.
        std::vector<std::vector<std::string>> arts;
        std::vector<int> widths;
        for (int k = 0; k < 4; ++k) {
            const Creature cr = generate(pick.range(1, 999), false);
            arts.push_back(render(cr));
            widths.push_back(visibleWidth(cr));
        }
        std::size_t rows = 0;
        for (const auto& a : arts) rows = std::max(rows, a.size());
        for (std::size_t y = 0; y < rows; ++y) {
            out += "  ";
            for (std::size_t k = 0; k < arts.size(); ++k) {
                const std::size_t pad = rows - arts[k].size();
                if (y >= pad) out += arts[k][y - pad];
                else out += std::string(widths[k], ' ');
                out += "  ";
            }
            out += "\n";
        }
        std::fwrite(out.data(), 1, out.size(), stdout);
        return 0;
    }

    const Creature cr = generate(dex, shiny);
    const auto art = render(cr);
    const int art_w = visibleWidth(cr);
    if (!info) {
        for (const auto& l : art) out += "  " + l + "\n";
    } else {
        const Rgb accent = cr.color.empty() ? Rgb{139, 124, 246} : [&] {
            for (int y = 0; y < cr.h; ++y)
                for (int x = 0; x < cr.w; ++x)
                    if (cr.at(x, y) == Body) return cr.color[y * cr.w + x];
            return Rgb{139, 124, 246};
        }();
        const auto panel = infoPanel(cr, accent);
        const std::size_t rows = std::max(art.size(), panel.size());
        const std::size_t art_top = (rows - art.size()) / 2;
        const std::size_t info_top = (rows - panel.size()) / 2;
        for (std::size_t y = 0; y < rows; ++y) {
            out += "  ";
            if (y >= art_top && y - art_top < art.size()) out += art[y - art_top];
            else out += std::string(art_w, ' ');
            out += "    ";
            if (y >= info_top && y - info_top < panel.size()) out += panel[y - info_top];
            out += "\n";
        }
    }
    std::fwrite(out.data(), 1, out.size(), stdout);
    return 0;
}
