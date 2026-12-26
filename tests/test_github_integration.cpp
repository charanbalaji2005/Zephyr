#include "mini_test.hpp"
#include "../src/dev/github_integration.hpp"

#include <cstdlib>
#include <iostream>
#include <sstream>

using namespace zephyr::dev;

MTEST(github_integration_status_and_key) {
    std::streambuf* orig_buf = std::cout.rdbuf();
    std::ostringstream capture;
    std::cout.rdbuf(capture.rdbuf());

    int r1 = GitHubIntegration::handle_gh_command({"gh", "status"});
    ASSERT_EQ(r1, 0);
    ASSERT_TRUE(capture.str().find("GitHub Integration Status") != std::string::npos);

    capture.str("");
    int r2 = GitHubIntegration::handle_gh_command({"gh", "key"});
    ASSERT_EQ(r2, 0);
    ASSERT_TRUE(capture.str().find("Zephyr SSH Public Key") != std::string::npos);

    std::cout.rdbuf(orig_buf);
}

MTEST(github_integration_repo_and_hints) {
    std::streambuf* orig_buf = std::cout.rdbuf();
    std::ostringstream capture;
    std::cout.rdbuf(capture.rdbuf());

    int r1 = GitHubIntegration::handle_gh_command({"gh", "repo", "create", "demo-app"});
    ASSERT_EQ(r1, 0);
    ASSERT_TRUE(capture.str().find("demo-app") != std::string::npos);

    GitHubIntegration::set_hints_enabled(true);
    ASSERT_TRUE(GitHubIntegration::is_hints_enabled());

    GitHubIntegration::set_hints_enabled(false);
    ASSERT_FALSE(GitHubIntegration::is_hints_enabled());

    GitHubIntegration::set_hints_enabled(true);

    capture.str("");
    GitHubIntegration::on_post_command_hint("git clone git@github.com:user/nonexistent.git", 1);
    ASSERT_TRUE(capture.str().find("zephyr gh connect") != std::string::npos);

    std::cout.rdbuf(orig_buf);
}


MTEST(github_auth_status_parsing) {
    ASSERT_EQ(GitHubIntegration::parse_auth_status(
                  "github.com\n  \xE2\x9C\x93 Logged in to github.com account octo-cat (/x/hosts.yml)\n  - Active account: true\n"),
              std::string("octo-cat"));
    ASSERT_EQ(GitHubIntegration::parse_auth_status("You are not logged into any GitHub hosts."), std::string(""));
    ASSERT_EQ(GitHubIntegration::parse_auth_status("X Failed to log in to github.com account octo-cat (keyring)"), std::string(""));
}

MTEST(github_staged_files_formatting) {
    ASSERT_EQ(GitHubIntegration::format_staged_files(""), std::string(""));
    const std::string out = GitHubIntegration::format_staged_files("A\ta b.txt\nM\tm.c\nD\td.c\nR100\told.c\tnew.c\n", 3);
    ASSERT_TRUE(out.find("4 files") != std::string::npos);
    ASSERT_TRUE(out.find("+ new") != std::string::npos);
    ASSERT_TRUE(out.find("a b.txt") != std::string::npos);
    ASSERT_TRUE(out.find("- deleted") != std::string::npos);
    ASSERT_TRUE(out.find("and 1 more") != std::string::npos);
    ASSERT_TRUE(GitHubIntegration::format_staged_files("R100\told.c\tnew.c\n").find("old.c → new.c") != std::string::npos);
}
