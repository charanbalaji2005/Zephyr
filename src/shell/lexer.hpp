#pragma once
// zephyr-shell / lexer.hpp
//
// Tokenizes one command line. Handles single/double quoting, backslash
// escapes, and the operator set from the spec: | ; & && || > >> < 2> 2>>
// &> &>>. This is a real tokenizer, not a whitespace split() — quoted
// operators and spaces inside words are handled correctly (see
// tests/test_shell_lexer.cpp).

#include "ast.hpp"
#include <string>
#include <vector>

namespace zephyr::shell {

enum class TokenType {
    Word,
    Pipe, Semicolon, Background, And, Or,
    RedirOut, RedirAppend, RedirIn, RedirErr, RedirErrAppend, RedirAll, RedirAllAppend,
    End
};

struct Token {
    TokenType type;
    Word word; // populated only when type == Word
};

class Lexer {
public:
    explicit Lexer(std::string input);

    // Tokenizes the whole line. On a quoting error (unterminated ' or "),
    // returns an empty vector and sets *error.
    std::vector<Token> tokenize(std::string* error = nullptr);

private:
    std::string input_;
};

// Splits multi-line input (a pasted block) into complete commands, one per
// entry. Comments and blank lines are dropped, backslash-newline and lines
// ending in | && || are joined, and newlines inside quotes or $(...) stay.
std::vector<std::string> split_commands(const std::string& script);

// True if the text uses shell syntax this shell doesn't implement (heredocs,
// if/for/while/case, functions, assignments, groups). Running such a block
// line by line would execute guarded commands unconditionally, so callers
// must hand it to bash whole.
bool needs_posix_shell(const std::string& script);

// Wraps text in single quotes for use as one shell word.
std::string single_quote(const std::string& text);

} // namespace zephyr::shell
