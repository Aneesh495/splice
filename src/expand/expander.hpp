#pragma once

#include "expand/state.hpp"
#include "syntax/ast.hpp"

#include <functional>
#include <string>
#include <vector>

namespace splice_shell::expand {

enum class ExpansionContext { CommandWord, Assignment, Redirection, HereDocument, Prompt, Pattern };

struct Field {
  std::string value;
  bool quoted{false};
  std::string glob_pattern{}; // quote-aware pattern; value remains the literal field spelling
};

struct ExpansionResult {
  std::vector<Field> fields;
  std::string error;
  bool ambiguous{false};
  // Status of the last command substitution performed while expanding this word.
  bool saw_command_substitution{false};
  int command_substitution_status{0};

  [[nodiscard]] bool ok() const noexcept { return error.empty(); }
};

using CommandSubstitution = std::function<std::string(const std::string&, int&)>;

bool evaluate_arithmetic(std::string_view expression, long long& value, ShellState* state = nullptr);

class Expander {
 public:
  explicit Expander(ShellState& state, CommandSubstitution substitution = {})
      : state_(state), substitution_(std::move(substitution)) {}

  [[nodiscard]] ExpansionResult word(const syntax::Word& word,
                                     ExpansionContext context = ExpansionContext::CommandWord) const;
  [[nodiscard]] ExpansionResult words(const std::vector<syntax::Word>& words,
                                      ExpansionContext context = ExpansionContext::CommandWord) const;
  [[nodiscard]] std::string parameter(std::string_view expression, bool& defined,
                                      std::string& error) const;
  [[nodiscard]] std::vector<std::string> brace_expand(std::string_view word) const;

 private:
  [[nodiscard]] std::string expand_fragment(std::string_view fragment, bool quoted,
                                            bool& had_unquoted, bool& had_quoted,
                                            std::string& error, std::string* split_mask = nullptr) const;
  [[nodiscard]] std::vector<Field> split_fields(std::string value, bool had_unquoted,
                                                bool had_quoted,
                                                const std::string* split_mask = nullptr,
                                                const std::string* quote_mask = nullptr,
                                                bool quoted_empty_at_end = false) const;
  [[nodiscard]] std::vector<Field> pathname_expand(std::vector<Field> fields,
                                                    bool had_unquoted) const;
  [[nodiscard]] std::string expand_operand(std::string_view operand,
                                            std::string& error, bool pattern_operand = false) const;
  [[nodiscard]] std::string trim_pattern(std::string value, std::string_view pattern,
                                         bool longest, bool prefix) const;

  ShellState& state_;
  CommandSubstitution substitution_;
  mutable bool substitution_seen_{false};
  mutable int substitution_status_{0};
};

}  // namespace splice_shell::expand
