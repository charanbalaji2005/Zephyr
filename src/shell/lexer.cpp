// zephyr-shell / lexer.cpp
#include "lexer.hpp"

#include <cctype>

namespace zephyr::shell {

Lexer::Lexer(std::string input) : input_(std::move(input)) {}

std::vector<Token> Lexer::tokenize(std::string* error) {
    std::vector<Token> tokens;
    const std::size_t len = input_.size();
    std::size_t pos = 0;

    Word current_word;
    std::string expand_buf;
    bool in_word = false;
    int subst_depth = 0; // nesting depth of unclosed, unquoted $( ... )

    auto flush_expand_buf = [&]() {
        if (!expand_buf.empty()) {
            current_word.push_back(WordPart{expand_buf, false});
            expand_buf.clear();
        }
    };
    auto push_literal_char = [&](char c) {
        flush_expand_buf();
        current_word.push_back(WordPart{std::string(1, c), true});
    };
    auto finish_word = [&]() {
        flush_expand_buf();
        if (!current_word.empty()) {
            tokens.push_back(Token{TokenType::Word, current_word});
            current_word.clear();
        }
        in_word = false;
    };

    while (pos < len) {
        char c = input_[pos];

        if (!in_word) {
            if (c == ' ' || c == '\t') { pos++; continue; }
            if (c == '#') { break; } // comment: rest of line ignored
            if (c == '\n') { finish_word(); tokens.push_back(Token{TokenType::Semicolon, {}}); pos++; continue; }
            if (c == '|') {
                if (pos + 1 < len && input_[pos + 1] == '|') { tokens.push_back(Token{TokenType::Or, {}}); pos += 2; }
                else { tokens.push_back(Token{TokenType::Pipe, {}}); pos += 1; }
                continue;
            }
            if (c == '&') {
                if (pos + 1 < len && input_[pos + 1] == '&') { tokens.push_back(Token{TokenType::And, {}}); pos += 2; }
                else if (pos + 1 < len && input_[pos + 1] == '>') {
                    if (pos + 2 < len && input_[pos + 2] == '>') { tokens.push_back(Token{TokenType::RedirAllAppend, {}}); pos += 3; }
                    else { tokens.push_back(Token{TokenType::RedirAll, {}}); pos += 2; }
                } else { tokens.push_back(Token{TokenType::Background, {}}); pos += 1; }
                continue;
            }
            if (c == ';') { tokens.push_back(Token{TokenType::Semicolon, {}}); pos += 1; continue; }
            if (c == '>') {
                if (pos + 1 < len && input_[pos + 1] == '>') { tokens.push_back(Token{TokenType::RedirAppend, {}}); pos += 2; }
                else { tokens.push_back(Token{TokenType::RedirOut, {}}); pos += 1; }
                continue;
            }
            if (c == '<') { tokens.push_back(Token{TokenType::RedirIn, {}}); pos += 1; continue; }
            if (c == '2' && pos + 1 < len && input_[pos + 1] == '>') {
                if (pos + 2 < len && input_[pos + 2] == '>') { tokens.push_back(Token{TokenType::RedirErrAppend, {}}); pos += 3; }
                else { tokens.push_back(Token{TokenType::RedirErr, {}}); pos += 2; }
                continue;
            }
            in_word = true; // fall through: this char starts a word
        }

        // --- word-building region ---

        // Track $( ... ) nesting so that spaces and operator characters
        // *inside* an unquoted command substitution don't end the word —
        // "echo $(echo a b)" must lex as two words (echo, $(echo a b)),
        // not four.
        if (c == '$' && pos + 1 < len && input_[pos + 1] == '(') {
            expand_buf.push_back('$');
            expand_buf.push_back('(');
            pos += 2;
            subst_depth++;
            continue;
        }
        if (subst_depth > 0) {
            if (c == '(') { expand_buf.push_back(c); pos++; subst_depth++; continue; }
            if (c == ')') { expand_buf.push_back(c); pos++; subst_depth--; continue; }
            if (c != '\'' && c != '"' && c != '\\') {
                // Any other character (including whitespace and the
                // operator characters) while inside an unclosed $(...):
                // accumulate literally rather than treating it as a
                // delimiter. Quotes/backslash still fall through to the
                // normal handling below so quoting still works inside a
                // substitution, e.g. $(echo "a b").
                expand_buf.push_back(c);
                pos++;
                continue;
            }
        }

        if (c == '\'') {
            pos++; // consume opening quote
            std::string lit;
            while (pos < len && input_[pos] != '\'') { lit.push_back(input_[pos]); pos++; }
            if (pos >= len) { if (error) *error = "unterminated single quote"; return {}; }
            pos++; // consume closing quote
            flush_expand_buf();
            current_word.push_back(WordPart{lit, true});
            continue;
        }
        if (c == '"') {
            pos++; // consume opening quote
            while (pos < len && input_[pos] != '"') {
                char dc = input_[pos];
                if (dc == '\\' && pos + 1 < len &&
                    (input_[pos + 1] == '"' || input_[pos + 1] == '\\' || input_[pos + 1] == '$')) {
                    push_literal_char(input_[pos + 1]);
                    pos += 2;
                    continue;
                }
                expand_buf.push_back(dc);
                pos++;
            }
            if (pos >= len) { if (error) *error = "unterminated double quote"; return {}; }
            pos++; // consume closing quote
            continue;
        }
        if (c == '\\') {
            if (pos + 1 < len) { push_literal_char(input_[pos + 1]); pos += 2; continue; }
            pos++; // trailing backslash at end of input: drop it
            continue;
        }
        if (c == ' ' || c == '\t' || c == '\n' || c == '|' || c == '&' || c == ';' || c == '>' || c == '<') {
            finish_word();
            continue; // reprocess this char now that in_word == false
        }
        expand_buf.push_back(c);
        pos++;
    }

    if (subst_depth > 0) {
        if (error) *error = "unterminated command substitution: missing ')'";
        return {};
    }

    finish_word();
    tokens.push_back(Token{TokenType::End, {}});
    return tokens;
}

namespace {

bool is_blank(char c) { return c == ' ' || c == '\t'; }

// Last characters show that the command continues on the next line.
bool ends_with_operator(const std::string& s) {
    const std::size_t e = s.find_last_not_of(" \t");
    if (e == std::string::npos) return false;
    return s[e] == '|' || (s[e] == '&' && e > 0 && s[e - 1] == '&');
}

} // namespace

std::vector<std::string> split_commands(const std::string& script) {
    std::vector<std::string> out;
    std::string cur;
    char quote = 0;
    int depth = 0; // unclosed $( ... )
    auto finish = [&]() {
        const std::size_t b = cur.find_first_not_of(" \t");
        if (b != std::string::npos) {
            out.push_back(cur.substr(b, cur.find_last_not_of(" \t") - b + 1));
        }
        cur.clear();
    };
    for (std::size_t i = 0; i < script.size(); ++i) {
        const char c = script[i];
        const char next = i + 1 < script.size() ? script[i + 1] : '\0';
        if (quote == '\'') {
            cur.push_back(c);
            if (c == '\'') quote = 0;
            continue;
        }
        if (c == '\\') {
            if (next == '\n') { ++i; continue; } // line continuation
            cur.push_back(c);
            if (next) { cur.push_back(next); ++i; }
            continue;
        }
        if (quote == '"') {
            cur.push_back(c);
            if (c == '"') quote = 0;
            continue;
        }
        if (c == '\'' || c == '"') { quote = c; cur.push_back(c); continue; }
        if (c == '$' && next == '(') { depth++; cur += "$("; ++i; continue; }
        if (depth > 0 && c == '(') depth++;
        if (depth > 0 && c == ')') depth--;
        if (c == '#' && (cur.empty() || is_blank(cur.back()) || cur.back() == ';' || cur.back() == '\n')) {
            while (i + 1 < script.size() && script[i + 1] != '\n') ++i;
            continue;
        }
        if (c == '\n' && depth == 0) {
            if (ends_with_operator(cur)) cur.push_back(' ');
            else finish();
            continue;
        }
        cur.push_back(c);
    }
    finish();
    return out;
}

bool needs_posix_shell(const std::string& script) {
    char quote = 0;
    bool command_pos = true; // at a place where a command name may start
    for (std::size_t i = 0; i < script.size(); ++i) {
        const char c = script[i];
        const char next = i + 1 < script.size() ? script[i + 1] : '\0';
        if (quote) {
            if (c == '\\' && quote == '"') ++i;
            else if (c == quote) quote = 0;
            continue;
        }
        if (c == '\n' || c == ';' || c == '|' || c == '&') { command_pos = true; continue; }
        if (is_blank(c)) continue;
        if (c == '#' && (i == 0 || is_blank(script[i - 1]) || script[i - 1] == '\n' || script[i - 1] == ';')) {
            while (i + 1 < script.size() && script[i + 1] != '\n') ++i;
            continue;
        }
        if (c == '<' && next == '<') return true;
        if (command_pos) {
            command_pos = false;
            if (c == '(' || c == '{') return true;
            std::size_t e = i;
            while (e < script.size() && (std::isalnum(static_cast<unsigned char>(script[e])) || script[e] == '_')) ++e;
            const std::string word = script.substr(i, e - i);
            if (e > i && e < script.size() && !std::isdigit(static_cast<unsigned char>(word[0])) &&
                (script[e] == '=' || script[e] == '(')) return true;
            for (const char* kw : {"if", "for", "while", "until", "case", "select", "function"}) {
                if (word == kw && (e == script.size() || is_blank(script[e]) || script[e] == '\n')) return true;
            }
            if (script.compare(i, 2, "[[") == 0) return true;
        }
        if (c == '\\') { ++i; continue; }
        if (c == '\'' || c == '"') quote = c;
    }
    return false;
}

std::string single_quote(const std::string& text) {
    std::string out = "'";
    for (char c : text) {
        if (c == '\'') out += "'\\''";
        else out.push_back(c);
    }
    return out + "'";
}

} // namespace zephyr::shell
