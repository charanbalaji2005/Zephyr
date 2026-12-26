#pragma once
// src/dev/github_integration.hpp
//
// Zephyr Developer Experience — GitHub Smart Integration:
//  - 1-Click SSH key management and Port 443 fallback (without overwriting existing keys)
//  - Non-blocking, configurable Git lifecycle hints for 'git init' and 'git clone'
//  - GitHub account authorization status and repository linkage

#include <string>
#include <vector>

namespace zephyr::dev {

class GitHubIntegration {
public:
    static int handle_gh_command(const std::vector<std::string>& argv);
    static void on_post_command_hint(const std::string& raw_cmd, int exit_code);
    static bool is_hints_enabled();
    static void set_hints_enabled(bool enabled);

    // True if the official GitHub CLI (`gh`) is on PATH.
    static bool has_github_cli();
    // Account signed in through `gh`, or "" if none. Contacts GitHub.
    static std::string signed_in_account();
    // Picks the account name out of `gh auth status` output.
    static std::string parse_auth_status(const std::string& output);
    // Renders `git diff --cached --name-status` output as a colored list of
    // at most `max_files` entries; "" if nothing is staged.
    static std::string format_staged_files(const std::string& name_status, std::size_t max_files = 20);

private:
    static int login();
    static int logout();
};

} // namespace zephyr::dev

