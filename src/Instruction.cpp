#include "Instruction.h"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <sstream>

uint64_t count_loc(const std::vector<Instruction> &instructions) {
    uint64_t loc = 0;
    for (const auto &instruction : instructions) {
        if (instruction.opcode == FOR)
            loc += static_cast<uint64_t>(instruction.argument.loop_count) * count_loc(instruction.argument.body);
        else
            ++loc;
    }
    return loc;
}

namespace {
std::string trim(const std::string &s) {
    const auto b = s.find_first_not_of(" \t\r\n");
    if (b == std::string::npos) return "";
    return s.substr(b, s.find_last_not_of(" \t\r\n") - b + 1);
}

bool is_identifier(const std::string &s) {
    if (s.empty() || !(std::isalpha(static_cast<unsigned char>(s[0])) || s[0] == '_')) return false;
    return std::all_of(s.begin(), s.end(), [](char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_'; });
}

bool parse_uint(const std::string &s, uint64_t &out, const int base, const uint64_t max) {
    if (s.empty()) return false;
    const auto [end, ec] = std::from_chars(s.data(), s.data() + s.size(), out, base);
    return ec == std::errc() && end == s.data() + s.size() && out <= max;
}

// decimal literal clamped into [0, max]: "70000" -> 65535, "-5" -> 0. false only if it isn't a number at all
bool parse_clamped(const std::string &s, uint64_t &out, const uint64_t max) {
    const bool negative = !s.empty() && s[0] == '-';
    const std::string digits = negative ? s.substr(1) : s;
    if (digits.empty() || !std::all_of(digits.begin(), digits.end(), [](unsigned char c) { return std::isdigit(c); }))
        return false;
    if (negative) { // below the range
        out = 0;
        return true;
    }
    uint64_t v = 0;
    const auto [end, ec] = std::from_chars(digits.data(), digits.data() + digits.size(), v);
    if (ec == std::errc::result_out_of_range) { // too big even for 64 bits
        out = max;
        return true;
    }
    if (ec != std::errc()) return false;
    out = std::min(v, max);
    return true;
}

// "0x500" / "0X500" / "500" (hex either way)
bool parse_address(std::string s, uint64_t &out) {
    if (s.size() > 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) s = s.substr(2);
    return parse_uint(s, out, 16, UINT64_MAX);
}

// an operand is either a variable name or a uint16 literal
bool parse_operand(const std::string &s, bool &is_var, std::string &name, uint16_t &value) {
    uint64_t v = 0;
    const bool looks_numeric = !s.empty() && (std::isdigit(static_cast<unsigned char>(s[0])) ||
                                              (s[0] == '-' && s.size() > 1 && std::isdigit(static_cast<unsigned char>(s[1]))));
    if (looks_numeric) {
        if (!parse_clamped(s, v, UINT16_MAX)) return false;
        is_var = false;
        value = static_cast<uint16_t>(v);
        return true;
    }
    if (!is_identifier(s)) return false;
    is_var = true;
    name = s;
    return true;
}

// splits on ';' that are not inside "..."
std::vector<std::string> split_statements(const std::string &text) {
    std::vector<std::string> out;
    std::string cur;
    bool in_quotes = false;
    for (const char c : text) {
        if (c == '"') in_quotes = !in_quotes;
        if (c == ';' && !in_quotes) {
            out.push_back(cur);
            cur.clear();
        } else
            cur += c;
    }
    out.push_back(cur);
    return out;
}

bool parse_print(const std::string &rest, Instruction &ins) {
    if (rest.size() < 2 || rest.front() != '(' || rest.back() != ')') return false;
    const std::string inner = trim(rest.substr(1, rest.size() - 2));
    if (inner.empty() || inner[0] != '"') return false;
    const auto close = inner.find('"', 1);
    if (close == std::string::npos) return false;

    std::string msg;
    for (const char c : inner.substr(1, close - 1)) { // msg is a printf format: literal % must be doubled
        if (c == '%') msg += '%';
        msg += c;
    }
    const std::string tail = trim(inner.substr(close + 1));
    if (!tail.empty()) {
        if (tail[0] != '+') return false;
        const std::string var = trim(tail.substr(1));
        if (!is_identifier(var)) return false;
        msg += "%d";
        ins.argument.msg_vars = {var};
    }
    ins.argument.msg = msg;
    return true;
}

bool parse_statement(const std::string &raw, Instruction &ins) {
    const std::string stmt = trim(raw);
    const auto split_at = stmt.find_first_of(" \t(");
    std::string op = stmt.substr(0, split_at);
    std::transform(op.begin(), op.end(), op.begin(), [](unsigned char c) { return std::toupper(c); });
    std::string rest = split_at == std::string::npos ? "" : trim(stmt.substr(split_at));
    auto &arg = ins.argument;

    if (op == "PRINT") {
        ins.opcode = PRINT;
        return parse_print(rest, ins);
    }

    // everything else: whitespace-separated words, tolerating DECLARE(x, 5) style as well
    for (char &c : rest)
        if (c == ',' || c == '(' || c == ')') c = ' ';
    std::vector<std::string> w;
    std::istringstream in(rest);
    for (std::string word; in >> word;) w.push_back(word);

    uint64_t n = 0;
    bool is_var = false;
    std::string name;
    uint16_t value = 0;

    if (op == "DECLARE") {
        ins.opcode = DECLARE;
        if (w.size() != 2 || !is_identifier(w[0]) || !parse_clamped(w[1], n, UINT16_MAX)) return false;        
        arg.var_name = w[0];
        arg.value = static_cast<uint16_t>(n);
        return true;
    }
    if (op == "ADD" || op == "SUBTRACT") {
        ins.opcode = op == "ADD" ? ADD : SUBTRACT;
        if (w.size() != 3 || !is_identifier(w[0])) return false;
        arg.var1_name = w[0];
        if (!parse_operand(w[1], is_var, name, value)) return false;
        if (is_var) { arg.arg_config |= 0b10; arg.var2_name = name; } else arg.var2_value = value;
        if (!parse_operand(w[2], is_var, name, value)) return false;
        if (is_var) { arg.arg_config |= 0b01; arg.var3_name = name; } else arg.var3_value = value;
        return true;
    }
    if (op == "READ") {
        ins.opcode = READ;
        if (w.size() != 2 || !is_identifier(w[0]) || !parse_address(w[1], arg.address)) return false;
        arg.var_name = w[0];
        return true;
    }
    if (op == "WRITE") {
        ins.opcode = WRITE;
        if (w.size() != 2 || !parse_address(w[0], arg.address)) return false;
        if (!parse_operand(w[1], is_var, name, value)) return false;
        arg.write_value_is_var = is_var;
        arg.write_var_name = name;
        arg.write_value = value;
        return true;
    }
    if (op == "SLEEP") {
        ins.opcode = SLEEP;
        if (w.size() != 1 || !parse_clamped(w[0], n, UINT8_MAX)) return false;
        arg.sleep_arg = static_cast<uint8_t>(n);
        return true;
    }
    return false; // unknown opcode (FOR is not supported in screen -c)
}
} // namespace

std::optional<std::vector<Instruction>> parse_instructions(const std::string &text, const size_t max_count) {
    std::vector<Instruction> out;
    for (const auto &raw : split_statements(text)) {
        if (trim(raw).empty()) continue; // tolerate a trailing ';'
        Instruction ins{};
        if (!parse_statement(raw, ins)) return std::nullopt;
        out.push_back(std::move(ins));
    }
    if (out.empty() || out.size() > max_count) return std::nullopt;
    return out;
}