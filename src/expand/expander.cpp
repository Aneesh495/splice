#include "expand/expander.hpp"
#include "expand/glob.hpp"
#include "expand/pattern.hpp"

#include <algorithm>
#include <cctype>
#include <fnmatch.h>
#include <glob.h>
#include <limits>
#include <sstream>

namespace splice_shell::expand {
namespace {

bool is_special_parameter(char value) {
  return value == '?' || value == '$' || value == '!' || value == '#' ||
         value == '@' || value == '*' || value == '-' ||
         std::isdigit(static_cast<unsigned char>(value));
}

bool has_pattern(std::string_view value) {
  bool escaped = false;
  for (char value_char : value) {
    if (escaped) {
      escaped = false;
    } else if (value_char == '\\') {
      escaped = true;
    } else if (value_char == '*' || value_char == '?' || value_char == '[') {
      return true;
    }
  }
  return false;
}

std::string join_values(const std::vector<std::string>& values, std::string_view separator) {
  std::string result;
  for (std::size_t index = 0; index < values.size(); ++index) {
    if (index != 0) result += separator;
    result += values[index];
  }
  return result;
}

class ArithmeticParser {
 public:
  explicit ArithmeticParser(std::string_view text, ShellState* state = nullptr)
      : text_(text), state_(state) {}

  bool run(long long& result) {
    skip();
    if (index_ >= text_.size()) {
      result = 0;
      return true;
    }
    result = parse_comma();
    skip();
    return !error_ && index_ == text_.size();
  }

 private:
  void skip() {
    while (index_ < text_.size() && std::isspace(static_cast<unsigned char>(text_[index_])) != 0) {
      ++index_;
    }
  }

  char peek() const {
    return index_ < text_.size() ? text_[index_] : '\0';
  }

  bool match(std::string_view prefix) {
    skip();
    if (text_.substr(index_).starts_with(prefix)) {
      index_ += prefix.size();
      return true;
    }
    return false;
  }

  long long parse_comma() {
    long long value = parse_assignment();
    while (match(",")) {
      value = parse_assignment();
    }
    return value;
  }

  long long parse_assignment() {
    skip();
    const std::size_t saved_index = index_;
    std::string var_name;
    bool has_subscript = false;
    long long subscript = 0;

    if (parse_variable_target(var_name, has_subscript, subscript)) {
      skip();
      std::string op;
      const std::string_view assign_ops[] = {
          "+=", "-=", "*=", "/=", "%=", "<<=", ">>=", "&=", "^=", "|=", "="};
      for (const auto& candidate : assign_ops) {
        if (text_.substr(index_).starts_with(candidate)) {
          op = candidate;
          index_ += candidate.size();
          break;
        }
      }
      if (!op.empty()) {
        const long long right = parse_assignment();
        long long current_val = 0;
        if (state_ != nullptr) {
          std::string str_val = has_subscript
                                    ? state_->get_array_element(var_name, static_cast<std::size_t>(subscript))
                                    : state_->value(var_name);
          if (!str_val.empty()) {
            ArithmeticParser(str_val, state_).run(current_val);
          }
        }
        long long new_val = right;
        if (op == "+=") new_val = current_val + right;
        else if (op == "-=") new_val = current_val - right;
        else if (op == "*=") new_val = current_val * right;
        else if (op == "/=") {
          if (right == 0) { error_ = true; return 0; }
          new_val = current_val / right;
        } else if (op == "%=") {
          if (right == 0) { error_ = true; return 0; }
          new_val = current_val % right;
        } else if (op == "<<=") new_val = current_val << right;
        else if (op == ">>=") new_val = current_val >> right;
        else if (op == "&=") new_val = current_val & right;
        else if (op == "^=") new_val = current_val ^ right;
        else if (op == "|=") new_val = current_val | right;

        if (state_ != nullptr) {
          if (has_subscript) {
            state_->set_array_element(var_name, static_cast<std::size_t>(subscript), std::to_string(new_val));
          } else {
            state_->set(var_name, std::to_string(new_val));
          }
        }
        return new_val;
      }
    }
    index_ = saved_index;
    return parse_conditional();
  }

  bool parse_variable_target(std::string& name, bool& has_subscript, long long& subscript) {
    skip();
    if (index_ >= text_.size() || (!std::isalpha(static_cast<unsigned char>(text_[index_])) && text_[index_] != '_')) {
      return false;
    }
    const std::size_t start = index_;
    while (index_ < text_.size() && (std::isalnum(static_cast<unsigned char>(text_[index_])) || text_[index_] == '_')) {
      ++index_;
    }
    name = std::string(text_.substr(start, index_ - start));
    skip();
    if (peek() == '[') {
      ++index_;
      has_subscript = true;
      subscript = parse_comma();
      skip();
      if (peek() != ']') {
        error_ = true;
        return false;
      }
      ++index_;
    } else {
      has_subscript = false;
    }
    return true;
  }

  long long parse_conditional() {
    long long cond = parse_logical_or();
    skip();
    if (match("?")) {
      const long long if_true = parse_comma();
      skip();
      if (!match(":")) {
        error_ = true;
        return 0;
      }
      const long long if_false = parse_conditional();
      return cond != 0 ? if_true : if_false;
    }
    return cond;
  }

  long long parse_logical_or() {
    long long value = parse_logical_and();
    while (match("||")) {
      const long long right = parse_logical_and();
      value = (value != 0 || right != 0) ? 1 : 0;
    }
    return value;
  }

  long long parse_logical_and() {
    long long value = parse_bitwise_or();
    while (match("&&")) {
      const long long right = parse_bitwise_or();
      value = (value != 0 && right != 0) ? 1 : 0;
    }
    return value;
  }

  long long parse_bitwise_or() {
    long long value = parse_bitwise_xor();
    while (peek() == '|' && (index_ + 1 >= text_.size() || text_[index_ + 1] != '|')) {
      ++index_;
      const long long right = parse_bitwise_xor();
      value |= right;
    }
    return value;
  }

  long long parse_bitwise_xor() {
    long long value = parse_bitwise_and();
    while (peek() == '^') {
      ++index_;
      const long long right = parse_bitwise_and();
      value ^= right;
    }
    return value;
  }

  long long parse_bitwise_and() {
    long long value = parse_equality();
    while (peek() == '&' && (index_ + 1 >= text_.size() || text_[index_ + 1] != '&')) {
      ++index_;
      const long long right = parse_equality();
      value &= right;
    }
    return value;
  }

  long long parse_equality() {
    long long value = parse_relational();
    while (true) {
      if (match("==")) {
        value = (value == parse_relational()) ? 1 : 0;
      } else if (match("!=")) {
        value = (value != parse_relational()) ? 1 : 0;
      } else {
        break;
      }
    }
    return value;
  }

  long long parse_relational() {
    long long value = parse_shift();
    while (true) {
      if (match("<=")) {
        value = (value <= parse_shift()) ? 1 : 0;
      } else if (match(">=")) {
        value = (value >= parse_shift()) ? 1 : 0;
      } else if (peek() == '<' && (index_ + 1 >= text_.size() || text_[index_ + 1] != '<')) {
        ++index_;
        value = (value < parse_shift()) ? 1 : 0;
      } else if (peek() == '>' && (index_ + 1 >= text_.size() || text_[index_ + 1] != '>')) {
        ++index_;
        value = (value > parse_shift()) ? 1 : 0;
      } else {
        break;
      }
    }
    return value;
  }

  long long parse_shift() {
    long long value = parse_additive();
    while (true) {
      if (match("<<")) {
        const long long right = parse_additive();
        value = value << right;
      } else if (match(">>")) {
        const long long right = parse_additive();
        value = value >> right;
      } else {
        break;
      }
    }
    return value;
  }

  long long parse_additive() {
    long long value = parse_multiplicative();
    while (true) {
      skip();
      if (peek() == '+' && (index_ + 1 >= text_.size() || (text_[index_ + 1] != '+' && text_[index_ + 1] != '='))) {
        ++index_;
        const long long right = parse_multiplicative();
        if (__builtin_add_overflow(value, right, &value)) error_ = true;
      } else if (peek() == '-' && (index_ + 1 >= text_.size() || (text_[index_ + 1] != '-' && text_[index_ + 1] != '='))) {
        ++index_;
        const long long right = parse_multiplicative();
        if (__builtin_sub_overflow(value, right, &value)) error_ = true;
      } else {
        break;
      }
    }
    return value;
  }

