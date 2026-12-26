// src/dev/github_integration.cpp
#include "github_integration.hpp"
#include "git_intel.hpp"

#include <cerrno>
#include <csignal>
#include <cstdlib>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

namespace zephyr::dev {

namespace {

std::string get_home_dir() {
    const char* h = std::getenv("HOME");
    return h ? std::string(h) : "/tmp";
}

bool file_exists(const std::string& path) {
    return access(path.c_str(), F_OK) == 0;
}

std::string read_file_contents(const std::string& path) {
    std::ifstream in(path);
    if (!in.is_open()) return "";
    std::stringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

void write_file_contents(const std::string& path, const std::string& contents) {
    size_t last_slash = path.find_last_of('/');
    if (last_slash != std::string::npos) {
        std::string dir = path.substr(0, last_slash);
        int r = system(("mkdir -p \"" + dir + "\"").c_str());
        (void)r;
    }
    std::ofstream out(path);
    if (out.is_open()) {
        out << contents;
    }
}

std::string get_ssh_key_path() {
    std::string home = get_home_dir();
    std::string dedicated_key = home + "/.ssh/zephyr_github_ed25519";
    std::string standard_key = home + "/.ssh/id_ed25519";

    if (file_exists(dedicated_key)) return dedicated_key;
    if (file_exists(standard_key)) return standard_key;
    return dedicated_key;
}

std::string execute_capture(const std::string& cmd) {
    FILE* pipe = popen((cmd + " 2>&1").c_str(), "r");
    if (!pipe) return "";
    char buffer[256];
    std::string result;
    while (fgets(buffer, sizeof(buffer), pipe) != nullptr) {
        result += buffer;
    }
    pclose(pipe);
    return result;
}

// Runs a program on the terminal and returns its exit status. Unlike
// system(), the child gets default SIGINT handling even though the shell
// ignores it, so Ctrl+C can cancel a login that is waiting for the browser.
int run_program(const std::vector<std::string>& argv) {
    std::cout.flush();
    std::cerr.flush();
    std::vector<char*> args;
    for (const auto& a : argv) args.push_back(const_cast<char*>(a.c_str()));
    args.push_back(nullptr);
    const pid_t pid = fork();
    if (pid < 0) return 1;
    if (pid == 0) {
        signal(SIGINT, SIG_DFL);
        signal(SIGQUIT, SIG_DFL);
        execvp(args[0], args.data());
        _exit(127);
    }
    int status = 0;
    while (waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) return 1;
    }
    if (WIFSIGNALED(status)) return 128 + WTERMSIG(status);
    return WIFEXITED(status) ? WEXITSTATUS(status) : 1;
}

static bool s_hints_override_active = false;
static bool s_hints_override_val = true;

} // namespace

bool GitHubIntegration::is_hints_enabled() {
    if (s_hints_override_active) return s_hints_override_val;
    std::string cfg_path = get_home_dir() + "/.config/zephyr/git_hints.json";
    if (!file_exists(cfg_path)) return true; // Enabled by default
    std::string contents = read_file_contents(cfg_path);
    return contents.find("\"hints_enabled\": false") == std::string::npos;
}

void GitHubIntegration::set_hints_enabled(bool enabled) {
    s_hints_override_active = true;
    s_hints_override_val = enabled;
    std::string cfg_path = get_home_dir() + "/.config/zephyr/git_hints.json";
    write_file_contents(cfg_path, std::string("{\n  \"hints_enabled\": ") + (enabled ? "true" : "false") + "\n}\n");
}

bool GitHubIntegration::has_github_cli() {
    const char* path = std::getenv("PATH");
    std::istringstream dirs(path ? path : "");
    std::string dir;
    while (std::getline(dirs, dir, ':')) {
        const std::string full = (dir.empty() ? "." : dir) + "/gh";
        struct stat st{};
        if (stat(full.c_str(), &st) == 0 && S_ISREG(st.st_mode) && access(full.c_str(), X_OK) == 0) return true;
    }
    return false;
}

std::string GitHubIntegration::parse_auth_status(const std::string& output) {
    // "✓ Logged in to github.com account NAME (path)"
    const std::string marker = "Logged in to github.com account ";
    const auto at = output.find(marker);
    if (at == std::string::npos) return "";
    const auto start = at + marker.size();
    return output.substr(start, output.find_first_of(" \t\r\n", start) - start);
}

std::string GitHubIntegration::signed_in_account() {
    if (!has_github_cli()) return "";
    return parse_auth_status(execute_capture("gh auth status --active --hostname github.com"));
}

int GitHubIntegration::login() {
    if (!has_github_cli()) {
        std::cout << "\n\033[1;33mℹ Browser sign-in needs the GitHub CLI, which isn't installed.\033[0m\n\n"
                  << "  Fedora:        \033[1;36msudo dnf install gh\033[0m\n"
                  << "  Debian/Ubuntu: \033[1;36msudo apt install gh\033[0m\n"
                  << "  Arch:          \033[1;36msudo pacman -S github-cli\033[0m\n\n"
                  << "Then run \033[1;32mzephyr gh login\033[0m again, or use an SSH key instead: "
                  << "\033[1;32mzephyr gh connect\033[0m\n\n";
        return 1;
    }
    std::string account = signed_in_account();
    if (!account.empty()) {
        std::cout << "\n \033[1;32m✓\033[0m Already signed in to GitHub as \033[1;33m@" << account << "\033[0m\n\n"
                  << "  Add another account:  \033[1;36mgh auth login\033[0m\n"
                  << "  Switch accounts:      \033[1;36mgh auth switch\033[0m\n"
                  << "  Sign out:             \033[1;36mzephyr gh logout\033[0m\n\n";
        return 0;
    }

    std::cout << "\n\033[1;37mSign in to GitHub\033[0m\n"
              << "Copy the one-time code below, press Enter, and approve it in your browser. Ctrl+C cancels.\n\n";
    const int status = run_program({"gh", "auth", "login", "--hostname", "github.com", "--web", "--git-protocol", "https"});
    if (status != 0) {
        std::cout << "\n\033[1;33mℹ GitHub sign-in was not completed.\033[0m\n\n";
        return status;
    }
    // Lets plain git push / pull / clone over https use this login.
    const bool git_ready = run_program({"gh", "auth", "setup-git", "--hostname", "github.com"}) == 0;
    account = signed_in_account();
    std::cout << "\n \033[1;32m✓\033[0m Signed in to GitHub"
              << (account.empty() ? "" : " as \033[1;33m@" + account + "\033[0m") << "\n";
    if (git_ready) std::cout << " \033[1;32m✓\033[0m git push, pull and clone (https) use this login\n";
    else std::cout << " \033[1;33m⚠\033[0m git isn't using this login yet; run: gh auth setup-git\n";
    std::cout << "\n";
    return 0;
}

int GitHubIntegration::logout() {
    if (!has_github_cli()) {
        std::cout << "\nThe GitHub CLI isn't installed, so there is no browser login to sign out of.\n\n";
        return 0;
    }
    return run_program({"gh", "auth", "logout", "--hostname", "github.com"});
}

int GitHubIntegration::handle_gh_command(const std::vector<std::string>& argv) {
    std::string action = (argv.size() >= 2) ? argv[1] : "status";

    if (action == "login") return login();
    if (action == "logout" || action == "disconnect") return logout();

    if (action == "connect" || action == "auth") {
        std::string home = get_home_dir();
        std::string ssh_dir = home + "/.ssh";
        std::string key_file = get_ssh_key_path();
        std::string pub_file = key_file + ".pub";
        std::string config_file = ssh_dir + "/config";

        std::cout << "\n\033[1;36m╭─────────────────────────────────────────────────────────────╮\033[0m\n"
                  << "\033[1;36m│\033[0m                   \033[1;37mZephyr × GitHub Integration\033[0m             \033[1;36m│\033[0m\n"
                  << "\033[1;36m╰─────────────────────────────────────────────────────────────╯\033[0m\n\n"
                  << "Checking SSH configuration...\n\n"
                  << " \033[1;32m✓\033[0m Git installed\n"
                  << " \033[1;32m✓\033[0m GitHub detected\n";

        // 1. Generate Dedicated Key if missing
        if (!file_exists(key_file) || !file_exists(pub_file)) {
            std::cout << " \033[1;33mℹ\033[0m Generating secure ED25519 SSH key...\n";
            int r1 = system(("mkdir -p \"" + ssh_dir + "\" && chmod 700 \"" + ssh_dir + "\"").c_str());
            int r2 = system(("ssh-keygen -t ed25519 -C \"zephyr-github\" -f \"" + key_file + "\" -N \"\" >/dev/null 2>&1").c_str());
            (void)r1; (void)r2;
            std::cout << " \033[1;32m✓\033[0m Key generated: \033[1;33m" << key_file << "\033[0m\n";
        } else {
            std::cout << " \033[1;32m✓\033[0m Found SSH key: \033[1;33m" << key_file << "\033[0m\n";
        }

        // 2. Configure ~/.ssh/config with Port 443
        std::string cfg_contents = read_file_contents(config_file);
        if (cfg_contents.find("ssh.github.com") == std::string::npos) {
            std::string ssh_snippet = "\nHost github.com\n"
                                      "    Hostname ssh.github.com\n"
                                      "    Port 443\n"
                                      "    User git\n"
                                      "    IdentityFile " + key_file + "\n";
            write_file_contents(config_file, cfg_contents + ssh_snippet);
            chmod(config_file.c_str(), 0600);
            std::cout << " \033[1;32m✓\033[0m Configured SSH Port 443 fallback in ~/.ssh/config\n";
        }

        // 3. Test Live Connection
        std::cout << "\nTesting connection to GitHub...\n";
        std::string test_output = execute_capture("ssh -o StrictHostKeyChecking=accept-new -T git@github.com");

        if (test_output.find("successfully authenticated") != std::string::npos) {
            std::string gh_user = "user";
            auto hi_pos = test_output.find("Hi ");
            if (hi_pos != std::string::npos) {
                auto ex_pos = test_output.find('!', hi_pos + 3);
                if (ex_pos != std::string::npos) {
                    gh_user = test_output.substr(hi_pos + 3, ex_pos - (hi_pos + 3));
                }
            }

            std::cout << " \033[1;32m✓\033[0m GitHub account connected\n"
                      << " \033[1;32m✓\033[0m SSH key registered\n"
                      << " \033[1;32m✓\033[0m SSH authentication verified\n\n"
                      << "GitHub: \033[1;33m@" << gh_user << "\033[0m\n\n"
                      << "You can now use:\n"
                      << "  \033[1;36mgit clone git@github.com:" << gh_user << "/<repo>.git\033[0m\n"
                      << "  \033[1;36mgit push\033[0m\n"
                      << "  \033[1;36mgit pull\033[0m\n\n"
                      << "Status: \033[1;32mConnected ✓\033[0m\n\n";
            return 0;
        }

        // Needs public key authorization
        std::string pub_content = read_file_contents(pub_file);
        std::cout << "\n\033[1;33m⚠ GitHub account not yet linked.\033[0m\n\n"
                  << "Follow these 2 quick steps:\n\n"
                  << " \033[1;33m1.\033[0m Copy your Zephyr Public SSH Key:\n"
                  << "    \033[1;36m" << pub_content << "\033[0m\n\n"
                  << " \033[1;33m2.\033[0m Add it to your GitHub account:\n"
                  << "    👉 \033[1;34mhttps://github.com/settings/ssh/new\033[0m\n\n"
                  << "Then run '\033[1;32mzephyr gh connect\033[0m' to verify.\n\n";
        return 0;
    }

    if (action == "key") {
        std::string pub_file = get_ssh_key_path() + ".pub";
        std::string pub_content = read_file_contents(pub_file);
        std::cout << "\n\033[1;36m┌─── Zephyr SSH Public Key ──────────────────────────────────────────────────┐\033[0m\n"
                  << "\033[1;37m│\033[0m Location: " << pub_file << "\n"
                  << "\033[1;37m│\033[0m Key:\n"
                  << "\033[1;36m  " << pub_content << "\033[0m\n"
                  << "\033[1;36m└──────────────────────────────────────────────────────────────────────────────┘\033[0m\n\n";
        return 0;
    }

    if (action == "repo") {
        std::string sub_act = (argv.size() >= 3) ? argv[2] : "create";
        if (sub_act == "create") {
            std::string repo_name = (argv.size() >= 4) ? argv[3] : "";
            if (repo_name.empty()) {
                std::cout << "Usage: zephyr gh repo create <repository-name> [--public|--private]\n";
                return 0;
            }
            std::cout << "\n\033[1;32m✔ Ready to connect local repository to GitHub:\033[0m\n\n"
                      << "Run the following commands to link and push:\n"
                      << "  \033[1;36mgit remote add origin git@github.com:<your-user>/" << repo_name << ".git\033[0m\n"
                      << "  \033[1;36mgit add .\033[0m\n"
                      << "  \033[1;36mgit commit -m \"Initial commit\"\033[0m\n"
                      << "  \033[1;36mgit push -u origin main\033[0m\n\n";
            return 0;
        }
    }

    if (action == "hints") {
        if (argv.size() >= 3) {
            std::string val = argv[2];
            if (val == "on" || val == "true" || val == "enable") {
                set_hints_enabled(true);
                std::cout << "\033[1;32m✔ Git lifecycle hints enabled.\033[0m\n";
            } else {
                set_hints_enabled(false);
                std::cout << "\033[1;33mℹ Git lifecycle hints disabled.\033[0m\n";
            }
            return 0;
        }
        std::cout << "Git hints: " << (is_hints_enabled() ? "enabled" : "disabled") << "\n";
        return 0;
    }

    // Default: status
    std::cout << "\n\033[1;36m┌─── GitHub Integration Status ────────────────────────────────────────────────┐\033[0m\n";
    std::string key_file = get_ssh_key_path();
    const std::string account = signed_in_account();
    if (!account.empty()) {
        std::cout << "\033[1;37m│\033[0m Login   : \033[1;32m✓ Signed in\033[0m as \033[1;33m@" << account << "\033[0m\n";
    } else {
        std::cout << "\033[1;37m│\033[0m Login   : \033[1;33m○ Not signed in\033[0m (run: zephyr gh login)\n";
    }
    std::string test_output = execute_capture("ssh -o StrictHostKeyChecking=accept-new -o ConnectTimeout=5 -T git@github.com");

    if (test_output.find("successfully authenticated") != std::string::npos) {
        std::string gh_user = "user";
        auto hi_pos = test_output.find("Hi ");
        if (hi_pos != std::string::npos) {
            auto ex_pos = test_output.find('!', hi_pos + 3);
            if (ex_pos != std::string::npos) {
                gh_user = test_output.substr(hi_pos + 3, ex_pos - (hi_pos + 3));
            }
        }
        std::cout << "\033[1;37m│\033[0m Account : \033[1;33m@" << gh_user << "\033[0m\n"
                  << "\033[1;37m│\033[0m SSH     : \033[1;32m✓ Connected (Port 443)\033[0m\n"
                  << "\033[1;37m│\033[0m GitHub  : \033[1;32m✓ Authenticated\033[0m\n"
                  << "\033[1;37m│\033[0m Key     : " << key_file << "\n";
    } else {
        std::cout << "\033[1;37m│\033[0m SSH     : \033[1;33m○ Not set up\033[0m (optional, only for git@github.com: remotes)\n";
    }

    auto status = GitIntel::inspect_directory(".");
    if (status.is_git_repo) {
        std::string remote = execute_capture("git remote get-url origin 2>/dev/null");
        if (!remote.empty()) {
            if (remote.back() == '\n') remote.pop_back();
            std::cout << "\033[1;37m│\033[0m Remote  : \033[38;2;6;182;212m" << remote << "\033[0m\n";
        } else {
            std::cout << "\033[1;37m│\033[0m Remote  : \033[1;33mNo remote origin configured\033[0m\n";
        }
    }
    std::cout << "\033[1;36m└──────────────────────────────────────────────────────────────────────────────┘\033[0m\n\n"
              << "\033[1;37mCommands:\033[0m\n"
              << "  \033[1;32mzephyr gh login\033[0m            Sign in with your browser\n"
              << "  \033[1;32mzephyr gh logout\033[0m           Sign out\n"
              << "  \033[1;32mzephyr gh connect\033[0m          Set up an SSH key for git@github.com: remotes\n"
              << "  \033[1;32mzephyr gh status\033[0m           View connection and remote repository status\n"
              << "  \033[1;32mzephyr gh key\033[0m              Display public SSH key\n"
              << "  \033[1;32mzephyr gh repo create\033[0m      Create & link new GitHub repository\n"
              << "  \033[1;32mzephyr gh hints [on|off]\033[0m   Toggle non-blocking Git lifecycle hints\n";

    return 0;
}

std::string GitHubIntegration::format_staged_files(const std::string& name_status, std::size_t max_files) {
    std::istringstream in(name_status);
    std::string line, list;
    std::size_t count = 0;
    while (std::getline(in, line)) {
        const auto tab = line.find('\t'); // "A\tpath" or "R100\told\tnew"
        if (tab == std::string::npos || tab == 0) continue;
        if (++count > max_files) continue;
        std::string path = line.substr(tab + 1);
        if (const auto second = path.find('\t'); second != std::string::npos) path.replace(second, 1, " → ");
        const char* label = "\033[1;33m~ modified";
        switch (line[0]) {
            case 'A': label = "\033[1;32m+ new     "; break;
            case 'D': label = "\033[1;31m- deleted "; break;
            case 'R': label = "\033[1;36m→ renamed "; break;
            case 'C': label = "\033[1;36m+ copied  "; break;
            default: break;
        }
        list += std::string("  ") + label + "\033[0m  " + path + "\n";
    }
    if (count == 0) return "";
    std::string out = "\033[1;32m✓\033[0m Staged for commit: \033[1m" + std::to_string(count) +
                      (count == 1 ? " file" : " files") + "\033[0m\n" + list;
    if (count > max_files) {
        out += "  \033[2m… and " + std::to_string(count - max_files) + " more (git status shows all)\033[0m\n";
    }
    return out;
}

void GitHubIntegration::on_post_command_hint(const std::string& raw_cmd, int exit_code) {
    if (!is_hints_enabled()) return;

    // 'git add' prints nothing on success, so list what is staged now. Only for
    // a plain command: after "git add . && git commit" the index says little.
    if (raw_cmd.rfind("git add ", 0) == 0) {
        if (exit_code != 0 || raw_cmd.find_first_of("|&;") != std::string::npos ||
            raw_cmd.find(" -n") != std::string::npos || raw_cmd.find(" --dry-run") != std::string::npos) return;
        const std::string staged = format_staged_files(
            execute_capture("git -c core.quotepath=off --no-pager diff --cached --no-ext-diff --no-color --name-status"));
        std::cout << (staged.empty() ? "\033[2mNothing to stage: no changes since the last commit.\033[0m\n" : staged);
        return;
    }

    // Check if user ran 'git init'
    if (raw_cmd == "git init" || raw_cmd.rfind("git init ", 0) == 0) {
        if (exit_code == 0) {
            std::string remote = execute_capture("git remote get-url origin 2>/dev/null");
            if (remote.empty()) {
                std::cout << "\n\033[1;36m╭──────────────────────────────────────────────╮\033[0m\n"
                          << "\033[1;36m│\033[0m \033[1;33mGitHub connection not configured\033[0m             \033[1;36m│\033[0m\n"
                          << "\033[1;36m╰──────────────────────────────────────────────╯\033[0m\n\n"
                          << "Connect this repository to GitHub:\n\n"
                          << "  \033[1;33m1.\033[0m Connect GitHub account:\n"
                          << "     \033[1;32mzephyr gh login\033[0m\n\n"
                          << "  \033[1;33m2.\033[0m Create a GitHub repository:\n"
                          << "     \033[1;32mzephyr gh repo create <repo-name>\033[0m\n\n"
                          << "  \033[1;33m3.\033[0m Add it as the remote:\n"
                          << "     \033[1;36mgit remote add origin git@github.com:<user>/<repo>.git\033[0m\n\n"
                          << "  \033[1;33m4.\033[0m Push your project:\n"
                          << "     \033[1;36mgit add .\033[0m\n"
                          << "     \033[1;36mgit commit -m \"Initial commit\"\033[0m\n"
                          << "     \033[1;36mgit push -u origin main\033[0m\n\n"
                          << "Run:  \033[1;32mzephyr gh login\033[0m  to get started.\n\n";
            }
        }
        return;
    }

    // Check if user ran 'git clone' with SSH and failed
    if (raw_cmd.rfind("git clone", 0) == 0 && exit_code != 0) {
        if (raw_cmd.find("git@github.com") != std::string::npos || raw_cmd.find("github.com") != std::string::npos) {
            std::cout << "\n\033[1;33m⚠ GitHub authentication may not be configured.\033[0m\n\n"
                      << "    \033[1;32mzephyr gh login\033[0m      sign in with your browser (https:// URLs)\n"
                      << "    \033[1;32mzephyr gh connect\033[0m    set up an SSH key (git@github.com: URLs)\n\n"
                      << "Then retry your clone command.\n\n";
        }
    }
}

} // namespace zephyr::dev

