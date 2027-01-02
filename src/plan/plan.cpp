#include "plan/plan.hpp"
#include <string_view>

#include <fcntl.h>
#include <sstream>

namespace splice_shell::plan {
namespace {


bool indexed_assignment_name(std::string_view name) {
  const std::size_t open = name.find('[');
  if (open == std::string_view::npos || open == 0 || name.back() != ']') return false;
  if (name.find(']', open) != name.size() - 1) return false;
  if (open + 1 >= name.size() - 1) return false;
  return expand::valid_name(name.substr(0, open));
}

bool assignment_name(std::string_view value, std::string& name, std::string& assignment) {
  const std::size_t separator = value.find('=');
  if (separator == std::string_view::npos) return false;
  name = std::string(value.substr(0, separator));
  assignment = std::string(value.substr(separator + 1));
  std::string_view base = name;
  if (!base.empty() && base.back() == '+') base.remove_suffix(1);
  return expand::valid_name(base) || indexed_assignment_name(base);
}

std::string json_escape(std::string_view value) {
  std::string result;
  for (char character : value) {
    if (character == '"') result += "\\\"";
    else if (character == '\\') result += "\\\\";
    else if (character == '\n') result += "\\n";
    else result.push_back(character);
  }
  return result;
}

}  // namespace

const char* descriptor_action_name(DescriptorActionKind kind) noexcept {
  switch (kind) {
    case DescriptorActionKind::Open: return "open";
    case DescriptorActionKind::Append: return "append";
    case DescriptorActionKind::Duplicate: return "duplicate";
    case DescriptorActionKind::Close: return "close";
    case DescriptorActionKind::HereDocument: return "here-document";
  }
  return "unknown";
}

void PlanBuilder::fail(ExecutionPlan& plan, std::string message) {
  if (plan.error.empty()) plan.error = std::move(message);
}

bool PlanBuilder::build_redirection(const syntax::Redirection& redirection,
                                    PlannedCommand& plan) {
  auto target = expander_.word(redirection.target, expand::ExpansionContext::Redirection);
  if (!target.ok()) {
    return false;
  }
  const std::string value = target.fields.empty() ? std::string{} : target.fields.front().value;
  DescriptorAction action;
  action.fd = redirection.fd;
  action.span = redirection.span;
  switch (redirection.kind) {
    case syntax::RedirectionKind::Input:
      action.kind = DescriptorActionKind::Open;
      action.flags = O_RDONLY;
      action.path = value;
      break;
    case syntax::RedirectionKind::Output:
      action.kind = DescriptorActionKind::Open;
      action.flags = O_WRONLY | O_CREAT | O_TRUNC;
      action.path = value;
      break;
    case syntax::RedirectionKind::Append:
      action.kind = DescriptorActionKind::Append;
      action.flags = O_WRONLY | O_CREAT | O_APPEND;
      action.path = value;
      break;
    case syntax::RedirectionKind::DupInput:
    case syntax::RedirectionKind::DupOutput:
      if (value == "-") {
        action.kind = DescriptorActionKind::Close;
      } else {
        try {
          action.kind = DescriptorActionKind::Duplicate;
          action.target_fd = std::stoi(value);
        } catch (...) {
          return false;
        }
      }
      break;
    case syntax::RedirectionKind::HereDocument:
    case syntax::RedirectionKind::HereDocumentStrip:
      action.kind = DescriptorActionKind::HereDocument;
      action.body = redirection.here_body;
      break;
    case syntax::RedirectionKind::HereString:
      action.kind = DescriptorActionKind::HereDocument;
      action.body = value + "\n";
      break;
    case syntax::RedirectionKind::OutputClobber:
      action.kind = DescriptorActionKind::Open;
      action.flags = O_WRONLY | O_CREAT | O_TRUNC;
      action.force_clobber = true;
      action.path = value;
      break;
    case syntax::RedirectionKind::OutputAndStderr: {
      action.kind = DescriptorActionKind::Open;
      action.flags = O_WRONLY | O_CREAT | O_TRUNC;
      action.path = value;
      action.fd = 1;
      plan.descriptors.push_back(action);
      DescriptorAction dup_err;
      dup_err.fd = 2;
      dup_err.kind = DescriptorActionKind::Duplicate;
      dup_err.target_fd = 1;
      dup_err.span = redirection.span;
      plan.descriptors.push_back(std::move(dup_err));
      return true;
    }
    case syntax::RedirectionKind::AppendAndStderr: {
      action.kind = DescriptorActionKind::Append;
      action.flags = O_WRONLY | O_CREAT | O_APPEND;
      action.path = value;
      action.fd = 1;
      plan.descriptors.push_back(action);
      DescriptorAction dup_err;
      dup_err.fd = 2;
      dup_err.kind = DescriptorActionKind::Duplicate;
      dup_err.target_fd = 1;
      dup_err.span = redirection.span;
      plan.descriptors.push_back(std::move(dup_err));
      return true;
    }
  }
  plan.descriptors.push_back(std::move(action));
  return true;
}

namespace {
// A word is an assignment candidate when it starts with an unquoted NAME=.
bool assignment_candidate(const syntax::Word& word) {
  if (word.parts.empty() || word.parts.front().kind != syntax::WordPartKind::Literal) return false;
  const std::string& text = word.parts.front().text;
  const std::size_t separator = text.find('=');
  if (separator == std::string::npos || separator == 0) return false;
  std::string_view candidate = std::string_view(text).substr(0, separator);
  if (!candidate.empty() && candidate.back() == '+') candidate.remove_suffix(1);
  return expand::valid_name(candidate) || indexed_assignment_name(candidate);
}
}  // namespace

bool PlanBuilder::build_simple(const syntax::SimpleCommand& command, PlannedCommand& plan) {
  plan.span = command.span;
  bool prefix = true;
  for (const auto& word : command.words) {
    const bool assignment_word = prefix && assignment_candidate(word);
    if (word.array_initializer) {
      if (!assignment_word) return false;
      const std::string name = word.parts.front().text.substr(0, word.parts.front().text.find('='));
      auto elements = expander_.words(*word.array_initializer, expand::ExpansionContext::CommandWord);
      if (!elements.ok()) return false;
      std::vector<std::string> values;
      for (const auto& field : elements.fields) values.push_back(field.value);
      plan.array_initializers.emplace(plan.assignments.size(), values);
      plan.assignments.emplace_back(name, values.empty() ? std::string{} : values.front());
      if (elements.saw_command_substitution) {
        plan.saw_command_substitution = true;
        plan.command_substitution_status = elements.command_substitution_status;
      }
      continue;
    }
    expand::ExpansionResult expanded;
    if (assignment_word) {
      expanded = expander_.word(word, expand::ExpansionContext::Assignment);
    } else {
      // Brace expansion runs before the other expansions of a command word.
      expanded = expander_.words({word}, expand::ExpansionContext::CommandWord);
    }
    if (!expanded.ok()) return false;
    if (expanded.fields.empty()) continue;
    if (assignment_word && expanded.fields.size() == 1) {
      std::string name;
      std::string value;
      if (assignment_name(expanded.fields.front().value, name, value)) {
        plan.assignments.emplace_back(name, value);
        if (expanded.saw_command_substitution) {
          plan.saw_command_substitution = true;
          plan.command_substitution_status = expanded.command_substitution_status;
        }
        continue;
      }
    }
    prefix = false;
    for (const auto& field : expanded.fields) plan.argv.push_back(field.value);
  }
  // Compound array assignment is currently supported as an assignment-only command.
  if (!plan.array_initializers.empty() && !plan.argv.empty()) return false;
  for (const auto& redirection : command.redirections) {
    if (!build_redirection(redirection, plan)) return false;
  }
  plan.environment = state_.environment();
  plan.parent_builtin_eligible = plan.argv.size() > 0;
  return true;
}

bool PlanBuilder::build_command(const syntax::CommandPtr& command, ExecutionPlan& plan) {
  if (command == nullptr) {
    fail(plan, "cannot build a plan for an empty command");
    return false;
  }
  plan.span = command->span;
  plan.negated = command->negated;
  switch (command->kind) {
    case syntax::CommandKind::Simple: {
      PlannedCommand stage;
      if (!build_simple(command->simple, stage)) {
        fail(plan, "word or redirection expansion failed");
        return false;
      }
      plan.stages.push_back(std::move(stage));
      return true;
    }
    case syntax::CommandKind::Pipeline:
      for (std::size_t index = 0; index < command->children.size(); ++index) {
        if (!build_command(command->children[index], plan)) return false;
        if (index < command->operators.size() && command->operators[index] == "|&" && !plan.stages.empty()) {
          // Bash performs the implicit 2>&1 after explicit redirections.
          DescriptorAction merge;
          merge.kind = DescriptorActionKind::Duplicate;
          merge.fd = 2;
          merge.target_fd = 1;
          plan.stages.back().descriptors.push_back(std::move(merge));
        }
      }
      // Building child stages updates the shared plan; the outer pipeline
      // owns the final status negation, not its last simple command.
      plan.negated = command->negated;
      return true;
    case syntax::CommandKind::Background:
      plan.background = true;
      return command->children.empty() ? false : build_command(command->children.front(), plan);
    case syntax::CommandKind::Subshell:
    case syntax::CommandKind::Group:
    case syntax::CommandKind::If:
    case syntax::CommandKind::For:
    case syntax::CommandKind::While:
    case syntax::CommandKind::Until:
    case syntax::CommandKind::Case: {
      PlannedCommand stage;
      stage.span = command->span;
      stage.compound_node = command;
      for (const auto& redirection : command->redirections) {
        if (!build_redirection(redirection, stage)) return false;
      }
      stage.environment = state_.environment();
      plan.stages.push_back(std::move(stage));
      return true;
    }
    default:
      fail(plan, "this command form is not yet executable in the planner");
      return false;
  }
}

ExecutionPlan PlanBuilder::build(const syntax::CommandPtr& command) {
  ExecutionPlan plan;
  build_command(command, plan);
  return plan;
}

std::string PlanBuilder::dump_json(const ExecutionPlan& plan) const {
  std::ostringstream out;
  out << "{\"span\":[" << plan.span.begin << ',' << plan.span.end
      << "],\"background\":" << (plan.background ? "true" : "false")
      << ",\"negated\":" << (plan.negated ? "true" : "false") << ",\"error\":\""
      << json_escape(plan.error) << "\",\"stages\":[";
  for (std::size_t stage_index = 0; stage_index < plan.stages.size(); ++stage_index) {
    if (stage_index != 0) out << ',';
    const auto& stage = plan.stages[stage_index];
    out << "{\"argv\":[";
    for (std::size_t arg_index = 0; arg_index < stage.argv.size(); ++arg_index) {
      if (arg_index != 0) out << ',';
      out << '"' << json_escape(stage.argv[arg_index]) << '"';
    }
    out << "],\"descriptors\":[";
    for (std::size_t action_index = 0; action_index < stage.descriptors.size(); ++action_index) {
      if (action_index != 0) out << ',';
      const auto& action = stage.descriptors[action_index];
      out << "{\"kind\":\"" << descriptor_action_name(action.kind)
          << "\",\"fd\":" << action.fd << ",\"target_fd\":" << action.target_fd
          << ",\"path\":\"" << json_escape(action.path) << "\"}";
    }
    out << "]}";
  }
  out << "]}";
  return out.str();
}

}  // namespace splice_shell::plan
