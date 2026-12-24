#pragma once
// src/gui/ZshIntegration.hpp
//
// Kitty-style shell integration for zsh. When a pane launches zsh and the
// "zsh look" is on, Zephyr points ZDOTDIR at a generated config dir whose
// .zshrc first sources the user's own ~/.zshrc and then layers on the
// Zephyr prompt (two-line powerline, git, exit status, timings), fast
// completion, autosuggestions / syntax highlighting when installed, OSC 7
// cwd reporting, and the zephyr-critter greeting.

#include "PtyBridge.hpp"

namespace zephyr::gui::zsh {

// Adds ZDOTDIR / ZEPHYR_* variables to `spec` if it launches zsh and the
// integration is enabled. Writes the rc files on first use.
void apply(LaunchSpec& spec);

// Path of the zephyr-critter binary (next to zephyr-terminal, else PATH).
QString critterPath();

// True if a Nerd Font is installed (powerline glyphs in the prompt).
bool haveNerdFont();
QString nerdFontFamily();

} // namespace zephyr::gui::zsh