  long long parse_multiplicative() {
    long long value = parse_power();
    while (true) {
      skip();
      if (peek() == '*' && (index_ + 1 >= text_.size() || (text_[index_ + 1] != '*' && text_[index_ + 1] != '='))) {
        ++index_;
        const long long right = parse_power();
        if (__builtin_mul_overflow(value, right, &value)) error_ = true;
      } else if (peek() == '/' && (index_ + 1 >= text_.size() || text_[index_ + 1] != '=')) {
        ++index_;
        const long long right = parse_power();
        if (right == 0) { error_ = true; return 0; }
        value /= right;
      } else if (peek() == '%' && (index_ + 1 >= text_.size() || text_[index_ + 1] != '=')) {
        ++index_;
        const long long right = parse_power();
        if (right == 0) { error_ = true; return 0; }
        value %= right;
      } else {
        break;
      }
    }
    return value;
  }

  long long parse_power() {
    long long value = parse_unary();
    if (match("**")) {
      const long long exponent = parse_power();
      if (exponent < 0) return 0;
      long long result = 1;
      long long base = value;
      long long exp = exponent;
      while (exp > 0) {
        if (exp % 2 == 1) result *= base;
        base *= base;
        exp /= 2;
      }
      return result;
    }
    return value;
  }

  long long parse_unary() {
    skip();
    if (match("++")) {
      std::string name;
      bool has_subscript = false;
      long long subscript = 0;
      if (!parse_variable_target(name, has_subscript, subscript)) {
        error_ = true;
        return 0;
      }
      long long val = get_var(name, has_subscript, subscript) + 1;
      set_var(name, has_subscript, subscript, val);
      return val;
    }
    if (match("--")) {
      std::string name;
      bool has_subscript = false;
      long long subscript = 0;
      if (!parse_variable_target(name, has_subscript, subscript)) {
        error_ = true;
        return 0;
      }
      long long val = get_var(name, has_subscript, subscript) - 1;
      set_var(name, has_subscript, subscript, val);
      return val;
    }
    if (match("+")) return parse_unary();
    if (match("-")) return -parse_unary();
    if (match("~")) return ~parse_unary();
    if (match("!")) return parse_unary() == 0 ? 1 : 0;
    return parse_postfix();
  }

  long long parse_postfix() {
    const std::size_t start = index_;
    std::string name;
    bool has_subscript = false;
    long long subscript = 0;
    if (parse_variable_target(name, has_subscript, subscript)) {
      if (match("++")) {
        const long long val = get_var(name, has_subscript, subscript);
        set_var(name, has_subscript, subscript, val + 1);
        return val;
      }
      if (match("--")) {
        const long long val = get_var(name, has_subscript, subscript);
        set_var(name, has_subscript, subscript, val - 1);
        return val;
      }
      index_ = start;
    }
    return parse_primary();
  }

  long long get_var(const std::string& name, bool has_subscript, long long subscript) {
    if (state_ == nullptr) return 0;
    std::string str_val = has_subscript
                              ? state_->get_array_element(name, static_cast<std::size_t>(subscript))
                              : state_->value(name);
    if (str_val.empty()) return 0;
    long long result = 0;
    ArithmeticParser(str_val, state_).run(result);
    return result;
  }

  void set_var(const std::string& name, bool has_subscript, long long subscript, long long val) {
    if (state_ == nullptr) return;
    if (has_subscript) {
      state_->set_array_element(name, static_cast<std::size_t>(subscript), std::to_string(val));
    } else {
      state_->set(name, std::to_string(val));
    }
  }

  long long parse_primary() {
    skip();
    if (match("(")) {
      const long long value = parse_comma();
      skip();
      if (!match(")")) {
        error_ = true;
        return 0;
      }
      return value;
    }

    if (index_ < text_.size() && (std::isalpha(static_cast<unsigned char>(text_[index_])) || text_[index_] == '_')) {
      std::string name;
      bool has_subscript = false;
      long long subscript = 0;
      if (parse_variable_target(name, has_subscript, subscript)) {
        return get_var(name, has_subscript, subscript);
      }
      error_ = true;
      return 0;
    }

    const std::size_t start = index_;
    if (match("0x") || match("0X")) {
      const std::size_t hex_start = index_;
      while (index_ < text_.size() && std::isxdigit(static_cast<unsigned char>(text_[index_])) != 0) ++index_;
      if (hex_start == index_) { error_ = true; return 0; }
      try {
        return std::stoll(std::string(text_.substr(hex_start, index_ - hex_start)), nullptr, 16);
      } catch (...) {
        error_ = true;
        return 0;
      }
    }
    if (match("0b") || match("0B")) {
      const std::size_t bin_start = index_;
      while (index_ < text_.size() && (text_[index_] == '0' || text_[index_] == '1')) ++index_;
      if (bin_start == index_) { error_ = true; return 0; }
      long long val = 0;
      for (std::size_t i = bin_start; i < index_; ++i) {
        val = (val << 1) | (text_[i] - '0');
      }
      return val;
    }

    while (index_ < text_.size() && std::isdigit(static_cast<unsigned char>(text_[index_])) != 0) ++index_;
    if (start == index_) {
      error_ = true;
      return 0;
    }

    if (peek() == '#') {
      const std::string base_str(text_.substr(start, index_ - start));
      int base = 10;
      try {
        base = std::stoi(base_str);
      } catch (...) {
        error_ = true;
        return 0;
      }
      ++index_;
      long long val = 0;
      const std::size_t val_start = index_;
      while (index_ < text_.size() && (std::isalnum(static_cast<unsigned char>(text_[index_])) || text_[index_] == '@' || text_[index_] == '_')) {
        char ch = text_[index_];
        int digit = 0;
        if (ch >= '0' && ch <= '9') digit = ch - '0';
        else if (ch >= 'a' && ch <= 'z') digit = ch - 'a' + 10;
        else if (ch >= 'A' && ch <= 'Z') digit = ch - 'A' + 36;
        else if (ch == '@') digit = 62;
        else if (ch == '_') digit = 63;
        else break;
        if (digit >= base) { error_ = true; return 0; }
        val = val * base + digit;
        ++index_;
      }
      if (val_start == index_) { error_ = true; return 0; }
      return val;
    }

    const std::string num_str(text_.substr(start, index_ - start));
    try {
      if (num_str.size() > 1 && num_str.front() == '0') {
        for (char ch : num_str) {
          if (ch < '0' || ch > '7') {
            error_ = true;
            return 0;
          }
        }
        return std::stoll(num_str, nullptr, 8);
      }
      return std::stoll(num_str, nullptr, 10);
    } catch (const std::out_of_range&) {
      // 2^63 is outside long long, but bash accepts that decimal and yields
      // LLONG_MIN, including when a unary minus is applied to it.
      if (num_str == "9223372036854775808") {
        return std::numeric_limits<long long>::min();
      }
      error_ = true;
      return 0;
    } catch (...) {
      error_ = true;
      return 0;
    }
  }

