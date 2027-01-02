#include "expand/pattern.hpp"

#include <cctype>
#include <dirent.h>
#include <fnmatch.h>
#include <sys/stat.h>

#include <algorithm>
#include <filesystem>
#include <sstream>

namespace splice_shell::expand {
namespace {

std::size_t bracket_close(std::string_view pat, std::size_t open) {
  std::size_t i = open + 1;
  if (i < pat.size() && (pat[i] == '!' || pat[i] == '^')) ++i;
  // A closing bracket at the beginning of a list is a literal member.
  if (i < pat.size() && pat[i] == ']') ++i;
  for (; i < pat.size(); ++i) {
    if (pat[i] == '\\' && i + 1 < pat.size()) {
      ++i;
      continue;
    }
    if (pat[i] == '[' && i + 1 < pat.size() &&
        (pat[i + 1] == ':' || pat[i + 1] == '.' || pat[i + 1] == '=')) {
      // The closing bracket of a class, collating symbol, or equivalence
      // class belongs to the nested atom, not the surrounding list.
      const char marker = pat[i + 1];
      const std::string close{marker, ']'};
      const auto end = pat.find(close, i + 2);
      if (end != std::string_view::npos) {
        i = end + 1;
        continue;
      }
    }
    if (pat[i] == ']') return i;
  }
  return std::string_view::npos;
}

}  // namespace

Pattern::Pattern(std::string_view pattern, bool extglob)
    : pattern_(pattern), extglob_(extglob) {}

bool Pattern::is_pattern(std::string_view text) noexcept {
  bool escaped = false;
  for (std::size_t i = 0; i < text.size(); ++i) {
    if (escaped) {
      escaped = false;
      continue;
    }
    if (text[i] == '\\') {
      escaped = true;
      continue;
    }
    if (text[i] == '*' || text[i] == '?' || text[i] == '[') return true;
    if (i + 1 < text.size() && text[i + 1] == '(' &&
        (text[i] == '@' || text[i] == '!' || text[i] == '+' || text[i] == '?' || text[i] == '*')) {
      return true;
    }
  }
  return false;
}

std::vector<std::string> Pattern::split_alternatives(std::string_view sub_patterns) const {
  std::vector<std::string> alts;
  std::size_t start = 0;
  int paren_depth = 0;
  for (std::size_t i = 0; i < sub_patterns.size(); ++i) {
    if (sub_patterns[i] == '\\' && i + 1 < sub_patterns.size()) {
      ++i;
      continue;
    }
    if (sub_patterns[i] == '[') {
      const auto close = bracket_close(sub_patterns, i);
      if (close != std::string_view::npos) { i = close; continue; }
    }
    if (sub_patterns[i] == '(') {
      ++paren_depth;
    } else if (sub_patterns[i] == ')' && paren_depth > 0) {
      --paren_depth;
    } else if (sub_patterns[i] == '|' && paren_depth == 0) {
      alts.emplace_back(sub_patterns.substr(start, i - start));
      start = i + 1;
    }
  }
  alts.emplace_back(sub_patterns.substr(start));
  return alts;
}

bool Pattern::match_bracket(std::string_view content, char ch) const {
  std::string bracket("[");
  bracket.append(content);
  bracket.push_back(']');
  // Use the same native POSIX bracket semantics already used by shell
  // parameter expansion. This matcher supplies exactly one input byte.
  const std::string value(1, ch);
  return fnmatch(bracket.c_str(), value.c_str(), 0) == 0;
}

std::vector<bool> Pattern::extglob_endpoints(
    char op, std::string_view sub_patterns, std::string_view text) const {
  const auto alts = split_alternatives(sub_patterns);
  const auto accepts = [&](std::string_view part) {
    return std::any_of(alts.begin(), alts.end(), [&](const auto& alt) {
      return match_internal(alt, part);
    });
  };
  std::vector<bool> endpoints(text.size() + 1, false);
  if (op == '@' || op == '?' || op == '!') {
    for (std::size_t len = 0; len <= text.size(); ++len) {
      const bool accepted = accepts(text.substr(0, len));
      endpoints[len] = op == '!' ? !accepted : (accepted || (op == '?' && len == 0));
    }
    return endpoints;
  }
  // Repetition is reachability in a DAG of input offsets. Each positive
  // matching segment gives an edge; nullable alternatives do not need
  // zero-length cycles. A plus group accepts empty exactly if nullable.
  if (op == '+' || op == '*') {
    endpoints[0] = op == '*' || accepts("");
    for (std::size_t start = 0; start < text.size(); ++start) {
      if (start != 0 && !endpoints[start]) continue;
      for (std::size_t end = start + 1; end <= text.size(); ++end) {
        if (!endpoints[end] && accepts(text.substr(start, end - start))) {
          endpoints[end] = true;
        }
      }
    }
  }
  return endpoints;
}

bool Pattern::match_internal(std::string_view pat, std::string_view text) const {
  std::size_t p = 0;
  std::size_t t = 0;

  while (p < pat.size()) {
    if (pat[p] == '\\' && p + 1 < pat.size()) {
      if (t >= text.size() || text[t] != pat[p + 1]) return false;
      p += 2;
      ++t;
      continue;
    }

    if (extglob_ && p + 1 < pat.size() && pat[p + 1] == '(' &&
        (pat[p] == '@' || pat[p] == '!' || pat[p] == '+' || pat[p] == '?' || pat[p] == '*')) {
      const char op = pat[p];
      int depth = 1;
      std::size_t close = p + 2;
      while (close < pat.size() && depth > 0) {
        if (pat[close] == '\\' && close + 1 < pat.size()) {
          close += 2;
          continue;
        }
        if (pat[close] == '[') {
          const auto bracket = bracket_close(pat, close);
          if (bracket != std::string_view::npos) { close = bracket + 1; continue; }
        }
        if (pat[close] == '(') ++depth;
        else if (pat[close] == ')') --depth;
        ++close;
      }
      if (depth == 0) {
        const std::string_view sub_patterns = pat.substr(p + 2, close - p - 3);
        const std::string_view rest_pat = pat.substr(close);

        const auto endpoints = extglob_endpoints(op, sub_patterns, text.substr(t));
        for (std::size_t len = text.size() - t; ; --len) {
          if (endpoints[len] && match_internal(rest_pat, text.substr(t + len))) return true;
          if (len == 0) break;
        }
        return false;
      }
    }

    if (pat[p] == '*') {
      while (p + 1 < pat.size() && pat[p + 1] == '*') ++p;
      if (p + 1 == pat.size()) return true;
      const std::string_view rest_pat = pat.substr(p + 1);
      for (std::size_t next_t = t; next_t <= text.size(); ++next_t) {
        if (match_internal(rest_pat, text.substr(next_t))) return true;
      }
      return false;
    }

    if (pat[p] == '?') {
      if (t >= text.size()) return false;
      ++p;
      ++t;
      continue;
    }

    if (pat[p] == '[') {
      const std::size_t close = bracket_close(pat, p);
      if (close != std::string_view::npos) {
        if (t >= text.size()) return false;
        const std::string_view content = pat.substr(p + 1, close - p - 1);
        if (!match_bracket(content, text[t])) return false;
        p = close + 1;
        ++t;
        continue;
      }
    }

    if (t >= text.size() || pat[p] != text[t]) return false;
    ++p;
    ++t;
  }
  return t == text.size();
}

bool Pattern::matches(std::string_view text) const {
  return match_internal(pattern_, text);
}

PatternMatchResult Pattern::find_match(std::string_view text, bool longest, bool prefix_only) const {
  PatternMatchResult result;
  if (prefix_only) {
    if (longest) {
      for (std::size_t len = text.size(); len > 0; --len) {
        if (match_internal(pattern_, text.substr(0, len))) {
          result.matched = true;
          result.match_start = 0;
          result.match_length = len;
          return result;
        }
      }
    } else {
      for (std::size_t len = 1; len <= text.size(); ++len) {
        if (match_internal(pattern_, text.substr(0, len))) {
          result.matched = true;
          result.match_start = 0;
          result.match_length = len;
          return result;
        }
      }
    }
    if (match_internal(pattern_, "")) {
      result.matched = true;
      result.match_start = 0;
      result.match_length = 0;
      return result;
    }
    return result;
  }

  for (std::size_t start = 0; start < text.size(); ++start) {
    if (longest) {
      for (std::size_t len = text.size() - start; len > 0; --len) {
        if (match_internal(pattern_, text.substr(start, len))) {
          result.matched = true;
          result.match_start = start;
          result.match_length = len;
          return result;
        }
      }
    } else {
      for (std::size_t len = 1; len <= text.size() - start; ++len) {
        if (match_internal(pattern_, text.substr(start, len))) {
          result.matched = true;
          result.match_start = start;
          result.match_length = len;
          return result;
        }
      }
    }
  }
  return result;
}

std::string Pattern::replace_first(std::string_view text, std::string_view replacement) const {
  const auto match = find_match(text, true, false);
  if (!match.matched) return std::string(text);
  std::string result(text.substr(0, match.match_start));
  result.append(replacement);
  result.append(text.substr(match.match_start + match.match_length));
  return result;
}

std::string Pattern::replace_all(std::string_view text, std::string_view replacement) const {
  std::string result;
  std::size_t cursor = 0;
  while (cursor < text.size()) {
    const auto match = find_match(text.substr(cursor), false, false);
    if (!match.matched) {
      result.append(text.substr(cursor));
      break;
    }
    result.append(text.substr(cursor, match.match_start));
    result.append(replacement);
    cursor += match.match_start + (match.match_length == 0 ? 1 : match.match_length);
  }
  return result;
}

std::vector<std::string> Pattern::glob(std::string_view pattern_str) {
  std::vector<std::string> results;
  std::string dir_part = ".";
  std::string file_part(pattern_str);
  const std::size_t last_slash = pattern_str.rfind('/');
  if (last_slash != std::string_view::npos) {
    dir_part = pattern_str.substr(0, last_slash == 0 ? 1 : last_slash);
    file_part = pattern_str.substr(last_slash + 1);
  }

  DIR* dp = opendir(dir_part.c_str());
  if (dp == nullptr) return {std::string(pattern_str)};

  Pattern pat(file_part, true);
  struct dirent* entry = nullptr;
  while ((entry = readdir(dp)) != nullptr) {
    const std::string_view name(entry->d_name);
    if (name == "." || name == "..") continue;
    if (!file_part.starts_with(".") && name.starts_with(".")) continue;
    if (pat.matches(name)) {
      if (last_slash != std::string_view::npos) {
        results.push_back(std::string(pattern_str.substr(0, last_slash + 1)) + entry->d_name);
      } else {
        results.push_back(entry->d_name);
      }
    }
  }
  closedir(dp);

  if (results.empty()) return {std::string(pattern_str)};
  std::sort(results.begin(), results.end());
  return results;
}

bool pattern_match(std::string_view pattern, std::string_view text, bool extglob) {
  return Pattern(pattern, extglob).matches(text);
}

}  // namespace splice_shell::expand