  std::string_view text_;
  std::size_t index_{0};
  bool error_{false};
  ShellState* state_{nullptr};
};

}  // namespace

bool evaluate_arithmetic(std::string_view expression, long long& value, ShellState* state) {
  return ArithmeticParser(expression, state).run(value);
}

std::string Expander::trim_pattern(std::string value, std::string_view pattern,
                                   bool longest, bool prefix) const {
  std::string result = value;
  if (prefix) {
    for (std::size_t length = 0; length <= value.size(); ++length) {
      const std::string candidate = value.substr(0, length);
      if (fnmatch(std::string(pattern).c_str(), candidate.c_str(), 0) == 0) {
        result = value.substr(length);
        if (!longest) break;
      }
    }
  } else {
    for (std::size_t length = 0; length <= value.size(); ++length) {
      const std::size_t start = value.size() - length;
      const std::string candidate = value.substr(start);
      if (fnmatch(std::string(pattern).c_str(), candidate.c_str(), 0) == 0) {
        result = value.substr(0, start);
        if (!longest) break;
      }
    }
  }
  return result;
}

std::vector<std::string> Expander::brace_expand(std::string_view word) const {
  std::size_t first_open = std::string_view::npos;
  int depth = 0;
  for (std::size_t i = 0; i < word.size(); ++i) {
    if (word[i] == '\\' && i + 1 < word.size()) {
      ++i;
      continue;
    }
    if (word[i] == '{') {
      if (depth == 0) first_open = i;
      ++depth;
    } else if (word[i] == '}' && depth > 0) {
      --depth;
      if (depth == 0) {
        const std::size_t close = i;
        const std::string_view inner = word.substr(first_open + 1, close - first_open - 1);

        const std::size_t dotdot = inner.find("..");
        if (dotdot != std::string_view::npos) {
          const std::size_t dotdot2 = inner.find("..", dotdot + 2);
          const std::string_view start_str = inner.substr(0, dotdot);
          const std::string_view end_str = dotdot2 == std::string_view::npos
                                               ? inner.substr(dotdot + 2)
                                               : inner.substr(dotdot + 2, dotdot2 - dotdot - 2);
          long long step = 1;
          if (dotdot2 != std::string_view::npos) {
            try {
              step = std::stoll(std::string(inner.substr(dotdot2 + 2)));
              if (step == 0) step = 1;
              if (step < 0) step = -step;
            } catch (...) {
              step = 1;
            }
          }

          bool is_numeric = true;
          for (std::size_t idx = 0; idx < start_str.size(); ++idx) {
            if (idx == 0 && (start_str[idx] == '-' || start_str[idx] == '+')) continue;
            if (!std::isdigit(static_cast<unsigned char>(start_str[idx]))) { is_numeric = false; break; }
          }
          for (std::size_t idx = 0; idx < end_str.size(); ++idx) {
            if (idx == 0 && (end_str[idx] == '-' || end_str[idx] == '+')) continue;
            if (!std::isdigit(static_cast<unsigned char>(end_str[idx]))) { is_numeric = false; break; }
          }

          if (is_numeric && !start_str.empty() && !end_str.empty()) {
            try {
              const long long start_num = std::stoll(std::string(start_str));
              const long long end_num = std::stoll(std::string(end_str));
              const bool pad = (start_str.starts_with("0") && start_str.size() > 1) ||
                               (end_str.starts_with("0") && end_str.size() > 1);
              const std::size_t width = std::max(start_str.size(), end_str.size());

              std::vector<std::string> sequence;
              if (start_num <= end_num) {
                for (long long v = start_num; v <= end_num; v += step) {
                  std::string s = std::to_string(v);
                  if (pad && s.size() < width) s.insert(0, width - s.size(), '0');
                  sequence.push_back(std::move(s));
                }
              } else {
                for (long long v = start_num; v >= end_num; v -= step) {
                  std::string s = std::to_string(v);
                  if (pad && s.size() < width) s.insert(0, width - s.size(), '0');
                  sequence.push_back(std::move(s));
                }
              }

              std::vector<std::string> results;
              const std::string_view prefix = word.substr(0, first_open);
              const std::string_view suffix = word.substr(close + 1);
              for (const auto& item : sequence) {
                const std::string combined = std::string(prefix) + item + std::string(suffix);
                auto expanded = brace_expand(combined);
                results.insert(results.end(), expanded.begin(), expanded.end());
              }
              return results;
            } catch (...) {}
          } else if (start_str.size() == 1 && end_str.size() == 1 &&
                     std::isalpha(static_cast<unsigned char>(start_str.front())) &&
                     std::isalpha(static_cast<unsigned char>(end_str.front()))) {
            const char start_c = start_str.front();
            const char end_c = end_str.front();
            std::vector<std::string> sequence;
            if (start_c <= end_c) {
              for (char c = start_c; c <= end_c; c = static_cast<char>(c + step)) {
                sequence.push_back(std::string(1, c));
              }
            } else {
              for (char c = start_c; c >= end_c; c = static_cast<char>(c - step)) {
                sequence.push_back(std::string(1, c));
              }
            }
            std::vector<std::string> results;
            const std::string_view prefix = word.substr(0, first_open);
            const std::string_view suffix = word.substr(close + 1);
            for (const auto& item : sequence) {
              const std::string combined = std::string(prefix) + item + std::string(suffix);
              auto expanded = brace_expand(combined);
              results.insert(results.end(), expanded.begin(), expanded.end());
            }
            return results;
          }
        }

        std::vector<std::string> alternatives;
        std::size_t alt_start = 0;
        int inner_depth = 0;
        for (std::size_t j = 0; j < inner.size(); ++j) {
          if (inner[j] == '{') ++inner_depth;
          else if (inner[j] == '}') --inner_depth;
          else if (inner[j] == ',' && inner_depth == 0) {
            alternatives.emplace_back(inner.substr(alt_start, j - alt_start));
            alt_start = j + 1;
          }
        }
        if (!alternatives.empty() || alt_start > 0) {
          alternatives.emplace_back(inner.substr(alt_start));
          std::vector<std::string> results;
          const std::string_view prefix = word.substr(0, first_open);
          const std::string_view suffix = word.substr(close + 1);
          for (const auto& alt : alternatives) {
            const std::string combined = std::string(prefix) + alt + std::string(suffix);
            auto expanded = brace_expand(combined);
            results.insert(results.end(), expanded.begin(), expanded.end());
          }
          return results;
        }
      }
    }
  }
  return {std::string(word)};
}


std::string Expander::expand_operand(std::string_view operand, std::string& error,
                                     bool pattern_operand) const {
  std::string result;
  auto append_literal = [&](std::string_view value) {
    for (char c : value) {
      if (pattern_operand && (c == '\\' || c == '*' || c == '?' || c == '[' || c == ']')) {
        result.push_back('\\');
      }
      result.push_back(c);
    }
  };
  bool had_unquoted = false;
  bool had_quoted = false;
  std::size_t index = 0;
  while (index < operand.size()) {
    const char value = operand[index];
    if (value == '\'') {
      ++index;
      const std::size_t start = index;
      while (index < operand.size() && operand[index] != '\'') ++index;
      append_literal(operand.substr(start, index - start));
      if (index < operand.size()) ++index;
      continue;
    }
    if (value == '"') {
      ++index;
      std::string inner;
      while (index < operand.size() && operand[index] != '"') {
        if (operand[index] == '\\' && index + 1 < operand.size()) {
          inner.push_back(operand[index]);
          inner.push_back(operand[index + 1]);
          index += 2;
          continue;
        }
        inner.push_back(operand[index]);
        ++index;
      }
      if (index < operand.size()) ++index;
      append_literal(expand_fragment(inner, true, had_unquoted, had_quoted, error, nullptr));
      if (!error.empty()) return {};
      continue;
    }
    if (pattern_operand && value == '\\' && index + 1 < operand.size()) {
      append_literal(operand.substr(index + 1, 1));
      index += 2;
      continue;
    }
    std::string plain;
    while (index < operand.size() && operand[index] != '\'' && operand[index] != '"') {
      if (operand[index] == '\\' && index + 1 < operand.size()) {
        if (pattern_operand) break;
        plain.push_back(operand[index]);
        plain.push_back(operand[index + 1]);
        index += 2;
        continue;
      }
      plain.push_back(operand[index]);
      ++index;
    }
    result += expand_fragment(plain, false, had_unquoted, had_quoted, error, nullptr);
    if (!error.empty()) return {};
  }
  return result;
}

std::string Expander::parameter(std::string_view expression, bool& defined,
                                std::string& error) const {
  defined = true;
  if (expression == "?") return std::to_string(state_.last_status);
  if (expression == "$") return std::to_string(state_.shell_pid);
  if (expression == "!") return std::to_string(state_.last_background_pid);
  if (expression == "#") return std::to_string(state_.positional.size());
  if (expression == "-") {
    // $- lists the single-letter options that are currently set.
    std::string flags;
    if (state_.option(ShellOption::Errexit)) flags.push_back('e');
    if (state_.option(ShellOption::Noglob)) flags.push_back('f');
    if (state_.option(ShellOption::Nounset)) flags.push_back('u');
    if (state_.option(ShellOption::Noclobber)) flags.push_back('C');
    defined = true;
    return flags;
  }
  if (expression == "@" || expression == "*") {
    // $* joins with the first character of IFS. An empty IFS joins with no
    // separator; an unset IFS joins with a space.
    std::string separator = " ";
    if (state_.is_set("IFS")) {
      const std::string ifs = state_.value("IFS");
      separator = ifs.empty() ? "" : ifs.substr(0, 1);
    }
    return join_values(state_.positional, separator);
  }
  if (!expression.empty() && std::isdigit(static_cast<unsigned char>(expression.front()))) {
    std::size_t digits = 0;
    while (digits < expression.size() &&
           std::isdigit(static_cast<unsigned char>(expression[digits])) != 0) {
      ++digits;
    }
    std::size_t number = 0;
    try {
      number = std::stoul(std::string(expression.substr(0, digits)));
    } catch (...) {
      error = "invalid positional parameter";
      return {};
    }
    std::string current;
    if (number == 0) {
      current = state_.value("0");
      defined = true;
    } else if (number <= state_.positional.size()) {
      current = state_.positional[number - 1];
      defined = true;
    } else {
      defined = false;
    }
    if (digits == expression.size()) return current;

    const std::string_view operation_view = expression.substr(digits);
    const std::string label(expression.substr(0, digits));
    if (operation_view.starts_with(":")) {
      const char second = operation_view.size() > 1 ? operation_view[1] : '\0';
      if (second != '-' && second != '=' && second != '?' && second != '+') {
        const std::string_view sub = operation_view.substr(1);
        const std::size_t colon2 = sub.find(':');
        long long offset = 0;
        long long len = -1;
        const bool length_given = colon2 != std::string_view::npos;
        if (length_given) {
          evaluate_arithmetic(sub.substr(0, colon2), offset, const_cast<ShellState*>(&state_));
          evaluate_arithmetic(sub.substr(colon2 + 1), len, const_cast<ShellState*>(&state_));
        } else {
          evaluate_arithmetic(sub, offset, const_cast<ShellState*>(&state_));
        }
        const long long cur_len = static_cast<long long>(current.size());
        if (offset < 0) offset = cur_len + offset;
        if (offset < 0) offset = 0;
        if (offset > cur_len) return {};
        if (!length_given) return current.substr(static_cast<std::size_t>(offset));
        if (len < 0) {
          // A negative length is an offset from the end, not "through the end".
          const long long end = cur_len + len;
          if (end < 0 || end < offset) {
            error = "substring expression < 0";
            return {};
          }
          if (end == offset) return {};
          len = end - offset;
        }
        return current.substr(static_cast<std::size_t>(offset), static_cast<std::size_t>(len));
      }
    }

    const bool colon = operation_view.front() == ':';
    if (operation_view.size() <= (colon ? 1u : 0u)) {
      error = "malformed parameter expansion name";
      return {};
    }
    const char action = operation_view[colon ? 1 : 0];
    const bool doubled = !colon && operation_view.size() > 1 &&
                         (operation_view.starts_with("##") || operation_view.starts_with("%%"));
    const std::string operand(operation_view.substr((colon ? 2 : 1) + (doubled ? 1 : 0)));
    const bool use_operand = !defined || (colon && current.empty());
    switch (action) {
      case '-': return use_operand ? operand : current;
      case '=':
        if (!use_operand) return current;
        error = "cannot assign to positional parameter: " + label;
        return {};
      case '?':
        if (use_operand) {
          error = operand.empty() ? "parameter is required: " + label : operand;
          return {};
        }
        return current;
      case '+': return use_operand ? std::string{} : operand;
      case '#': return trim_pattern(current, operand, operation_view.starts_with("##"), true);
      case '%': return trim_pattern(current, operand, operation_view.starts_with("%%"), false);
      default:
        error = "unsupported parameter operator";
        return {};
    }
  }

  if (expression.starts_with("#") && expression.size() > 1) {
    const std::string_view target_name = expression.substr(1);
    if (target_name == "@" || target_name == "*") {
      return std::to_string(state_.positional.size());
    }
    const std::size_t bracket = target_name.find('[');
    if (bracket != std::string_view::npos && target_name.ends_with("]")) {
      const std::string base(target_name.substr(0, bracket));
      const std::string_view sub = target_name.substr(bracket + 1, target_name.size() - bracket - 2);
      if (sub == "@" || sub == "*") {
        return std::to_string(state_.array_length(base));
      }
      long long idx = 0;
      if (evaluate_arithmetic(sub, idx, const_cast<ShellState*>(&state_))) {
        return std::to_string(state_.get_array_element(base, static_cast<std::size_t>(idx)).size());
      }
    }
    if (target_name.size() == 1 && is_special_parameter(target_name.front()) &&
        !std::isalpha(static_cast<unsigned char>(target_name.front()))) {
      bool special_defined = true;
      std::string special_error;
      const std::string value = parameter(target_name, special_defined, special_error);
      if (!special_error.empty()) {
        error = special_error;
        return {};
      }
      return std::to_string(value.size());
    }
    if (!target_name.empty() &&
        std::all_of(target_name.begin(), target_name.end(), [](char ch) {
          return std::isdigit(static_cast<unsigned char>(ch)) != 0;
        })) {
      bool positional_defined = true;
      std::string positional_error;
      const std::string value = parameter(target_name, positional_defined, positional_error);
      if (!positional_error.empty()) {
        error = positional_error;
        return {};
      }
      return std::to_string(value.size());
    }
    const auto* variable = state_.find(target_name);
    return std::to_string(variable == nullptr ? 0 : variable->value.size());
  }

  if (expression.starts_with("!") && expression.size() > 1) {
    const std::string_view target_name = expression.substr(1);
    const std::size_t bracket = target_name.find('[');
    if (bracket != std::string_view::npos && target_name.ends_with("]")) {
      const std::string base(target_name.substr(0, bracket));
      const std::string_view sub = target_name.substr(bracket + 1, target_name.size() - bracket - 2);
      if (sub == "@" || sub == "*") {
        const auto* arr = state_.get_array(base);
        if (arr != nullptr) {
          std::vector<std::string> indices;
          for (std::size_t i = 0; i < arr->size(); ++i) indices.push_back(std::to_string(i));
          return join_values(indices, " ");
        }
        const auto* assoc = state_.get_assoc_array(base);
        if (assoc != nullptr) {
          std::vector<std::string> keys;
          for (const auto& [k, v] : *assoc) keys.push_back(k);
          return join_values(keys, " ");
        }
        return {};
      }
    }
    const auto* variable = state_.find(target_name);
    if (variable != nullptr) {
      const auto* indirect_var = state_.find(variable->value);
      defined = indirect_var != nullptr;
      return indirect_var == nullptr ? std::string{} : indirect_var->value;
    }
    defined = false;
    return {};
  }

  std::string var_name;
  std::string current;
  bool is_subscripted = false;
  bool subscript_all = false;
  bool subscript_numeric = false;
  long long subscript_index = 0;
  std::size_t expr_cursor = 0;

  const std::size_t bracket_pos = expression.find('[');
  // A '[' is an array subscript only when it immediately follows the name.
  // Inside an operator pattern, as in ${x%[bc]}, it is part of the pattern.
  const bool subscript_follows_name =
      bracket_pos != std::string_view::npos && bracket_pos > 0 &&
      std::all_of(expression.begin(), expression.begin() + static_cast<std::ptrdiff_t>(bracket_pos),
                  [](char ch) {
                    return std::isalnum(static_cast<unsigned char>(ch)) != 0 || ch == '_';
                  });
  if (subscript_follows_name) {
    const std::size_t close_bracket = expression.find(']', bracket_pos);
    if (close_bracket != std::string_view::npos) {
      var_name = std::string(expression.substr(0, bracket_pos));
      const std::string_view sub = expression.substr(bracket_pos + 1, close_bracket - bracket_pos - 1);
      is_subscripted = true;
      expr_cursor = close_bracket + 1;
      if (sub == "@" || sub == "*") {
        subscript_all = true;
        const auto* arr = state_.get_array(var_name);
        if (arr != nullptr) {
          const std::string ifs = state_.value("IFS");
          current = join_values(*arr, ifs.empty() ? " " : ifs.substr(0, 1));
          defined = true;
        } else {
          current = state_.value(var_name);
          defined = state_.is_set(var_name);
        }
      } else {
        long long idx = 0;
        if (evaluate_arithmetic(sub, idx, const_cast<ShellState*>(&state_))) {
          subscript_numeric = true;
          subscript_index = idx;
          if (idx < 0) {
            const auto length = static_cast<long long>(state_.array_length(var_name));
            idx += length;
          }
          if (idx < 0) {
            current.clear();
            defined = state_.is_array(var_name);
          } else {
            current = state_.get_array_element(var_name, static_cast<std::size_t>(idx));
            defined = !current.empty() || state_.is_array(var_name);
          }
          defined = !current.empty() || state_.is_array(var_name);
        } else {
          current = state_.get_assoc_element(var_name, sub);
          defined = !current.empty();
        }
      }
    }
  }

  const bool element_operator = is_subscripted && !subscript_all && expr_cursor < expression.size();
  if (!is_subscripted || element_operator) {
    std::string_view name_view = expression;
    std::string_view operation_view;
    // The operator begins immediately after the parameter name. Searching the
    // whole expression would mistake a ?, -, or # inside a pattern for the operator.
    std::size_t name_length = 0;
    while (name_length < expression.size() &&
           (std::isalnum(static_cast<unsigned char>(expression[name_length])) != 0 ||
            expression[name_length] == '_')) {
      ++name_length;
    }
    if (name_length > 0 && name_length < expression.size()) {
      name_view = expression.substr(0, name_length);
      operation_view = expression.substr(name_length);
    }

    if (element_operator) {
      operation_view = expression.substr(expr_cursor);
    } else {
      if (!valid_name(name_view)) {
        error = "malformed parameter expansion name";
        return {};
      }
      var_name = std::string(name_view);
      const auto* variable = state_.find(var_name);
      defined = variable != nullptr;
      current = variable == nullptr ? std::string{} : variable->value;
    }

    if (operation_view.empty()) {
      if (!defined && state_.option(ShellOption::Nounset)) {
        error = "parameter is unset: " + var_name;
      }
      return current;
    }

    if (operation_view.starts_with(":")) {
      const char second = operation_view.size() > 1 ? operation_view[1] : '\0';
      if (second != '-' && second != '=' && second != '?' && second != '+') {
        const std::string_view sub = operation_view.substr(1);
        const std::size_t colon2 = sub.find(':');
        long long offset = 0;
        long long len = -1;
        const bool length_given = colon2 != std::string_view::npos;
        if (length_given) {
          evaluate_arithmetic(sub.substr(0, colon2), offset, const_cast<ShellState*>(&state_));
          evaluate_arithmetic(sub.substr(colon2 + 1), len, const_cast<ShellState*>(&state_));
        } else {
          evaluate_arithmetic(sub, offset, const_cast<ShellState*>(&state_));
        }
        const long long cur_len = static_cast<long long>(current.size());
        if (offset < 0) offset = cur_len + offset;
        if (offset < 0) offset = 0;
        if (offset > cur_len) return {};
        if (!length_given) return current.substr(static_cast<std::size_t>(offset));
        if (len < 0) {
          // A negative length is an offset from the end, not "through the end".
          const long long end = cur_len + len;
          if (end < 0 || end < offset) {
            error = "substring expression < 0";
            return {};
          }
          if (end == offset) return {};
          len = end - offset;
        }
        return current.substr(static_cast<std::size_t>(offset), static_cast<std::size_t>(len));
      }
    }

    if (operation_view.starts_with("/")) {
      const bool all = operation_view.starts_with("//");
      const std::string_view rest = operation_view.substr(all ? 2 : 1);
      // Skip nested parameter, command and arithmetic expansions. Quotes
      // belong to their own nesting level, so an inner slash cannot become
      // the outer pattern/replacement delimiter.
      struct OperandFrame {
        char close;
        char quote;
      };
      std::vector<OperandFrame> frames{{'\0', '\0'}};
      std::size_t slash2 = std::string_view::npos;
      for (std::size_t k = 0; k < rest.size(); ++k) {
        const char c = rest[k];
        const char quote = frames.back().quote;
        if (c == '\\' && quote != '\'' && k + 1 < rest.size()) {
          ++k;
          continue;
        }
        if (quote == '\'') {
          if (c == quote) frames.back().quote = '\0';
          continue;
        }
        if (c == '$' && k + 1 < rest.size() &&
            (rest[k + 1] == '{' || rest[k + 1] == '(')) {
          const char open = rest[++k];
          frames.push_back(OperandFrame{open == '{' ? '}' : ')', '\0'});
          continue;
        }
        if (quote != '\0') {
          if (c == quote) frames.back().quote = '\0';
          continue;
        }
        if (c == '\'' || c == '"') {
          frames.back().quote = c;
          continue;
        }
        if (frames.size() > 1) {
          const char close = frames.back().close;
          if (c == close) {
            frames.pop_back();
          } else if ((close == ')' && c == '(') || (close == '}' && c == '{')) {
            frames.push_back(OperandFrame{close, '\0'});
          }
          continue;
        }
        if (c == '/') {
          slash2 = k;
          break;
        }
      }
      const std::string_view raw_pattern = slash2 == std::string_view::npos ? rest : rest.substr(0, slash2);
      const char anchor = !raw_pattern.empty() && (raw_pattern.front() == '#' || raw_pattern.front() == '%')
                              ? raw_pattern.front() : '\0';
      const std::string pattern = expand_operand(anchor == '\0' ? raw_pattern : raw_pattern.substr(1), error, true);
      if (!error.empty()) return {};
      const std::string replacement = slash2 == std::string_view::npos ? std::string{} :
          expand_operand(rest.substr(slash2 + 1), error);
      if (!error.empty()) return {};
      if (pattern.empty()) return current;

      std::string result = current;
      if (anchor == '#') {
        const std::string& pat = pattern;
        for (std::size_t len = result.size(); len > 0; --len) {
          if (fnmatch(pat.c_str(), result.substr(0, len).c_str(), 0) == 0) {
            return replacement + result.substr(len);
          }
        }
        return result;
      }
      if (anchor == '%') {
        const std::string& pat = pattern;
        for (std::size_t len = result.size(); len > 0; --len) {
          if (fnmatch(pat.c_str(), result.substr(result.size() - len).c_str(), 0) == 0) {
            return result.substr(0, result.size() - len) + replacement;
          }
        }
        return result;
      }

      const std::string pat(pattern);
      std::size_t pos = 0;
      while (pos < result.size()) {
        bool matched = false;
        for (std::size_t len = result.size() - pos; len > 0; --len) {
          if (fnmatch(pat.c_str(), result.substr(pos, len).c_str(), 0) == 0) {
            result.replace(pos, len, replacement);
            pos += replacement.size();
            matched = true;
            if (!all) return result;
            break;
          }
        }
        if (!matched) ++pos;
      }
      return result;
    }

    if (operation_view.starts_with("^") || operation_view.starts_with(",")) {
      const bool upper = operation_view.front() == '^';
      const bool all = operation_view.size() > 1 && operation_view[1] == operation_view.front();
      const std::string pattern(operation_view.substr(all ? 2 : 1));
      std::string result = current;
      const std::size_t limit = all ? result.size() : std::min<std::size_t>(result.size(), 1);
      for (std::size_t i = 0; i < limit; ++i) {
        const char ch = result[i];
        if (!pattern.empty()) {
          const std::string one(1, ch);
          if (fnmatch(pattern.c_str(), one.c_str(), 0) != 0) continue;
        }
        result[i] = static_cast<char>(upper ? std::toupper(static_cast<unsigned char>(ch))
                                            : std::tolower(static_cast<unsigned char>(ch)));
      }
      return result;
    }

    const bool colon = operation_view.front() == ':';
    const char action = operation_view[colon ? 1 : 0];
    // ## and %% are two-character operators; the pattern starts after both.
    const bool doubled = !colon && operation_view.size() > 1 &&
                         (operation_view.starts_with("##") || operation_view.starts_with("%%"));
    const std::string operand = expand_operand(operation_view.substr((colon ? 2 : 1) + (doubled ? 1 : 0)), error);
    if (!error.empty()) return {};
    const bool use_operand = !defined || (colon && current.empty());
    switch (action) {
      case '-': return use_operand ? operand : current;
      case '=':
        if (!use_operand) return current;
        if (element_operator && subscript_numeric && subscript_index >= 0) {
          if (!state_.set_array_element(var_name, static_cast<std::size_t>(subscript_index), operand)) {
            error = "cannot assign readonly parameter: " + var_name;
            return {};
          }
        } else if (!state_.set(var_name, operand)) {
          error = "cannot assign readonly parameter: " + var_name;
          return {};
        }
        return operand;
      case '?':
        if (use_operand) {
          error = operand.empty() ? "parameter is required: " + var_name : operand;
          return {};
        }
        return current;
      case '+': return use_operand ? std::string{} : operand;
      case '#': return trim_pattern(current, operand, operation_view.starts_with("##"), true);
      case '%': return trim_pattern(current, operand, operation_view.starts_with("%%"), false);
      default: error = "unsupported parameter operator"; return {};
    }
  }

  if (subscript_all && expr_cursor < expression.size()) {
    const std::string_view suffix = expression.substr(expr_cursor);
    if (suffix.starts_with(":") && suffix.size() > 1 && suffix[1] != '-' && suffix[1] != '=' &&
        suffix[1] != '?' && suffix[1] != '+') {
      const auto* arr = state_.get_array(var_name);
      std::vector<std::string> values;
      if (arr != nullptr) values = *arr;
      else if (state_.is_set(var_name)) values.push_back(state_.value(var_name));
      const std::string_view sub = suffix.substr(1);
      const std::size_t colon2 = sub.find(':');
      long long offset = 0;
      long long length = -1;
      const bool length_given = colon2 != std::string_view::npos;
      if (length_given) {
        evaluate_arithmetic(sub.substr(0, colon2), offset, const_cast<ShellState*>(&state_));
        evaluate_arithmetic(sub.substr(colon2 + 1), length, const_cast<ShellState*>(&state_));
      } else {
        evaluate_arithmetic(sub, offset, const_cast<ShellState*>(&state_));
      }
      const long long count = static_cast<long long>(values.size());
      if (offset < 0) offset = count + offset;
      if (offset < 0) return {};
      if (offset > count) offset = count;
      long long end_index = count;
      if (length_given) {
        if (length < 0) {
          error = "substring expression < 0";
          return {};
        }
        end_index = offset + length;
        if (end_index > count) end_index = count;
      }
      std::vector<std::string> sliced;
      for (long long i = offset; i < end_index; ++i) sliced.push_back(values[static_cast<std::size_t>(i)]);
      std::string separator = " ";
      if (state_.is_set("IFS")) {
        const std::string ifs = state_.value("IFS");
        separator = ifs.empty() ? "" : ifs.substr(0, 1);
      }
      return join_values(sliced, separator);
    }
  }

  if (expr_cursor >= expression.size()) return current;
  return current;
}

std::string Expander::expand_fragment(std::string_view fragment, bool quoted,
                                      bool& had_unquoted, bool& had_quoted,
                                      std::string& error, std::string* split_mask) const {
  std::string result;
  for (std::size_t index = 0; index < fragment.size();) {
    const char value = fragment[index];
    if (value == '\\' && index + 1 < fragment.size()) {
      const char next = fragment[index + 1];
      if (!quoted || next == '$' || next == '`' || next == '"' || next == '\\' || next == '\n') {
        result.push_back(next);
        if (split_mask) split_mask->push_back('0');
        had_quoted = had_quoted || quoted;
        had_unquoted = had_unquoted || !quoted;
        index += 2;
        continue;
      }
    }
    if (quoted && value == '`') {
      // Backquoted command substitution inside double quotes. Backslashes
      // escape $, `, and \ and are removed before the command is parsed.
      std::string body;
      std::size_t cursor = index + 1;
      bool closed = false;
      while (cursor < fragment.size()) {
        const char inner = fragment[cursor];
        if (inner == '\\' && cursor + 1 < fragment.size()) {
          const char next = fragment[cursor + 1];
          if (next == '$' || next == '`' || next == '\\') {
            body.push_back(next);
            cursor += 2;
            continue;
          }
          if (next == '\n') {
            cursor += 2;
            continue;
          }
        }
        if (inner == '`') {
          closed = true;
          break;
        }
        body.push_back(inner);
        ++cursor;
      }
      if (!closed) {
        error = "unterminated command substitution";
        return {};
      }
      if (!substitution_) {
        error = "command substitution is unavailable in this context";
        return {};
      }
      int status = 0;
      result += substitution_(body, status);
      substitution_seen_ = true;
      substitution_status_ = status;
      index = cursor + 1;
      had_quoted = true;
      continue;
    }
    if (value != '$') {
      result.push_back(value);
      if (split_mask) split_mask->push_back('0');
      had_quoted = had_quoted || quoted;
      had_unquoted = had_unquoted || !quoted;
      ++index;
      continue;
    }
    if (index + 1 >= fragment.size()) {
      result.push_back('$');
      if (split_mask) split_mask->push_back('0');
      ++index;
      continue;
    }
    if (fragment[index + 1] == '(' && index + 2 < fragment.size() && fragment[index + 2] == '(') {
      const std::size_t end = fragment.find("))", index + 3);
      if (end == std::string_view::npos) {
        error = "unterminated arithmetic expansion";
        return {};
      }
      long long value_number = 0;
      // Arithmetic expansion performs parameter expansion, command substitution,
      // and quote removal before the expression is evaluated.
      const std::string arithmetic_text = expand_fragment(
          fragment.substr(index + 3, end - index - 3), quoted, had_unquoted, had_quoted, error, nullptr);
      if (!error.empty()) return {};
      if (!evaluate_arithmetic(arithmetic_text, value_number, &state_)) {
        error = "invalid arithmetic expression";
        return {};
      }
      const std::string number_text = std::to_string(value_number);
      result += number_text;
      if (split_mask) split_mask->append(number_text.size(), quoted ? '0' : '1');
      index = end + 2;
      had_quoted = had_quoted || quoted;
      had_unquoted = had_unquoted || !quoted;
      continue;
    }
    if (fragment[index + 1] == '(') {
      std::size_t cursor = index + 2;
      std::size_t depth = 1;
      // The substitution is a command of its own, so parentheses inside its
      // quotes, and parentheses escaped with a backslash, do not end it.
      bool in_single = false;
      bool in_double = false;
      while (cursor < fragment.size() && depth != 0) {
        const char inner = fragment[cursor];
        if (in_single) {
          if (inner == '\'') in_single = false;
        } else if (inner == '\\' && cursor + 1 < fragment.size()) {
          ++cursor;
        } else if (in_double) {
          if (inner == '"') in_double = false;
        } else if (inner == '\'') {
          in_single = true;
        } else if (inner == '"') {
          in_double = true;
        } else if (inner == '(') {
          ++depth;
        } else if (inner == ')') {
          --depth;
        }
        ++cursor;
      }
      if (depth != 0) {
        error = "unterminated command substitution";
        return {};
      }
      int status = 0;
      const std::string body(fragment.substr(index + 2, cursor - index - 3));
      if (!substitution_) {
        error = "command substitution is unavailable in this context";
        return {};
      }
      const std::string substituted = substitution_(body, status);
      substitution_seen_ = true;
      substitution_status_ = status;
      result += substituted;
      if (split_mask) split_mask->append(substituted.size(), quoted ? '0' : '1');
      index = cursor;
      had_quoted = had_quoted || quoted;
      had_unquoted = had_unquoted || !quoted;
      continue;
    }
    std::size_t end = index + 2;
    std::string expression;
    if (fragment[index + 1] == '{') {
      int brace_depth = 1;
      std::size_t close = index + 2;
      while (close < fragment.size() && brace_depth > 0) {
        if (fragment[close] == '{') ++brace_depth;
        else if (fragment[close] == '}') --brace_depth;
        ++close;
      }
      if (brace_depth != 0) {
        error = "unterminated parameter expansion";
        return {};
      }
      expression = std::string(fragment.substr(index + 2, close - index - 3));
      end = close;
    } else if (is_special_parameter(fragment[index + 1])) {
      expression.assign(1, fragment[index + 1]);
    } else if (std::isalpha(static_cast<unsigned char>(fragment[index + 1])) || fragment[index + 1] == '_') {
      end = index + 2;
      while (end < fragment.size() && (std::isalnum(static_cast<unsigned char>(fragment[end])) || fragment[end] == '_')) ++end;
      expression = std::string(fragment.substr(index + 1, end - index - 1));
    } else {
      result.push_back('$');
      if (split_mask) split_mask->push_back('0');
      ++index;
      continue;
    }
    bool defined = false;
    const std::string parameter_text = parameter(expression, defined, error);
    result += parameter_text;
    if (split_mask) split_mask->append(parameter_text.size(), quoted ? '0' : '1');
    if (!error.empty()) return {};
    index = end;
    had_quoted = had_quoted || quoted;
    had_unquoted = had_unquoted || !quoted;
  }
  return result;
}

std::vector<Field> Expander::split_fields(std::string value, bool had_unquoted,
                                          bool had_quoted, const std::string* split_mask,
                                          const std::string* quote_mask,
                                          bool quoted_empty_at_end) const {
  if (!had_unquoted) return {Field{std::move(value), had_quoted}};
  const bool masked = split_mask != nullptr && split_mask->size() == value.size();
  const bool quote_masked = quote_mask != nullptr && quote_mask->size() == value.size();
  auto make_field = [&](std::string text, std::string quotes) {
    std::string pattern;
    for (std::size_t i = 0; i < text.size(); ++i) {
      const char ch = text[i];
      if (i < quotes.size() && quotes[i] == 'q' &&
          std::string_view("*?[]\\()|@+!").find(ch) != std::string_view::npos) {
        pattern.push_back('\\');
      }
      pattern.push_back(ch);
    }
    return Field{std::move(text), had_quoted, std::move(pattern)};
  };
  // The default applies to an unset variable, not an explicitly empty one.
  const std::string ifs = state_.is_set("IFS") ? state_.value("IFS") : " \t\n";
  if (ifs.empty()) {
    if (value.empty() && !had_quoted) return {};
    return {make_field(std::move(value), quote_masked ? *quote_mask : std::string{})};
  }
  // POSIX field splitting:
  // - IFS whitespace (space, tab, newline) at the beginning or end is ignored,
  //   and a run of it only delimits fields.
  // - An IFS character that is not whitespace delimits a field together with
  //   adjacent IFS whitespace, and can produce empty fields. A trailing
  //   non-whitespace delimiter does not produce a trailing empty field.
  auto splittable = [&](std::size_t i) { return !masked || (*split_mask)[i] == '1'; };
  auto is_ifs = [&](std::size_t i) {
    return splittable(i) && ifs.find(value[i]) != std::string::npos;
  };
  auto is_ifs_ws = [&](std::size_t i) {
    const char c = value[i];
    return is_ifs(i) && (c == ' ' || c == '\t' || c == '\n');
  };
  auto is_ifs_nonws = [&](std::size_t i) { return is_ifs(i) && !is_ifs_ws(i); };

  std::vector<Field> fields;
  std::string current;
  std::string current_quotes;
  std::size_t index = 0;
  while (index < value.size() && is_ifs_ws(index)) ++index;
  while (index < value.size()) {
    if (is_ifs_nonws(index)) {
      fields.push_back(make_field(std::move(current), std::move(current_quotes)));
      current.clear();
      current_quotes.clear();
      ++index;
      while (index < value.size() && is_ifs_ws(index)) ++index;
      continue;
    }
    if (is_ifs_ws(index)) {
      while (index < value.size() && is_ifs_ws(index)) ++index;
      if (index == value.size()) break;
      if (is_ifs_nonws(index)) continue;
      if (!current.empty()) {
        fields.push_back(make_field(std::move(current), std::move(current_quotes)));
        current.clear();
        current_quotes.clear();
      }
      continue;
    }
    current.push_back(value[index]);
    current_quotes.push_back(quote_masked ? (*quote_mask)[index] : 'u');
    ++index;
  }
  if (!current.empty()) fields.push_back(make_field(std::move(current), std::move(current_quotes)));
  // A quoted empty string after a trailing delimiter still forms a field:
  // x='a '; printf '%s' $x'' prints an empty argument after "a".
  if (quoted_empty_at_end && !value.empty()) {
    std::size_t last = value.size() - 1;
    const bool last_delim = (!masked || (*split_mask)[last] == '1') &&
                            ifs.find(value[last]) != std::string::npos;
    if (last_delim) fields.push_back(Field{"", true});
  }
  if (fields.empty() && had_quoted) fields.push_back(Field{"", true});
  return fields;
}

std::vector<Field> Expander::pathname_expand(std::vector<Field> fields, bool had_unquoted) const {
  // set -f (noglob) disables pathname expansion.
  if (!had_unquoted || state_.option(ShellOption::Noglob)) return fields;
  std::vector<Field> result;
  for (const auto& field : fields) {
    const auto& pattern = field.glob_pattern.empty() ? field.value : field.glob_pattern;
    if (!has_pattern(pattern)) {
      result.push_back(field);
      continue;
    }
    GlobOptions options;
    options.globstar = state_.option(ShellOption::Globstar);
    options.dotglob = state_.option(ShellOption::Dotglob);
    options.nullglob = state_.option(ShellOption::Nullglob);
    options.failglob = state_.option(ShellOption::Failglob);
    options.nocaseglob = state_.option(ShellOption::Nocaseglob);
    PathGlobber globber(options);
    auto glob_res = globber.expand(pattern);
    if (!glob_res.matched && !glob_res.matches.empty()) {
      // The globber's fallback uses the pattern spelling, including escapes.
      // Shell quote removal has already produced the original field spelling.
      result.push_back(field);
      continue;
    }
    for (auto& path : glob_res.matches) {
      result.push_back(Field{std::move(path), false});
    }
  }
  return result;
}

namespace {
// Finds the next unescaped "$@" or "${@}" in double-quoted text.
bool find_quoted_at(std::string_view text, std::size_t from, std::size_t& begin, std::size_t& end,
                    std::string& array_name, std::string& array_slice) {
  array_name.clear();
  array_slice.clear();
  for (std::size_t i = from; i < text.size(); ++i) {
    if (text[i] == '\\') {
      ++i;
      continue;
    }
    if (text[i] != '$' || i + 1 >= text.size()) continue;
    if (text[i + 1] == '@') {
      begin = i;
      end = i + 2;
      return true;
    }
    if (text[i + 1] == '{' && i + 3 < text.size() && text[i + 2] == '@' && text[i + 3] == '}') {
      begin = i;
      end = i + 4;
      return true;
    }
    if (text[i + 1] == '{') {
      std::size_t cursor = i + 2;
      if (cursor < text.size() &&
          (std::isalpha(static_cast<unsigned char>(text[cursor])) != 0 || text[cursor] == '_')) {
        const std::size_t name_begin = cursor;
        ++cursor;
        while (cursor < text.size() &&
               (std::isalnum(static_cast<unsigned char>(text[cursor])) != 0 || text[cursor] == '_')) {
          ++cursor;
        }
        if (cursor + 3 < text.size() && text[cursor] == '[' && text[cursor + 1] == '@' &&
            text[cursor + 2] == ']') {
          std::size_t close = cursor + 3;
          if (close < text.size() && text[close] == '}') {
            begin = i;
            end = close + 1;
            array_name = std::string(text.substr(name_begin, cursor - name_begin));
            array_slice.clear();
            return true;
          }
          if (close + 1 < text.size() && text[close] == ':' && text[close + 1] != '-' &&
              text[close + 1] != '=' && text[close + 1] != '?' && text[close + 1] != '+') {
            std::size_t brace = text.find('}', close + 1);
            if (brace != std::string_view::npos) {
              begin = i;
              end = brace + 1;
              array_name = std::string(text.substr(name_begin, cursor - name_begin));
              array_slice = std::string(text.substr(close, brace - close));
              return true;
            }
          }
        }
      }
    }
  }
  return false;
}
}  // namespace

ExpansionResult Expander::word(const syntax::Word& word, ExpansionContext context) const {
  ExpansionResult result;
  substitution_seen_ = false;
  substitution_status_ = 0;
  std::string value;
  // split_mask marks, for each character of value, whether it came from an
  // unquoted expansion and may therefore act as an IFS delimiter.
  std::string split_mask;
  bool had_unquoted = false;
  bool had_quoted = false;
  auto append_literal = [&](std::string_view text) {
    value += text;
    split_mask.append(text.size(), '0');
  };
  bool quoted_at = false;
  for (const auto& part : word.parts) {
    std::size_t begin = 0;
    std::size_t end = 0;
    std::string array_name;
    std::string array_slice;
    if (part.kind == syntax::WordPartKind::DoubleQuoted &&
        find_quoted_at(part.text, 0, begin, end, array_name, array_slice)) {
      quoted_at = true;
    }
  }
  if (quoted_at && context != ExpansionContext::Assignment && context != ExpansionContext::Pattern) {
    // "$@" expands to one field per positional parameter, even inside double
    // quotes. Text before the first parameter joins the first field, and text
    // after the last joins the last field. With no positional parameters, "$@"
    // contributes nothing, and contributes no field at all when nothing else
    // in the word is quoted.
    std::vector<std::string> fields{std::string{}};
    bool other_quoted = false;
    auto append_text = [&](const std::string& text) { fields.back() += text; };
    for (const auto& part : word.parts) {
      if (part.kind == syntax::WordPartKind::DoubleQuoted) {
        std::size_t cursor = 0;
        std::size_t begin = 0;
        std::size_t end = 0;
        bool saw_at = false;
        std::string array_name;
        std::string array_slice;
        while (find_quoted_at(part.text, cursor, begin, end, array_name, array_slice)) {
          saw_at = true;
          if (begin > cursor) {
            other_quoted = true;
            append_text(expand_fragment(std::string_view(part.text).substr(cursor, begin - cursor), true,
                                       had_unquoted, had_quoted, result.error, nullptr));
          }
          std::vector<std::string> values;
          if (array_name.empty()) {
            values = state_.positional;
          } else if (const auto* arr = state_.get_array(array_name)) {
            values = *arr;
          } else if (state_.is_set(array_name)) {
            values.push_back(state_.value(array_name));
          }
          if (!array_slice.empty() && array_slice.front() == ':') {
            const std::string_view sub = std::string_view(array_slice).substr(1);
            const std::size_t colon2 = sub.find(':');
            long long offset = 0;
            long long length = -1;
            const bool length_given = colon2 != std::string_view::npos;
            if (length_given) {
              evaluate_arithmetic(sub.substr(0, colon2), offset, const_cast<ShellState*>(&state_));
              evaluate_arithmetic(sub.substr(colon2 + 1), length, const_cast<ShellState*>(&state_));
            } else {
              evaluate_arithmetic(sub, offset, const_cast<ShellState*>(&state_));
            }
            const long long count = static_cast<long long>(values.size());
            if (offset < 0) offset = count + offset;
            std::vector<std::string> sliced;
            if (offset >= 0) {
              if (offset > count) offset = count;
              long long end_index = count;
              if (length_given && length >= 0) {
                end_index = offset + length;
                if (end_index > count) end_index = count;
              }
              if (!length_given || length >= 0) {
                for (long long i = offset; i < end_index; ++i) {
                  sliced.push_back(values[static_cast<std::size_t>(i)]);
                }
              }
            }
            values = std::move(sliced);
          }
          if (!values.empty()) {
            fields.back() += values.front();
            for (std::size_t i = 1; i < values.size(); ++i) fields.push_back(values[i]);
          }
          cursor = end;
          if (!result.error.empty()) {
            result.saw_command_substitution = substitution_seen_;
            result.command_substitution_status = substitution_status_;
            return result;
          }
        }
        if (!saw_at || cursor < part.text.size()) other_quoted = true;
        if (cursor < part.text.size()) {
          append_text(expand_fragment(std::string_view(part.text).substr(cursor), true,
                                     had_unquoted, had_quoted, result.error, nullptr));
        }
        had_quoted = true;
      } else if (part.kind == syntax::WordPartKind::SingleQuoted || part.kind == syntax::WordPartKind::Escaped) {
        other_quoted = true;
        append_text(part.text);
        had_quoted = true;
      } else if (part.kind == syntax::WordPartKind::Literal) {
        append_text(expand_fragment(part.text, false, had_unquoted, had_quoted, result.error, nullptr));
      } else if (part.kind == syntax::WordPartKind::Parameter) {
        bool defined = false;
        append_text(parameter(part.text, defined, result.error));
        had_unquoted = true;
      } else {
        const std::string wrapper = part.kind == syntax::WordPartKind::Arithmetic ? "$((" + part.text + "))" : "$(" + part.text + ")";
        append_text(expand_fragment(wrapper, false, had_unquoted, had_quoted, result.error, nullptr));
      }
      if (!result.error.empty()) {
        result.saw_command_substitution = substitution_seen_;
        result.command_substitution_status = substitution_status_;
        return result;
      }
    }
    if (fields.size() == 1 && fields.front().empty() && !other_quoted) {
      result.saw_command_substitution = substitution_seen_;
      result.command_substitution_status = substitution_status_;
      return result;
    }
    for (auto& field : fields) result.fields.push_back(Field{std::move(field), true});
    result.saw_command_substitution = substitution_seen_;
    result.command_substitution_status = substitution_status_;
    return result;
  }
  std::string quote_mask;
  for (const auto& part : word.parts) {
    if (part.kind == syntax::WordPartKind::SingleQuoted) {
      append_literal(part.text);
      quote_mask.append(part.text.size(), 'q');
      had_quoted = true;
    } else if (part.kind == syntax::WordPartKind::Literal || part.kind == syntax::WordPartKind::DoubleQuoted) {
      const bool quoted = part.kind == syntax::WordPartKind::DoubleQuoted;
      std::string fragment_mask;
      const std::string fragment = expand_fragment(part.text, quoted, had_unquoted, had_quoted, result.error, &fragment_mask);
      value += fragment;
      split_mask += fragment_mask;
      quote_mask.append(fragment.size(), quoted ? 'q' : 'u');
    } else if (part.kind == syntax::WordPartKind::Escaped) {
      append_literal(part.text);
      quote_mask.append(part.text.size(), 'q');
      had_quoted = true;
    } else if (part.kind == syntax::WordPartKind::Parameter) {
      bool defined = false;
      const std::string text = parameter(part.text, defined, result.error);
      value += text;
      split_mask.append(text.size(), '1');
      quote_mask.append(text.size(), 'u');
      had_unquoted = true;
    } else if (part.kind == syntax::WordPartKind::Arithmetic || part.kind == syntax::WordPartKind::CommandSubstitution) {
      const std::string wrapper = part.kind == syntax::WordPartKind::Arithmetic ? "$((" + part.text + "))" : "$(" + part.text + ")";
      std::string fragment_mask;
      const std::string fragment = expand_fragment(wrapper, false, had_unquoted, had_quoted, result.error, &fragment_mask);
      value += fragment;
      split_mask += fragment_mask;
      quote_mask.append(fragment.size(), 'u');
    }
    if (!result.error.empty()) {
      result.saw_command_substitution = substitution_seen_;
      result.command_substitution_status = substitution_status_;
      return result;
    }
  }
  if (context != ExpansionContext::Prompt && !had_quoted && (value == "~" || value.starts_with("~/"))) {
    value = state_.value("HOME") + value.substr(1);
    split_mask = std::string(value.size(), '0');
  }
  if (context == ExpansionContext::Pattern) {
    // Case patterns are expanded but never field-split or pathname-expanded.
    // Quoted or escaped metacharacters match literally.
    if (quote_mask.size() == value.size()) {
      std::string pattern;
      for (std::size_t i = 0; i < value.size(); ++i) {
        const char ch = value[i];
        if (quote_mask[i] == 'q' && (ch == '*' || ch == '?' || ch == '[' || ch == '\\' || ch == '(' || ch == '|' || ch == ')')) {
          pattern.push_back('\\');
        }
        pattern.push_back(ch);
      }
      value = std::move(pattern);
    }
    result.fields.push_back(Field{std::move(value), had_quoted});
    result.saw_command_substitution = substitution_seen_;
    result.command_substitution_status = substitution_status_;
    return result;
  }
  if (context == ExpansionContext::Assignment) {
    // Assignment values are neither field-split nor pathname-expanded.
    result.fields = {Field{std::move(value), had_quoted}};
    result.saw_command_substitution = substitution_seen_;
    result.command_substitution_status = substitution_status_;
    return result;
  }
  bool quoted_empty_at_end = false;
  if (!word.parts.empty()) {
    const auto& last = word.parts.back();
    quoted_empty_at_end = (last.kind == syntax::WordPartKind::SingleQuoted ||
                           last.kind == syntax::WordPartKind::DoubleQuoted) && last.text.empty();
  }
  result.fields = pathname_expand(split_fields(std::move(value), had_unquoted, had_quoted, &split_mask, &quote_mask, quoted_empty_at_end), had_unquoted);
  if (context == ExpansionContext::Redirection && result.fields.size() != 1) {
    result.ambiguous = true;
    result.error = "redirection expands to more than one field";
  }
  result.saw_command_substitution = substitution_seen_;
  result.command_substitution_status = substitution_status_;
  return result;
}

ExpansionResult Expander::words(const std::vector<syntax::Word>& words,
                                ExpansionContext context) const {
  ExpansionResult result;
  for (const auto& word_value : words) {
    bool has_braces = false;
    for (const auto& part : word_value.parts) {
      if (part.kind == syntax::WordPartKind::Literal && part.text.find('{') != std::string::npos) {
        has_braces = true;
        break;
      }
    }
    if (has_braces) {
      std::string raw;
      for (const auto& part : word_value.parts) raw += part.text;
      const auto expanded_braces = brace_expand(raw);
      if (expanded_braces.size() > 1) {
        for (const auto& expanded_str : expanded_braces) {
          syntax::Word alt_word;
          syntax::WordPart part;
          part.kind = syntax::WordPartKind::Literal;
          part.text = expanded_str;
          alt_word.parts.push_back(std::move(part));
          auto expanded = word(alt_word, context);
          if (!expanded.ok()) return expanded;
          result.fields.insert(result.fields.end(), expanded.fields.begin(), expanded.fields.end());
        }
        continue;
      }
    }
    auto expanded = word(word_value, context);
    if (!expanded.ok()) return expanded;
    result.fields.insert(result.fields.end(), expanded.fields.begin(), expanded.fields.end());
  }
  return result;
}

}  // namespace splice_shell::expand
