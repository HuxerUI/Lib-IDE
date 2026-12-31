#include <huxerui/ide/language.h>
#include "runtime_internal.h"
#include <huxerui/ide/project.h>
#include <huxerui/ide/vfs.h>

#include <huxerui/process.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#if !defined(__EMSCRIPTEN__)
#include <thread>
#endif

#if defined(_WIN32)
#include <windows.h>
#elif !defined(__EMSCRIPTEN__)
#include <unistd.h>
#endif

namespace huxerui::ide {
namespace {

using Json = nlohmann::json;

std::int64_t CurrentProcessId() {
#if defined(_WIN32)
  return static_cast<std::int64_t>(::GetCurrentProcessId());
#elif !defined(__EMSCRIPTEN__)
  return static_cast<std::int64_t>(::getpid());
#else
  return 0;
#endif
}

std::string NormalizeLspUri(std::string_view raw) {
  return NormalizeUri(raw);
}

sdk::TextPosition ParsePosition(const Json& j) {
  sdk::TextPosition pos;
  if (j.is_object()) {
    if (j.contains("line") && j["line"].is_number_integer()) {
      pos.line = static_cast<std::uint32_t>(std::max<std::int64_t>(0, j["line"].get<std::int64_t>()));
    }
    if (j.contains("character") && j["character"].is_number_integer()) {
      pos.column = static_cast<std::uint32_t>(std::max<std::int64_t>(0, j["character"].get<std::int64_t>()));
    }
  }
  return pos;
}

sdk::TextRange ParseRange(const Json& j) {
  sdk::TextRange r;
  if (j.is_object()) {
    if (j.contains("start")) {
      r.start = ParsePosition(j["start"]);
    }
    if (j.contains("end")) {
      r.end = ParsePosition(j["end"]);
    }
  }
  return r;
}

Json SerializePosition(sdk::TextPosition pos) {
  return Json{{"line", pos.line}, {"character", pos.column}};
}

Json SerializeRange(sdk::TextRange range) {
  return Json{{"start", SerializePosition(range.start)}, {"end", SerializePosition(range.end)}};
}

sdk::DiagnosticSeverity ParseDiagnosticSeverity(const Json& j) {
  if (!j.is_number_integer()) {
    return sdk::DiagnosticSeverity::Error;
  }
  switch (j.get<int>()) {
    case 1:
      return sdk::DiagnosticSeverity::Error;
    case 2:
      return sdk::DiagnosticSeverity::Warning;
    case 3:
      return sdk::DiagnosticSeverity::Information;
    case 4:
      return sdk::DiagnosticSeverity::Hint;
    default:
      return sdk::DiagnosticSeverity::Error;
  }
}

sdk::Diagnostic ParseDiagnostic(const Json& j) {
  sdk::Diagnostic diag;
  if (!j.is_object()) {
    return diag;
  }
  if (j.contains("range")) {
    diag.range = ParseRange(j["range"]);
  }
  if (j.contains("severity")) {
    diag.severity = ParseDiagnosticSeverity(j["severity"]);
  }
  if (j.contains("code")) {
    if (j["code"].is_number_integer()) {
      diag.code = static_cast<std::int32_t>(j["code"].get<std::int64_t>());
    } else if (j["code"].is_string()) {
      diag.code = j["code"].get<std::string>();
    }
  }
  if (j.contains("source") && j["source"].is_string()) {
    diag.source = j["source"].get<std::string>();
  }
  if (j.contains("message") && j["message"].is_string()) {
    diag.message = j["message"].get<std::string>();
  }
  if (j.contains("tags") && j["tags"].is_array()) {
    for (const auto& t : j["tags"]) {
      if (!t.is_number_integer()) {
        continue;
      }
      const int tv = t.get<int>();
      if (tv == 1) {
        diag.tags.push_back(sdk::DiagnosticTag::Unnecessary);
      } else if (tv == 2) {
        diag.tags.push_back(sdk::DiagnosticTag::Deprecated);
      }
    }
  }
  if (j.contains("relatedInformation") && j["relatedInformation"].is_array()) {
    for (const auto& r : j["relatedInformation"]) {
      if (!r.is_object() || !r.contains("location") || !r["location"].is_object()) {
        continue;
      }
      const auto& loc = r["location"];
      sdk::DiagnosticRelatedInfo info;
      if (loc.contains("uri") && loc["uri"].is_string()) {
        info.location.uri = NormalizeLspUri(loc["uri"].get<std::string>());
      }
      if (loc.contains("range")) {
        info.location.range = ParseRange(loc["range"]);
      }
      if (r.contains("message") && r["message"].is_string()) {
        info.message = r["message"].get<std::string>();
      }
      diag.related.push_back(std::move(info));
    }
  }
  return diag;
}

Json SerializeDiagnostic(const sdk::Diagnostic& d) {
  Json j{
      {"range", SerializeRange(d.range)},
      {"severity", static_cast<int>(d.severity)},
      {"message", d.message},
  };
  if (!d.source.empty()) {
    j["source"] = d.source;
  }
  if (const auto* code_int = std::get_if<std::int32_t>(&d.code)) {
    j["code"] = *code_int;
  } else if (const auto* code_str = std::get_if<std::string>(&d.code)) {
    j["code"] = *code_str;
  }
  return j;
}

sdk::CompletionKind ParseCompletionKind(const Json& j) {
  if (!j.is_number_integer()) {
    return sdk::CompletionKind::Text;
  }
  switch (j.get<int>()) {
    case 2:
      return sdk::CompletionKind::Method;
    case 3:
      return sdk::CompletionKind::Function;
    case 4:
      return sdk::CompletionKind::Constructor;
    case 5:
      return sdk::CompletionKind::Field;
    case 6:
      return sdk::CompletionKind::Variable;
    case 7:
      return sdk::CompletionKind::Class;
    case 8:
      return sdk::CompletionKind::Interface;
    case 9:
      return sdk::CompletionKind::Module;
    case 10:
      return sdk::CompletionKind::Property;
    case 13:
    case 20:
      return sdk::CompletionKind::Enum;
    case 14:
      return sdk::CompletionKind::Keyword;
    case 15:
      return sdk::CompletionKind::Snippet;
    case 17:
    case 19:
      return sdk::CompletionKind::File;
    case 21:
      return sdk::CompletionKind::Constant;
    case 22:
      return sdk::CompletionKind::Struct;
    default:
      return sdk::CompletionKind::Text;
  }
}

std::string ParseMarkupValue(const Json& j) {
  if (j.is_string()) {
    return j.get<std::string>();
  }
  if (j.is_object()) {
    if (j.contains("value") && j["value"].is_string()) {
      const std::string val = j["value"].get<std::string>();
      if (j.contains("language") && j["language"].is_string()) {
        return "```" + j["language"].get<std::string>() + "\n" + val + "\n```";
      }
      return val;
    }
  }
  if (j.is_array()) {
    std::string combined;
    for (const auto& elem : j) {
      const std::string part = ParseMarkupValue(elem);
      if (!part.empty()) {
        if (!combined.empty()) {
          combined += "\n\n";
        }
        combined += part;
      }
    }
    return combined;
  }
  return {};
}

std::optional<sdk::TextEdit> ParseTextEdit(const Json& j) {
  if (!j.is_object() || !j.contains("newText") || !j["newText"].is_string()) {
    return std::nullopt;
  }
  sdk::TextEdit edit;
  if (j.contains("range")) {
    edit.range = ParseRange(j["range"]);
  } else if (j.contains("replace")) {
    edit.range = ParseRange(j["replace"]);
  } else if (j.contains("insert")) {
    edit.range = ParseRange(j["insert"]);
  } else {
    return std::nullopt;
  }
  edit.new_text = j["newText"].get<std::string>();
  return edit;
}

sdk::SemanticTokenKind MapSemanticTokenTypeName(std::string_view name) {
  if (name == "namespace" || name == "module") return sdk::SemanticTokenKind::Namespace;
  if (name == "type") return sdk::SemanticTokenKind::Type;
  if (name == "class") return sdk::SemanticTokenKind::Class;
  if (name == "enum") return sdk::SemanticTokenKind::Enum;
  if (name == "interface" || name == "concept") return sdk::SemanticTokenKind::Interface;
  if (name == "struct") return sdk::SemanticTokenKind::Struct;
  if (name == "typeParameter") return sdk::SemanticTokenKind::TypeParameter;
  if (name == "parameter") return sdk::SemanticTokenKind::Parameter;
  if (name == "variable") return sdk::SemanticTokenKind::Variable;
  if (name == "property" || name == "field") return sdk::SemanticTokenKind::Property;
  if (name == "enumMember") return sdk::SemanticTokenKind::EnumMember;
  if (name == "function") return sdk::SemanticTokenKind::Function;
  if (name == "method" || name == "member") return sdk::SemanticTokenKind::Method;
  if (name == "macro") return sdk::SemanticTokenKind::Macro;
  if (name == "keyword" || name == "modifier") return sdk::SemanticTokenKind::Keyword;
  if (name == "comment") return sdk::SemanticTokenKind::Comment;
  if (name == "string" || name == "regexp") return sdk::SemanticTokenKind::String;
  if (name == "number") return sdk::SemanticTokenKind::Number;
  if (name == "operator") return sdk::SemanticTokenKind::Operator;
  if (name == "decorator" || name == "attribute" || name == "label") return sdk::SemanticTokenKind::Decorator;
  return sdk::SemanticTokenKind::Variable;
}

std::uint32_t MapSemanticTokenModifierName(std::string_view name) {
  using M = sdk::SemanticTokenModifiers;
  if (name == "declaration") return M::kDeclaration;
  if (name == "definition") return M::kDefinition;
  if (name == "readonly") return M::kReadonly;
  if (name == "static" || name == "classScope" || name == "fileScope" || name == "globalScope") return M::kStatic;
  if (name == "deprecated") return M::kDeprecated;
  if (name == "abstract" || name == "virtual") return M::kAbstract;
  if (name == "async") return M::kAsync;
  if (name == "modification" || name == "usedAsMutableReference" || name == "usedAsMutablePointer") {
    return M::kModification;
  }
  if (name == "documentation") return M::kDocumentation;
  if (name == "defaultLibrary") return M::kDefaultLibrary;
  return M::kNone;
}

std::vector<sdk::SemanticToken> DecodeSemanticTokensData(const Json& data,
    const std::vector<sdk::SemanticTokenKind>& legend_types, const std::vector<std::uint32_t>& legend_mods) {
  std::vector<sdk::SemanticToken> out;
  if (!data.is_array() || data.size() < 5) {
    return out;
  }
  const std::size_t count = data.size() / 5;
  out.reserve(count);
  std::uint32_t cur_line = 0;
  std::uint32_t cur_col = 0;
  for (std::size_t i = 0; i + 4 < data.size(); i += 5) {
    if (!data[i].is_number_integer() || !data[i + 1].is_number_integer() || !data[i + 2].is_number_integer() ||
        !data[i + 3].is_number_integer() || !data[i + 4].is_number_integer()) {
      continue;
    }
    const std::uint32_t delta_line = static_cast<std::uint32_t>(std::max<std::int64_t>(0, data[i].get<std::int64_t>()));
    const std::uint32_t delta_start =
        static_cast<std::uint32_t>(std::max<std::int64_t>(0, data[i + 1].get<std::int64_t>()));
    const std::uint32_t length =
        static_cast<std::uint32_t>(std::max<std::int64_t>(0, data[i + 2].get<std::int64_t>()));
    const std::size_t type_idx = static_cast<std::size_t>(std::max<std::int64_t>(0, data[i + 3].get<std::int64_t>()));
    const std::uint32_t raw_mods =
        static_cast<std::uint32_t>(std::max<std::int64_t>(0, data[i + 4].get<std::int64_t>()));

    if (delta_line > 0) {
      cur_line += delta_line;
      cur_col = delta_start;
    } else {
      cur_col += delta_start;
    }
    if (length == 0) {
      continue;
    }
    const sdk::SemanticTokenKind kind =
        (type_idx < legend_types.size()) ? legend_types[type_idx] : sdk::SemanticTokenKind::Variable;
    std::uint32_t mapped_mods = sdk::SemanticTokenModifiers::kNone;
    for (std::size_t bit = 0; bit < legend_mods.size() && bit < 32; ++bit) {
      if ((raw_mods & (1u << bit)) != 0u) {
        mapped_mods |= legend_mods[bit];
      }
    }
    out.push_back(sdk::SemanticToken{
        .line = cur_line,
        .start_column = cur_col,
        .length = length,
        .kind = kind,
        .modifiers = mapped_mods,
    });
  }
  return out;
}

std::optional<sdk::SignatureHelp> ParseSignatureHelp(const Json& j) {
  if (!j.is_object() || !j.contains("signatures") || !j["signatures"].is_array() || j["signatures"].empty()) {
    return std::nullopt;
  }
  sdk::SignatureHelp help;
  if (j.contains("activeSignature") && j["activeSignature"].is_number_integer()) {
    help.active_signature =
        static_cast<std::uint32_t>(std::max<std::int64_t>(0, j["activeSignature"].get<std::int64_t>()));
  }
  if (j.contains("activeParameter") && j["activeParameter"].is_number_integer()) {
    help.active_parameter =
        static_cast<std::uint32_t>(std::max<std::int64_t>(0, j["activeParameter"].get<std::int64_t>()));
  }
  for (const auto& s : j["signatures"]) {
    if (!s.is_object() || !s.contains("label") || !s["label"].is_string()) {
      continue;
    }
    sdk::SignatureInfo info;
    info.label = s["label"].get<std::string>();
    if (s.contains("documentation")) {
      info.documentation = ParseMarkupValue(s["documentation"]);
    }
    if (s.contains("activeParameter") && s["activeParameter"].is_number_integer()) {
      info.active_parameter =
          static_cast<std::uint32_t>(std::max<std::int64_t>(0, s["activeParameter"].get<std::int64_t>()));
    }
    if (s.contains("parameters") && s["parameters"].is_array()) {
      for (const auto& p : s["parameters"]) {
        if (!p.is_object() || !p.contains("label")) {
          continue;
        }
        sdk::ParameterInfo pinfo;
        const auto& lbl = p["label"];
        if (lbl.is_string()) {
          pinfo.label = lbl.get<std::string>();
        } else if (lbl.is_array() && lbl.size() >= 2 && lbl[0].is_number_integer() && lbl[1].is_number_integer()) {
          const std::uint32_t st =
              static_cast<std::uint32_t>(std::max<std::int64_t>(0, lbl[0].get<std::int64_t>()));
          const std::uint32_t en =
              static_cast<std::uint32_t>(std::max<std::int64_t>(0, lbl[1].get<std::int64_t>()));
          if (en > st) {
            pinfo.label_start = st;
            pinfo.label_end = en;
          }
        }
        if (p.contains("documentation")) {
          pinfo.documentation = ParseMarkupValue(p["documentation"]);
        }
        info.parameters.push_back(std::move(pinfo));
      }
    }
    help.signatures.push_back(std::move(info));
  }
  if (help.signatures.empty()) {
    return std::nullopt;
  }
  if (help.active_signature >= help.signatures.size()) {
    help.active_signature = 0;
  }
  return help;
}

std::vector<sdk::Location> ParseLocations(const Json& result) {
  std::vector<sdk::Location> out;
  auto push_one = [&](const Json& obj) {
    if (!obj.is_object()) {
      return;
    }
    if (obj.contains("uri") && obj["uri"].is_string() && obj.contains("range")) {
      out.push_back(sdk::Location{
          .uri = NormalizeLspUri(obj["uri"].get<std::string>()),
          .range = ParseRange(obj["range"]),
      });
    } else if (obj.contains("targetUri") && obj["targetUri"].is_string()) {
      const Json& r = obj.contains("targetSelectionRange") ? obj["targetSelectionRange"] : obj["targetRange"];
      out.push_back(sdk::Location{
          .uri = NormalizeLspUri(obj["targetUri"].get<std::string>()),
          .range = ParseRange(r),
      });
    }
  };
  if (result.is_object()) {
    push_one(result);
  } else if (result.is_array()) {
    for (const auto& item : result) {
      push_one(item);
    }
  }
  return out;
}

std::optional<sdk::CallHierarchyItem> ParseCallHierarchyItem(const Json& obj) {
  if (!obj.is_object() || !obj.contains("name") || !obj["name"].is_string() ||
      !obj.contains("uri") || !obj["uri"].is_string()) {
    return std::nullopt;
  }
  sdk::CallHierarchyItem item;
  item.name = obj["name"].get<std::string>();
  if (obj.contains("detail") && obj["detail"].is_string()) {
    item.detail = obj["detail"].get<std::string>();
  }
  if (obj.contains("kind") && obj["kind"].is_number_unsigned()) {
    item.kind = obj["kind"].get<std::uint32_t>();
  }
  item.uri = NormalizeLspUri(obj["uri"].get<std::string>());
  if (obj.contains("range") && obj["range"].is_object()) {
    item.range = ParseRange(obj["range"]);
  }
  if (obj.contains("selectionRange") && obj["selectionRange"].is_object()) {
    item.selection_range = ParseRange(obj["selectionRange"]);
  } else {
    item.selection_range = item.range;
  }
  if (obj.contains("data") && !obj["data"].is_null()) {
    item.opaque_data_json = obj["data"].dump();
  }
  return item;
}

Json SerializeCallHierarchyItem(const sdk::CallHierarchyItem& item) {
  Json obj{
      {"name", item.name},
      {"kind", item.kind},
      {"uri", NormalizeLspUri(item.uri)},
      {"range", SerializeRange(item.range)},
      {"selectionRange", SerializeRange(item.selection_range)},
  };
  if (!item.detail.empty()) {
    obj["detail"] = item.detail;
  }
  if (!item.opaque_data_json.empty()) {
    Json parsed = Json::parse(item.opaque_data_json, nullptr, false);
    if (!parsed.is_discarded()) {
      obj["data"] = std::move(parsed);
    }
  }
  return obj;
}

std::vector<sdk::CallHierarchyCall> ParseCallHierarchyCalls(const Json& arr, std::string_view item_key) {
  std::vector<sdk::CallHierarchyCall> out;
  if (!arr.is_array()) {
    return out;
  }
  const std::string key(item_key);
  for (const auto& entry : arr) {
    if (!entry.is_object() || !entry.contains(key)) {
      continue;
    }
    auto parsed_item = ParseCallHierarchyItem(entry[key]);
    if (!parsed_item) {
      continue;
    }
    sdk::CallHierarchyCall call;
    call.item = std::move(*parsed_item);
    if (entry.contains("fromRanges") && entry["fromRanges"].is_array()) {
      for (const auto& r : entry["fromRanges"]) {
        if (r.is_object()) {
          call.from_ranges.push_back(ParseRange(r));
        }
      }
    }
    out.push_back(std::move(call));
  }
  return out;
}

std::vector<sdk::FileTextEdits> ParseWorkspaceEdit(const Json& we) {
  std::vector<sdk::FileTextEdits> out;
  if (!we.is_object()) {
    return out;
  }
  if (we.contains("documentChanges") && we["documentChanges"].is_array()) {
    for (const auto& dc : we["documentChanges"]) {
      if (!dc.is_object() || !dc.contains("textDocument") || !dc.contains("edits") || !dc["edits"].is_array()) {
        continue;
      }
      const auto& td = dc["textDocument"];
      if (!td.is_object() || !td.contains("uri") || !td["uri"].is_string()) {
        continue;
      }
      sdk::FileTextEdits batch;
      batch.uri = NormalizeLspUri(td["uri"].get<std::string>());
      for (const auto& e : dc["edits"]) {
        if (auto parsed = ParseTextEdit(e)) {
          batch.edits.push_back(std::move(*parsed));
        }
      }
      if (!batch.edits.empty()) {
        out.push_back(std::move(batch));
      }
    }
    return out;
  }
  if (we.contains("changes") && we["changes"].is_object()) {
    for (auto it = we["changes"].begin(); it != we["changes"].end(); ++it) {
      if (!it.value().is_array()) {
        continue;
      }
      sdk::FileTextEdits batch;
      batch.uri = NormalizeLspUri(it.key());
      for (const auto& e : it.value()) {
        if (auto parsed = ParseTextEdit(e)) {
          batch.edits.push_back(std::move(*parsed));
        }
      }
      if (!batch.edits.empty()) {
        out.push_back(std::move(batch));
      }
    }
  }
  return out;
}

void FlattenDocumentSymbols(const Json& arr, std::int32_t parent_index, std::vector<sdk::DocumentSymbolEntry>& out) {
  if (!arr.is_array()) {
    return;
  }
  for (const auto& item : arr) {
    if (!item.is_object() || !item.contains("name") || !item["name"].is_string()) {
      continue;
    }
    sdk::DocumentSymbolEntry entry;
    entry.name = item["name"].get<std::string>();
    if (item.contains("detail") && item["detail"].is_string()) {
      entry.detail = item["detail"].get<std::string>();
    }
    if (item.contains("kind") && item["kind"].is_number_integer()) {
      entry.kind = static_cast<std::uint32_t>(std::max<std::int64_t>(0, item["kind"].get<std::int64_t>()));
    }
    if (item.contains("range")) {
      entry.range = ParseRange(item["range"]);
      entry.selection_range = item.contains("selectionRange") ? ParseRange(item["selectionRange"]) : entry.range;
    } else if (item.contains("location") && item["location"].is_object() && item["location"].contains("range")) {
      entry.range = ParseRange(item["location"]["range"]);
      entry.selection_range = entry.range;
    }
    entry.parent_index = parent_index;
    const std::int32_t self_idx = static_cast<std::int32_t>(out.size());
    out.push_back(std::move(entry));
    if (item.contains("children") && item["children"].is_array()) {
      FlattenDocumentSymbols(item["children"], self_idx, out);
    }
  }
}

std::string ParseInlayHintLabel(const Json& label) {
  if (label.is_string()) {
    return label.get<std::string>();
  }
  if (label.is_array()) {
    std::string out;
    for (const auto& part : label) {
      if (part.is_object() && part.contains("value") && part["value"].is_string()) {
        out += part["value"].get<std::string>();
      }
    }
    return out;
  }
  return {};
}

std::vector<std::size_t> LineStarts(std::string_view text) {
  std::vector<std::size_t> starts;
  starts.push_back(0);
  for (std::size_t i = 0; i < text.size(); ++i) {
    if (text[i] == '\n') {
      starts.push_back(i + 1);
    }
  }
  return starts;
}

std::size_t Utf16ToByte(std::string_view text, const std::vector<std::size_t>& starts, sdk::TextPosition pos) {
  if (starts.empty()) {
    return 0;
  }
  const std::size_t line = std::min<std::size_t>(pos.line, starts.size() - 1);
  const std::size_t beg = starts[line];
  std::size_t end = (line + 1 < starts.size()) ? starts[line + 1] : text.size();
  if (end > beg && text[end - 1] == '\n') {
    --end;
  }
  if (end > beg && text[end - 1] == '\r') {
    --end;
  }
  std::size_t idx = beg;
  std::uint32_t col = 0;
  while (idx < end && col < pos.column) {
    const unsigned char c = static_cast<unsigned char>(text[idx]);
    std::size_t step = 1;
    std::uint32_t u16 = 1;
    if ((c & 0x80U) == 0) {
      step = 1;
    } else if ((c & 0xE0U) == 0xC0U) {
      step = 2;
    } else if ((c & 0xF0U) == 0xE0U) {
      step = 3;
    } else if ((c & 0xF8U) == 0xF0U) {
      step = 4;
      u16 = 2;
    }
    if (idx + step > end) {
      break;
    }
    idx += step;
    col += u16;
  }
  return idx;
}

void ApplyChangesToShadowText(std::string& text, const std::vector<sdk::DocumentChange>& changes) {
  for (const auto& ch : changes) {
    if (!ch.range) {
      text = ch.text;
      continue;
    }
    const auto starts = LineStarts(text);
    const std::size_t s = Utf16ToByte(text, starts, ch.range->start);
    const std::size_t e = Utf16ToByte(text, starts, ch.range->end);
    if (s <= e && e <= text.size()) {
      text.replace(s, e - s, ch.text);
    }
  }
}

#if !defined(__EMSCRIPTEN__)

struct PendingRpc final {
  std::mutex mutex;
  std::condition_variable cv;
  bool completed = false;
  bool failed = false;
  int error_code = 0;
  Json result;
  std::string error;
};

struct RpcOutcome final {
  std::optional<Json> result;
  int error_code = 0;
  bool failed = false;
};

constexpr int kLspErrorContentModified = -32801;

struct LspSession final : std::enable_shared_from_this<LspSession> {
  std::string provider_id;
  std::int64_t request_timeout_ms = 10000;
  std::optional<TaskScope> task_scope;
  std::shared_ptr<sdk::DiagnosticSink> sink;
  std::function<void(std::string_view, bool)> log_callback;
  std::function<void(std::string)> on_unexpected_exit;
  std::function<void(detail::LanguageDecorationRefreshKind)> on_decorations_refresh;

  std::optional<huxerui::process::Process> proc;
  std::mutex write_mutex;
  std::condition_variable write_cv;
  std::deque<std::string> write_queue;
  bool writer_stop = false;
  std::thread writer_thread;
  std::thread stdout_thread;
  std::thread stderr_thread;

  std::atomic<bool> closed{false};
  std::atomic<bool> shutdown_requested{false};
  std::atomic<std::int64_t> next_id{1};

  std::mutex pending_mutex;
  std::map<std::int64_t, std::shared_ptr<PendingRpc>> pending;

  std::mutex cap_mutex;
  int sync_kind = 2;
  bool supports_pull_diagnostics = false;
  bool supports_inlay_hints = true;
  bool supports_semantic_tokens_range = false;
  bool supports_semantic_tokens_full = false;
  bool supports_document_highlights = false;
  bool supports_signature_help = false;
  bool supports_formatting = false;
  bool supports_range_formatting = false;
  bool supports_completion_resolve = false;
  bool supports_workspace_symbols = false;
  bool supports_implementation = false;
  bool supports_type_definition = false;
  bool supports_call_hierarchy = false;
  std::vector<sdk::SemanticTokenKind> semantic_legend_types;
  std::vector<std::uint32_t> semantic_legend_modifiers;
  std::vector<std::string> trigger_characters;
  std::vector<std::string> signature_trigger_characters = {"(", ","};
  std::map<std::string, std::string, std::less<>> progress_titles;
  std::map<std::string, std::string, std::less<>> shadow_texts;
  std::map<std::string, std::uint64_t, std::less<>> doc_generations;
  std::map<std::string, std::vector<sdk::SemanticToken>, std::less<>> semantic_full_cache;

  ~LspSession() {
    StopSync(false);
  }

  void LogLine(std::string_view line, bool is_error) {
    if (!log_callback || line.empty()) {
      return;
    }
    if (task_scope) {
      auto cb = log_callback;
      std::string copy(line);
      task_scope->Post([cb = std::move(cb), copy = std::move(copy), is_error] { cb(copy, is_error); });
    } else {
      log_callback(line, is_error);
    }
  }

  void RunWriterLoop(OutputStream stream) {
    for (;;) {
      std::string frame;
      {
        std::unique_lock lock(write_mutex);
        write_cv.wait(lock, [&] { return !write_queue.empty() || writer_stop; });
        if (write_queue.empty()) {
          break;
        }
        frame = std::move(write_queue.front());
        write_queue.pop_front();
      }
      const auto bytes =
          std::span<const std::byte>(reinterpret_cast<const std::byte*>(frame.data()), frame.size());
      auto res = stream.Write(bytes);
      if (!res.Succeeded()) {
        std::lock_guard lock(write_mutex);
        writer_stop = true;
        write_queue.clear();
        break;
      }
    }
    (void)stream.Close();
  }

  bool WriteFrame(const Json& msg) {
    if (closed.load(std::memory_order_acquire)) {
      return false;
    }
    const std::string payload = msg.dump();
    std::string frame = "Content-Length: " + std::to_string(payload.size()) + "\r\n\r\n" + payload;
    {
      std::lock_guard lock(write_mutex);
      if (writer_stop || closed.load(std::memory_order_acquire)) {
        return false;
      }
      write_queue.push_back(std::move(frame));
    }
    write_cv.notify_one();
    return true;
  }

  void SendNotification(std::string_view method, Json params) {
    Json msg{
        {"jsonrpc", "2.0"},
        {"method", method},
        {"params", std::move(params)},
    };
    (void)WriteFrame(msg);
  }

  void FailAllPending(std::string reason) {
    std::map<std::int64_t, std::shared_ptr<PendingRpc>> copy;
    {
      std::lock_guard lock(pending_mutex);
      copy = std::move(pending);
      pending.clear();
    }
    for (auto& [_, req] : copy) {
      std::lock_guard lock(req->mutex);
      req->failed = true;
      req->error = reason;
      req->completed = true;
      req->cv.notify_all();
    }
  }

  void DispatchIncomingMessage(const Json& msg) {
    if (!msg.is_object()) {
      return;
    }
    const bool has_id = msg.contains("id") && !msg["id"].is_null();
    const bool has_method = msg.contains("method") && msg["method"].is_string();

    if (has_id && !has_method) {
      // Response to a client request.
      if (!msg["id"].is_number_integer()) {
        return;
      }
      const std::int64_t id = msg["id"].get<std::int64_t>();
      std::shared_ptr<PendingRpc> req;
      {
        std::lock_guard lock(pending_mutex);
        if (const auto it = pending.find(id); it != pending.end()) {
          req = std::move(it->second);
          pending.erase(it);
        }
      }
      if (!req) {
        return;
      }
      std::lock_guard lock(req->mutex);
      if (msg.contains("error") && msg["error"].is_object()) {
        req->failed = true;
        req->error_code = msg["error"].value("code", 0);
        req->error = msg["error"].value("message", std::string("LSP request error"));
      } else {
        req->result = msg.contains("result") ? msg["result"] : Json(nullptr);
      }
      req->completed = true;
      req->cv.notify_all();
      return;
    }

    if (has_id && has_method) {
      // Server-to-client request: respond promptly so servers like clangd/clice never stall.
      const std::string method = msg["method"].get<std::string>();
      Json reply_result = nullptr;
      if (method == "workspace/semanticTokens/refresh") {
        std::function<void(detail::LanguageDecorationRefreshKind)> refresh_cb;
        {
          std::lock_guard lock(cap_mutex);
          semantic_full_cache.clear();
          refresh_cb = on_decorations_refresh;
        }
        if (refresh_cb) {
          if (task_scope) {
            task_scope->Post([cb = std::move(refresh_cb)] {
              cb(detail::LanguageDecorationRefreshKind::SemanticTokens);
            });
          } else {
            refresh_cb(detail::LanguageDecorationRefreshKind::SemanticTokens);
          }
        }
      } else if (method == "workspace/inlayHint/refresh") {
        std::function<void(detail::LanguageDecorationRefreshKind)> refresh_cb;
        {
          std::lock_guard lock(cap_mutex);
          refresh_cb = on_decorations_refresh;
        }
        if (refresh_cb) {
          if (task_scope) {
            task_scope->Post([cb = std::move(refresh_cb)] {
              cb(detail::LanguageDecorationRefreshKind::InlayHints);
            });
          } else {
            refresh_cb(detail::LanguageDecorationRefreshKind::InlayHints);
          }
        }
      } else if (method == "workspace/configuration" && msg.contains("params") && msg["params"].is_object() &&
          msg["params"].contains("items") && msg["params"]["items"].is_array()) {
        reply_result = Json::array();
        for (std::size_t i = 0; i < msg["params"]["items"].size(); ++i) {
          reply_result.push_back(Json::object());
        }
      }
      (void)WriteFrame(Json{
          {"jsonrpc", "2.0"},
          {"id", msg["id"]},
          {"result", std::move(reply_result)},
      });
      return;
    }

    if (!has_method) {
      return;
    }
    const std::string method = msg["method"].get<std::string>();
    const Json& params = msg.contains("params") ? msg["params"] : Json::object();

    if (method == "textDocument/publishDiagnostics" && params.is_object()) {
      if (!params.contains("uri") || !params["uri"].is_string()) {
        return;
      }
      sdk::DiagnosticsReport report;
      report.uri = NormalizeLspUri(params["uri"].get<std::string>());
      if (params.contains("version") && params["version"].is_number_integer()) {
        report.document_version =
            static_cast<std::uint64_t>(std::max<std::int64_t>(0, params["version"].get<std::int64_t>()));
      }
      if (params.contains("diagnostics") && params["diagnostics"].is_array()) {
        for (const auto& d : params["diagnostics"]) {
          report.items.push_back(ParseDiagnostic(d));
        }
      }
      if (sink && task_scope) {
        auto s = sink;
        auto pid = provider_id;
        auto scope = *task_scope;
        scope.Post([scope, s = std::move(s), pid = std::move(pid), rep = std::move(report)]() mutable {
          scope.Launch([s = std::move(s), pid = std::move(pid), rep = std::move(rep)]() mutable -> Task<void> {
            co_await s->OnDiagnosticsUpdatedAsync(std::move(pid), std::move(rep));
          });
        });
      }
      return;
    }

    if (method == "$/progress" && params.is_object() && params.contains("value") && params["value"].is_object()) {
      std::string token;
      if (params.contains("token")) {
        token = params["token"].is_string() ? params["token"].get<std::string>() : params["token"].dump();
      }
      const auto& val = params["value"];
      const std::string kind = val.value("kind", std::string{});
      sdk::ProgressUpdate upd;
      upd.token = token;
      {
        std::lock_guard lock(cap_mutex);
        if (kind == "begin") {
          const std::string title = val.value("title", std::string{});
          progress_titles[token] = title;
          upd.title = title;
          upd.message = val.value("message", std::string{});
        } else if (kind == "report") {
          if (const auto it = progress_titles.find(token); it != progress_titles.end()) {
            upd.title = it->second;
          }
          upd.message = val.value("message", std::string{});
        } else if (kind == "end") {
          progress_titles.erase(token);
          upd.done = true;
        }
      }
      if (val.contains("percentage") && val["percentage"].is_number_integer()) {
        upd.percentage = static_cast<std::uint32_t>(std::clamp<std::int64_t>(val["percentage"].get<std::int64_t>(), 0, 100));
      }
      if (sink && task_scope) {
        auto s = sink;
        auto pid = provider_id;
        auto scope = *task_scope;
        scope.Post([scope, s = std::move(s), pid = std::move(pid), u = std::move(upd)]() mutable {
          scope.Launch([s = std::move(s), pid = std::move(pid), u = std::move(u)]() mutable -> Task<void> {
            co_await s->OnProgressAsync(std::move(pid), std::move(u));
          });
        });
      }
      return;
    }

    if (method == "window/logMessage" && params.is_object()) {
      const std::string text = params.value("message", std::string{});
      const int type = params.value("type", 3);
      if (!text.empty()) {
        LogLine(text, type == 1);
      }
    }
  }

  void RunStdoutLoop(InputStream stream) {
    std::string buffer;
    buffer.reserve(16384);
    std::array<std::byte, 4096> chunk{};
    while (!closed.load(std::memory_order_acquire)) {
      auto read = stream.Read(chunk);
      if (!read.Succeeded() || read.Value() == 0) {
        break;
      }
      buffer.append(reinterpret_cast<const char*>(chunk.data()), read.Value());

      for (;;) {
        const std::size_t hdr_end = buffer.find("\r\n\r\n");
        if (hdr_end == std::string::npos) {
          break;
        }
        std::size_t content_length = 0;
        bool has_length = false;
        std::size_t line_start = 0;
        while (line_start < hdr_end) {
          std::size_t line_end = buffer.find("\r\n", line_start);
          if (line_end == std::string::npos || line_end > hdr_end) {
            line_end = hdr_end;
          }
          std::string_view hdr(buffer.data() + line_start, line_end - line_start);
          const std::size_t colon = hdr.find(':');
          if (colon != std::string_view::npos) {
            std::string key(hdr.substr(0, colon));
            std::transform(key.begin(), key.end(), key.begin(), [](unsigned char ch) {
              return static_cast<char>(std::tolower(ch));
            });
            if (key == "content-length") {
              std::string_view val = hdr.substr(colon + 1);
              while (!val.empty() && (val.front() == ' ' || val.front() == '\t')) {
                val.remove_prefix(1);
              }
              content_length = static_cast<std::size_t>(std::strtoull(std::string(val).c_str(), nullptr, 10));
              has_length = true;
            }
          }
          line_start = line_end + 2;
        }

        const std::size_t body_start = hdr_end + 4;
        if (!has_length) {
          buffer.erase(0, body_start);
          continue;
        }
        if (buffer.size() < body_start + content_length) {
          break;
        }
        const std::string body = buffer.substr(body_start, content_length);
        buffer.erase(0, body_start + content_length);

        Json parsed = Json::parse(body, nullptr, false);
        if (!parsed.is_discarded()) {
          DispatchIncomingMessage(parsed);
        }
      }
    }
    const bool unexpected = !shutdown_requested.load(std::memory_order_acquire) &&
                            !closed.exchange(true, std::memory_order_acq_rel);
    {
      std::lock_guard lock(write_mutex);
      writer_stop = true;
    }
    write_cv.notify_all();
    FailAllPending(unexpected ? "Language server exited unexpectedly" : "Language server connection closed");
    if (unexpected) {
      std::function<void(std::string)> cb;
      {
        std::lock_guard lock(cap_mutex);
        cb = std::exchange(on_unexpected_exit, {});
      }
      if (cb) {
        if (task_scope) {
          task_scope->Post([cb = std::move(cb)] { cb("Language server exited unexpectedly"); });
        } else {
          cb("Language server exited unexpectedly");
        }
      }
    }
  }

  void RunStderrLoop(InputStream stream) {
    std::string partial;
    std::array<std::byte, 2048> chunk{};
    while (!closed.load(std::memory_order_acquire)) {
      auto read = stream.Read(chunk);
      if (!read.Succeeded() || read.Value() == 0) {
        break;
      }
      partial.append(reinterpret_cast<const char*>(chunk.data()), read.Value());
      std::size_t pos = 0;
      while (pos < partial.size()) {
        const std::size_t nl = partial.find('\n', pos);
        if (nl == std::string::npos) {
          partial.erase(0, pos);
          break;
        }
        std::string line = partial.substr(pos, nl - pos);
        if (!line.empty() && line.back() == '\r') {
          line.pop_back();
        }
        if (!line.empty()) {
          LogLine(line, false);
        }
        pos = nl + 1;
        if (pos >= partial.size()) {
          partial.clear();
        }
      }
    }
  }

  Task<RpcOutcome> SendRequestDetailedAsync(std::string method, Json params, std::int64_t timeout_override_ms = 0) {
    if (closed.load(std::memory_order_acquire)) {
      co_return RpcOutcome{.failed = true};
    }
    const std::int64_t id = next_id.fetch_add(1, std::memory_order_relaxed);
    auto req = std::make_shared<PendingRpc>();
    {
      std::lock_guard lock(pending_mutex);
      pending[id] = req;
    }
    Json msg{
        {"jsonrpc", "2.0"},
        {"id", id},
        {"method", std::move(method)},
        {"params", std::move(params)},
    };
    const std::int64_t timeout_ms = timeout_override_ms > 0 ? timeout_override_ms : request_timeout_ms;
    auto self = shared_from_this();
    auto outcome = co_await RunWorker([self, id, req, msg = std::move(msg), timeout_ms]() -> RpcOutcome {
      if (!self->WriteFrame(msg)) {
        std::lock_guard plock(self->pending_mutex);
        self->pending.erase(id);
        return RpcOutcome{.failed = true};
      }
      std::unique_lock lock(req->mutex);
      if (timeout_ms > 0) {
        req->cv.wait_for(lock, std::chrono::milliseconds(timeout_ms), [&] { return req->completed; });
      } else {
        req->cv.wait(lock, [&] { return req->completed; });
      }
      if (!req->completed || req->failed) {
        const int code = req->completed ? req->error_code : 0;
        lock.unlock();
        std::lock_guard plock(self->pending_mutex);
        self->pending.erase(id);
        return RpcOutcome{.error_code = code, .failed = true};
      }
      return RpcOutcome{.result = std::move(req->result), .error_code = 0, .failed = false};
    });
    co_return outcome;
  }

  Task<std::optional<Json>> SendRequestAsync(std::string method, Json params, std::int64_t timeout_override_ms = 0) {
    auto outcome = co_await SendRequestDetailedAsync(std::move(method), std::move(params), timeout_override_ms);
    if (outcome.failed) {
      co_return std::nullopt;
    }
    co_return std::move(outcome.result);
  }

  void StopSync(bool graceful) {
    shutdown_requested.store(true, std::memory_order_release);
    const bool first_close = !closed.exchange(true, std::memory_order_acq_rel);
    {
      std::lock_guard lock(cap_mutex);
      on_unexpected_exit = nullptr;
      on_decorations_refresh = nullptr;
    }
    if (first_close && graceful) {
      Json exit_msg{{"jsonrpc", "2.0"}, {"method", "exit"}, {"params", nullptr}};
      const std::string payload = exit_msg.dump();
      std::string frame = "Content-Length: " + std::to_string(payload.size()) + "\r\n\r\n" + payload;
      std::lock_guard lock(write_mutex);
      if (!writer_stop) {
        write_queue.push_back(std::move(frame));
      }
      writer_stop = true;
    } else {
      std::lock_guard lock(write_mutex);
      writer_stop = true;
      write_queue.clear();
    }
    write_cv.notify_all();
    if (writer_thread.joinable()) {
      if (writer_thread.get_id() == std::this_thread::get_id()) {
        writer_thread.detach();
      } else {
        writer_thread.join();
      }
    }
    FailAllPending("Language server stopped");
    if (proc) {
      if (graceful) {
        auto waited = proc->Wait(std::chrono::milliseconds{400});
        if (!waited.Succeeded()) {
          (void)proc->Terminate(true);
          (void)proc->Wait(std::chrono::milliseconds{400});
        }
      } else {
        (void)proc->Terminate(true);
        (void)proc->Wait(std::chrono::milliseconds{250});
      }
      if (proc->IsRunning()) {
        (void)proc->ForceKill(true);
        (void)proc->Wait(std::chrono::milliseconds{250});
      }
      proc.reset();
    }
    if (stdout_thread.joinable()) {
      if (stdout_thread.get_id() == std::this_thread::get_id()) {
        stdout_thread.detach();
      } else {
        stdout_thread.join();
      }
    }
    if (stderr_thread.joinable()) {
      if (stderr_thread.get_id() == std::this_thread::get_id()) {
        stderr_thread.detach();
      } else {
        stderr_thread.join();
      }
    }
  }
};

// Constructed in a flat non-coroutine helper to avoid deeply nested nlohmann::json
// initializer lists that trigger MSVC C1060 compiler heap exhaustion in debug builds.
Json BuildLspInitializeParams() {
  Json init_params = Json::object();
  init_params["processId"] = CurrentProcessId() > 0 ? Json(CurrentProcessId()) : Json(nullptr);
  init_params["clientInfo"] = Json{{"name", "HuxerUI::IDE"}, {"version", "0.1.0"}};

  Json general = Json::object();
  general["positionEncodings"] = Json::array({"utf-16"});

  Json window = Json::object();
  window["workDoneProgress"] = true;

  Json workspace = Json::object();
  workspace["workspaceFolders"] = true;
  workspace["workspaceEdit"] = Json{{"documentChanges", true}};
  workspace["semanticTokens"] = Json{{"refreshSupport", true}};
  workspace["inlayHint"] = Json{{"refreshSupport", true}};
  workspace["symbol"] = Json{{"dynamicRegistration", false}};

  Json text_document = Json::object();
  text_document["synchronization"] =
      Json{{"dynamicRegistration", false}, {"willSave", false}, {"didSave", true}};

  Json completion_item = Json::object();
  completion_item["snippetSupport"] = true;
  completion_item["insertReplaceSupport"] = true;
  completion_item["documentationFormat"] = Json::array({"markdown", "plaintext"});
  completion_item["labelDetailsSupport"] = true;
  completion_item["resolveSupport"] =
      Json{{"properties", Json::array({"documentation", "detail", "additionalTextEdits"})}};
  Json completion = Json::object();
  completion["contextSupport"] = true;
  completion["completionItem"] = std::move(completion_item);
  text_document["completion"] = std::move(completion);

  text_document["hover"] = Json{{"contentFormat", Json::array({"markdown", "plaintext"})}};

  Json sig_info = Json::object();
  sig_info["documentationFormat"] = Json::array({"markdown", "plaintext"});
  sig_info["parameterInformation"] = Json{{"labelOffsetSupport", true}};
  sig_info["activeParameterSupport"] = true;
  Json sig_help = Json::object();
  sig_help["contextSupport"] = true;
  sig_help["signatureInformation"] = std::move(sig_info);
  text_document["signatureHelp"] = std::move(sig_help);

  text_document["definition"] = Json{{"linkSupport", true}};
  text_document["implementation"] = Json{{"linkSupport", true}};
  text_document["typeDefinition"] = Json{{"linkSupport", true}};
  text_document["callHierarchy"] = Json{{"dynamicRegistration", false}};
  text_document["references"] = Json::object();
  text_document["documentHighlight"] = Json::object();
  text_document["rename"] = Json{{"prepareSupport", false}};
  text_document["documentSymbol"] = Json{{"hierarchicalDocumentSymbolSupport", true}};

  Json code_action_kind = Json::object();
  code_action_kind["valueSet"] = Json::array({
      "quickfix", "refactor", "refactor.extract", "refactor.inline",
      "refactor.rewrite", "source", "source.organizeImports",
  });
  Json code_action_literal = Json::object();
  code_action_literal["codeActionKind"] = std::move(code_action_kind);
  Json code_action = Json::object();
  code_action["codeActionLiteralSupport"] = std::move(code_action_literal);
  text_document["codeAction"] = std::move(code_action);

  text_document["formatting"] = Json::object();
  text_document["rangeFormatting"] = Json::object();

  Json publish_diag = Json::object();
  publish_diag["relatedInformation"] = true;
  publish_diag["tagSupport"] = Json{{"valueSet", Json::array({1, 2})}};
  text_document["publishDiagnostics"] = std::move(publish_diag);

  text_document["diagnostic"] = Json::object();
  text_document["inlayHint"] = Json::object();

  Json semantic_requests = Json::object();
  semantic_requests["range"] = true;
  semantic_requests["full"] = Json{{"delta", false}};
  Json semantic_tokens = Json::object();
  semantic_tokens["requests"] = std::move(semantic_requests);
  semantic_tokens["tokenTypes"] = Json::array({
      "namespace", "type", "class", "enum", "interface", "struct", "typeParameter",
      "parameter", "variable", "property", "enumMember", "event", "function", "method",
      "macro", "keyword", "modifier", "comment", "string", "number", "regexp", "operator",
      "decorator",
  });
  semantic_tokens["tokenModifiers"] = Json::array({
      "declaration", "definition", "readonly", "static", "deprecated", "abstract", "async",
      "modification", "documentation", "defaultLibrary",
  });
  semantic_tokens["formats"] = Json::array({"relative"});
  semantic_tokens["overlappingTokenSupport"] = false;
  semantic_tokens["multilineTokenSupport"] = false;
  text_document["semanticTokens"] = std::move(semantic_tokens);

  Json capabilities = Json::object();
  capabilities["general"] = std::move(general);
  capabilities["window"] = std::move(window);
  capabilities["workspace"] = std::move(workspace);
  capabilities["textDocument"] = std::move(text_document);
  init_params["capabilities"] = std::move(capabilities);
  return init_params;
}

#endif // !defined(__EMSCRIPTEN__)

} // namespace

struct LspLanguageAdapter::Impl final : std::enable_shared_from_this<Impl> {
  LspServerConfig config;
  mutable std::mutex mutex;
  std::optional<TaskScope> task_scope;
  std::function<void(detail::LanguageDecorationRefreshKind)> on_decorations_refresh;
  std::vector<std::string> advertised_triggers;
  std::vector<std::string> advertised_signature_triggers = {"(", ","};
#if !defined(__EMSCRIPTEN__)
  std::shared_ptr<LspSession> session;
#endif

  Impl(LspServerConfig cfg, std::optional<TaskScope> scope)
      : config(std::move(cfg)), task_scope(std::move(scope)) {
    advertised_triggers = config.trigger_characters;
  }

  std::string EffectiveExecutable() const {
    if (config.resolve_executable) {
      std::string custom = config.resolve_executable();
      if (!custom.empty()) {
        return custom;
      }
    }
    return config.executable;
  }

#if !defined(__EMSCRIPTEN__)
  std::shared_ptr<LspSession> CurrentSession() const {
    std::lock_guard lock(mutex);
    if (session && !session->closed.load(std::memory_order_acquire)) {
      return session;
    }
    return nullptr;
  }
#endif
};

LspLanguageAdapter::LspLanguageAdapter(LspServerConfig config, std::optional<TaskScope> task_scope)
    : impl_(std::make_shared<Impl>(std::move(config), std::move(task_scope))) {}

LspLanguageAdapter::~LspLanguageAdapter() {
#if !defined(__EMSCRIPTEN__)
  std::shared_ptr<LspSession> active;
  {
    std::lock_guard lock(impl_->mutex);
    active = std::move(impl_->session);
  }
  if (active) {
    active->StopSync(false);
  }
#endif
}

bool LspLanguageAdapter::IsAvailable() const {
  if (!IsSubprocessSupported()) {
    return false;
  }
  return FindExecutableOnPath(impl_->EffectiveExecutable()).has_value();
}

void detail::LanguageInternal::BindAdapterTaskScope(LspLanguageAdapter& adapter, TaskScope scope) {
  std::lock_guard lock(adapter.impl_->mutex);
  adapter.impl_->task_scope = scope;
#if !defined(__EMSCRIPTEN__)
  if (adapter.impl_->session) {
    adapter.impl_->session->task_scope = scope;
  }
#endif
}

std::vector<std::string> LspLanguageAdapter::TriggerCharacters() const {
  std::lock_guard lock(impl_->mutex);
  return impl_->advertised_triggers;
}

std::vector<std::string> LspLanguageAdapter::SignatureTriggerCharacters() const {
  std::lock_guard lock(impl_->mutex);
  return impl_->advertised_signature_triggers;
}

Task<void> LspLanguageAdapter::ShutdownAsync() {
#if !defined(__EMSCRIPTEN__)
  std::shared_ptr<LspSession> active;
  {
    std::lock_guard lock(impl_->mutex);
    active = std::move(impl_->session);
  }
  if (active) {
    (void)co_await active->SendRequestAsync("shutdown", nullptr, 1500);
    co_await RunWorker([active] { active->StopSync(true); });
  }
#endif
  co_return;
}

Task<sdk::Subscription<>> LspLanguageAdapter::SubscribeEventsAsync(sdk::LanguageWorkspaceEnv env,
    std::shared_ptr<sdk::DiagnosticSink> sink) {
#if defined(__EMSCRIPTEN__)
  (void)env;
  (void)sink;
  throw std::runtime_error("Local LSP subprocesses are unavailable on WebAssembly");
#else
  if (!huxerui::process::Process::IsSupported()) {
    throw std::runtime_error("Local LSP subprocesses are unavailable on this platform");
  }

  // Gracefully tear down any previous session before launching the new one.
  co_await ShutdownAsync();

  std::optional<sdk::LspLaunchSpec> dynamic_spec;
  if (impl_->config.resolve_launch_spec_async) {
    dynamic_spec = co_await impl_->config.resolve_launch_spec_async(env);
    if (!dynamic_spec) {
      throw std::runtime_error("Language server launch spec unavailable: " + impl_->config.display_name);
    }
  }

  const std::string raw_exe =
      (dynamic_spec && !dynamic_spec->executable.empty()) ? dynamic_spec->executable : impl_->EffectiveExecutable();
  const auto resolved_exe = FindExecutableOnPath(raw_exe);
  if (!resolved_exe) {
    throw std::runtime_error("Language server executable not found: " + raw_exe);
  }

  huxerui::process::ProcessOptions proc_opts;
  proc_opts.executable = *resolved_exe;
  if (dynamic_spec) {
    proc_opts.arguments = dynamic_spec->arguments;
    proc_opts.environment = dynamic_spec->environment;
  } else {
    proc_opts.arguments = impl_->config.resolve_arguments ? impl_->config.resolve_arguments(env)
                                                          : impl_->config.base_arguments;
  }
  if (!env.workspace_root_uri.empty()) {
    if (auto local_root = UriToLocalPath(env.workspace_root_uri)) {
      proc_opts.working_directory = *local_root;
    }
  }
  proc_opts.stdin_mode = huxerui::process::StdioMode::Pipe;
  proc_opts.stdout_mode = huxerui::process::StdioMode::Pipe;
  proc_opts.stderr_mode = huxerui::process::StdioMode::Pipe;
  proc_opts.create_process_group = true;
  proc_opts.kill_on_destroy = true;

  auto spawned = co_await huxerui::process::Process::SpawnAsync(std::move(proc_opts));
  if (!spawned.Succeeded()) {
    throw std::runtime_error("Failed to spawn " + *resolved_exe + ": " + spawned.Error().message);
  }

  auto session = std::make_shared<LspSession>();
  session->provider_id = impl_->config.provider_id;
  session->request_timeout_ms = (dynamic_spec && dynamic_spec->request_timeout_ms > 0)
                                    ? dynamic_spec->request_timeout_ms
                                    : impl_->config.request_timeout_ms;
  session->sink = std::move(sink);
  session->log_callback = impl_->config.log_callback;
  {
    std::lock_guard lock(impl_->mutex);
    session->task_scope = impl_->task_scope;
    session->on_decorations_refresh = impl_->on_decorations_refresh;
    session->trigger_characters = impl_->config.trigger_characters;
  }

  session->proc = std::move(spawned).Value();
  auto in_res = session->proc->TakeStdin();
  auto out_res = session->proc->TakeStdout();
  auto err_res = session->proc->TakeStderr();
  if (!in_res.Succeeded() || !out_res.Succeeded() || !err_res.Succeeded()) {
    session->StopSync(false);
    throw std::runtime_error("Failed to attach stdio pipes for " + *resolved_exe);
  }
  session->writer_thread = std::thread([session, s = std::move(in_res).Value()]() mutable {
    session->RunWriterLoop(std::move(s));
  });
  session->stdout_thread = std::thread([session, s = std::move(out_res).Value()]() mutable {
    session->RunStdoutLoop(std::move(s));
  });
  session->stderr_thread = std::thread([session, s = std::move(err_res).Value()]() mutable {
    session->RunStderrLoop(std::move(s));
  });

  // Build LSP 3.17 initialize params with explicit UTF-16 position encoding matching CodeEditor.
  Json init_params = BuildLspInitializeParams();
  if (!env.workspace_root_uri.empty()) {
    const std::string root_uri = NormalizeLspUri(env.workspace_root_uri);
    init_params["rootUri"] = root_uri;
    if (auto local_root = UriToLocalPath(root_uri)) {
      init_params["rootPath"] = *local_root;
    }
    const std::size_t slash = root_uri.find_last_of('/');
    const std::string ws_name = (slash != std::string::npos) ? root_uri.substr(slash + 1) : std::string("workspace");
    init_params["workspaceFolders"] = Json::array({Json{{"uri", root_uri}, {"name", ws_name}}});
  } else {
    init_params["rootUri"] = nullptr;
  }
  std::string init_options_raw;
  if (dynamic_spec && !dynamic_spec->initialization_options_json.empty()) {
    init_options_raw = dynamic_spec->initialization_options_json;
  } else if (impl_->config.resolve_initialization_options) {
    init_options_raw = impl_->config.resolve_initialization_options(env);
  }
  if (init_options_raw.empty()) {
    init_options_raw = impl_->config.initialization_options_json;
  }
  if (!init_options_raw.empty()) {
    Json opts = Json::parse(init_options_raw, nullptr, false);
    if (!opts.is_discarded()) {
      init_params["initializationOptions"] = std::move(opts);
    }
  }

  auto init_reply = co_await session->SendRequestAsync("initialize", std::move(init_params));
  if (!init_reply || !init_reply->is_object()) {
    co_await RunWorker([session] { session->StopSync(false); });
    throw std::runtime_error("Language server initialize failed: " + *resolved_exe);
  }

  if (init_reply->contains("capabilities") && (*init_reply)["capabilities"].is_object()) {
    const Json& caps = (*init_reply)["capabilities"];
    std::lock_guard lock(session->cap_mutex);
    if (caps.contains("textDocumentSync")) {
      const auto& tds = caps["textDocumentSync"];
      if (tds.is_number_integer()) {
        session->sync_kind = tds.get<int>();
      } else if (tds.is_object() && tds.contains("change") && tds["change"].is_number_integer()) {
        session->sync_kind = tds["change"].get<int>();
      }
    }
    session->supports_pull_diagnostics = caps.contains("diagnosticProvider") && !caps["diagnosticProvider"].is_null() &&
                                         (!caps["diagnosticProvider"].is_boolean() || caps["diagnosticProvider"].get<bool>());
    if (caps.contains("inlayHintProvider")) {
      const auto& ihp = caps["inlayHintProvider"];
      session->supports_inlay_hints = !(ihp.is_null() || (ihp.is_boolean() && !ihp.get<bool>()));
    }
    if (caps.contains("documentHighlightProvider")) {
      const auto& dhp = caps["documentHighlightProvider"];
      session->supports_document_highlights = !(dhp.is_null() || (dhp.is_boolean() && !dhp.get<bool>()));
    }
    if (caps.contains("documentFormattingProvider")) {
      const auto& dfp = caps["documentFormattingProvider"];
      session->supports_formatting = !(dfp.is_null() || (dfp.is_boolean() && !dfp.get<bool>()));
    }
    if (caps.contains("documentRangeFormattingProvider")) {
      const auto& drfp = caps["documentRangeFormattingProvider"];
      session->supports_range_formatting = !(drfp.is_null() || (drfp.is_boolean() && !drfp.get<bool>()));
    }
    if (caps.contains("workspaceSymbolProvider")) {
      const auto& wsp = caps["workspaceSymbolProvider"];
      session->supports_workspace_symbols = !(wsp.is_null() || (wsp.is_boolean() && !wsp.get<bool>()));
    }
    if (caps.contains("implementationProvider")) {
      const auto& imp = caps["implementationProvider"];
      session->supports_implementation = !(imp.is_null() || (imp.is_boolean() && !imp.get<bool>()));
    }
    if (caps.contains("typeDefinitionProvider")) {
      const auto& tdp = caps["typeDefinitionProvider"];
      session->supports_type_definition = !(tdp.is_null() || (tdp.is_boolean() && !tdp.get<bool>()));
    }
    if (caps.contains("callHierarchyProvider")) {
      const auto& chp = caps["callHierarchyProvider"];
      session->supports_call_hierarchy = !(chp.is_null() || (chp.is_boolean() && !chp.get<bool>()));
    }
    if (caps.contains("signatureHelpProvider") && !caps["signatureHelpProvider"].is_null()) {
      const auto& shp = caps["signatureHelpProvider"];
      session->supports_signature_help = !(shp.is_boolean() && !shp.get<bool>());
      if (shp.is_object()) {
        std::set<std::string, std::less<>> sig_trigs;
        if (shp.contains("triggerCharacters") && shp["triggerCharacters"].is_array()) {
          for (const auto& ch : shp["triggerCharacters"]) {
            if (ch.is_string() && !ch.get<std::string>().empty()) {
              sig_trigs.insert(ch.get<std::string>());
            }
          }
        }
        if (shp.contains("retriggerCharacters") && shp["retriggerCharacters"].is_array()) {
          for (const auto& ch : shp["retriggerCharacters"]) {
            if (ch.is_string() && !ch.get<std::string>().empty()) {
              sig_trigs.insert(ch.get<std::string>());
            }
          }
        }
        if (!sig_trigs.empty()) {
          session->signature_trigger_characters.assign(sig_trigs.begin(), sig_trigs.end());
        }
      }
    }
    if (caps.contains("semanticTokensProvider") && caps["semanticTokensProvider"].is_object()) {
      const auto& stp = caps["semanticTokensProvider"];
      if (stp.contains("legend") && stp["legend"].is_object()) {
        const auto& legend = stp["legend"];
        if (legend.contains("tokenTypes") && legend["tokenTypes"].is_array()) {
          session->semantic_legend_types.clear();
          for (const auto& t : legend["tokenTypes"]) {
            session->semantic_legend_types.push_back(
                t.is_string() ? MapSemanticTokenTypeName(t.get<std::string>()) : sdk::SemanticTokenKind::Variable
            );
          }
        }
        if (legend.contains("tokenModifiers") && legend["tokenModifiers"].is_array()) {
          session->semantic_legend_modifiers.clear();
          for (const auto& m : legend["tokenModifiers"]) {
            session->semantic_legend_modifiers.push_back(
                m.is_string() ? MapSemanticTokenModifierName(m.get<std::string>()) : sdk::SemanticTokenModifiers::kNone
            );
          }
        }
      }
      if (stp.contains("range")) {
        const auto& r = stp["range"];
        session->supports_semantic_tokens_range = !(r.is_null() || (r.is_boolean() && !r.get<bool>()));
      }
      if (stp.contains("full")) {
        const auto& f = stp["full"];
        session->supports_semantic_tokens_full = !(f.is_null() || (f.is_boolean() && !f.get<bool>()));
      }
    }
    if (caps.contains("completionProvider") && caps["completionProvider"].is_object()) {
      const auto& cp = caps["completionProvider"];
      session->supports_completion_resolve = cp.value("resolveProvider", false);
      if (cp.contains("triggerCharacters") && cp["triggerCharacters"].is_array()) {
        std::set<std::string, std::less<>> merged(session->trigger_characters.begin(), session->trigger_characters.end());
        for (const auto& ch : cp["triggerCharacters"]) {
          if (ch.is_string() && !ch.get<std::string>().empty()) {
            merged.insert(ch.get<std::string>());
          }
        }
        session->trigger_characters.assign(merged.begin(), merged.end());
      }
    }
  }

  session->SendNotification("initialized", Json::object());

  {
    std::lock_guard lock(impl_->mutex);
    impl_->session = session;
    std::lock_guard cap_lock(session->cap_mutex);
    impl_->advertised_triggers = session->trigger_characters;
    impl_->advertised_signature_triggers = session->signature_trigger_characters;
  }

  std::weak_ptr<Impl> weak_impl = impl_;
  std::weak_ptr<LspSession> weak_session = session;
#if !defined(HUXERUI_IDE_HAS_PLUGINKIT)
  auto [subscription, fail_notifier] = sdk::Subscription<>::CreateWithNotifier([weak_impl, weak_session] {
    auto s = weak_session.lock();
    if (!s) {
      return;
    }
    std::optional<TaskScope> scope;
    if (auto owner = weak_impl.lock()) {
      std::lock_guard lock(owner->mutex);
      scope = owner->task_scope;
      if (owner->session == s) {
        owner->session.reset();
      }
    }
    if (scope) {
      try {
        scope->Launch([s]() -> Task<void> { co_await RunWorker([s] { s->StopSync(true); }); });
      } catch (...) {
        s->StopSync(false);
      }
    } else {
      s->StopSync(false);
    }
  });
  {
    std::lock_guard lock(session->cap_mutex);
    session->on_unexpected_exit = [weak_impl, weak_session, fail = std::move(fail_notifier)](std::string reason) {
      if (auto owner = weak_impl.lock()) {
        std::lock_guard olock(owner->mutex);
        if (auto s = weak_session.lock(); s && owner->session == s) {
          owner->session.reset();
        }
      }
      fail(std::move(reason));
    };
  }
  co_return std::move(subscription);
#else
  (void)weak_impl;
  (void)weak_session;
  co_return sdk::Subscription<>{};
#endif
#endif
}

Task<sdk::DocumentSyncResult> LspLanguageAdapter::DidOpenAsync(std::string uri, std::string language_id,
    std::uint64_t version, std::string text) {
#if !defined(__EMSCRIPTEN__)
  auto session = impl_->CurrentSession();
  if (!session) {
    co_return sdk::DocumentSyncResult{};
  }
  const std::string norm_uri = NormalizeLspUri(uri);
  bool pull_diags = false;
  {
    std::lock_guard lock(session->cap_mutex);
    if (session->sync_kind == 1) {
      session->shadow_texts[norm_uri] = text;
    }
    ++session->doc_generations[norm_uri];
    session->semantic_full_cache.erase(norm_uri);
    pull_diags = session->supports_pull_diagnostics;
  }
  session->SendNotification(
      "textDocument/didOpen",
      Json{
          {"textDocument",
           Json{
               {"uri", norm_uri},
               {"languageId", std::move(language_id)},
               {"version", static_cast<std::int64_t>(version)},
               {"text", std::move(text)},
           }},
      }
  );
  co_return sdk::DocumentSyncResult{.diagnostics_revision = version, .has_diagnostics_update = pull_diags};
#else
  (void)uri;
  (void)language_id;
  (void)version;
  (void)text;
  co_return sdk::DocumentSyncResult{};
#endif
}

Task<sdk::DocumentSyncResult> LspLanguageAdapter::DidChangeAsync(std::string uri, std::uint64_t version,
    std::vector<sdk::DocumentChange> changes) {
#if !defined(__EMSCRIPTEN__)
  auto session = impl_->CurrentSession();
  if (!session || changes.empty()) {
    co_return sdk::DocumentSyncResult{};
  }
  const std::string norm_uri = NormalizeLspUri(uri);
  int sync_kind = 2;
  bool pull_diags = false;
  std::string full_text;
  {
    std::lock_guard lock(session->cap_mutex);
    sync_kind = session->sync_kind;
    pull_diags = session->supports_pull_diagnostics;
    ++session->doc_generations[norm_uri];
    session->semantic_full_cache.erase(norm_uri);
    if (sync_kind == 1) {
      auto& shadow = session->shadow_texts[norm_uri];
      ApplyChangesToShadowText(shadow, changes);
      full_text = shadow;
    }
  }
  if (sync_kind == 0) {
    co_return sdk::DocumentSyncResult{};
  }

  Json content_changes = Json::array();
  if (sync_kind == 1) {
    content_changes.push_back(Json{{"text", std::move(full_text)}});
  } else {
    for (const auto& ch : changes) {
      if (ch.range) {
        content_changes.push_back(Json{{"range", SerializeRange(*ch.range)}, {"text", ch.text}});
      } else {
        content_changes.push_back(Json{{"text", ch.text}});
      }
    }
  }
  session->SendNotification(
      "textDocument/didChange",
      Json{
          {"textDocument", Json{{"uri", norm_uri}, {"version", static_cast<std::int64_t>(version)}}},
          {"contentChanges", std::move(content_changes)},
      }
  );
  co_return sdk::DocumentSyncResult{.diagnostics_revision = version, .has_diagnostics_update = pull_diags};
#else
  (void)uri;
  (void)version;
  (void)changes;
  co_return sdk::DocumentSyncResult{};
#endif
}

Task<sdk::DocumentSyncResult> LspLanguageAdapter::DidSaveAsync(std::string uri, std::uint64_t version) {
#if !defined(__EMSCRIPTEN__)
  auto session = impl_->CurrentSession();
  if (!session) {
    co_return sdk::DocumentSyncResult{};
  }
  const std::string norm_uri = NormalizeLspUri(uri);
  bool pull_diags = false;
  {
    std::lock_guard lock(session->cap_mutex);
    pull_diags = session->supports_pull_diagnostics;
  }
  session->SendNotification("textDocument/didSave", Json{{"textDocument", Json{{"uri", norm_uri}}}});
  co_return sdk::DocumentSyncResult{.diagnostics_revision = version, .has_diagnostics_update = pull_diags};
#else
  (void)uri;
  (void)version;
  co_return sdk::DocumentSyncResult{};
#endif
}

Task<void> LspLanguageAdapter::DidCloseAsync(std::string uri) {
#if !defined(__EMSCRIPTEN__)
  auto session = impl_->CurrentSession();
  if (!session) {
    co_return;
  }
  const std::string norm_uri = NormalizeLspUri(uri);
  {
    std::lock_guard lock(session->cap_mutex);
    session->shadow_texts.erase(norm_uri);
    session->doc_generations.erase(norm_uri);
    session->semantic_full_cache.erase(norm_uri);
  }
  session->SendNotification("textDocument/didClose", Json{{"textDocument", Json{{"uri", norm_uri}}}});
#else
  (void)uri;
#endif
  co_return;
}

Task<sdk::DiagnosticsReport> LspLanguageAdapter::PullDiagnosticsAsync(sdk::DiagnosticsRequest request) {
  sdk::DiagnosticsReport report;
  report.uri = NormalizeLspUri(request.uri);
  report.document_version = request.document_version;
#if !defined(__EMSCRIPTEN__)
  auto session = impl_->CurrentSession();
  if (!session) {
    co_return report;
  }
  bool supported = false;
  {
    std::lock_guard lock(session->cap_mutex);
    supported = session->supports_pull_diagnostics;
  }
  if (!supported) {
    co_return report;
  }
  Json params{{"textDocument", Json{{"uri", report.uri}}}};
  if (request.previous_result_id) {
    params["previousResultId"] = *request.previous_result_id;
  }
  auto res = co_await session->SendRequestAsync("textDocument/diagnostic", std::move(params));
  if (!res || !res->is_object()) {
    co_return report;
  }
  if (res->contains("resultId") && (*res)["resultId"].is_string()) {
    report.result_id = (*res)["resultId"].get<std::string>();
  }
  if (res->value("kind", std::string{}) == "unchanged") {
    report.unchanged = true;
    co_return report;
  }
  if (res->contains("items") && (*res)["items"].is_array()) {
    for (const auto& d : (*res)["items"]) {
      report.items.push_back(ParseDiagnostic(d));
    }
  }
#endif
  co_return report;
}

Task<detail::DetailedCompletionResult> detail::LanguageInternal::TryAdapterCompleteDetailedAsync(
    LspLanguageAdapter& adapter, std::string uri, sdk::TextPosition position, int trigger_kind,
    std::optional<std::string> trigger_character) {
  detail::DetailedCompletionResult out;
  out.provider_id = adapter.impl_->config.provider_id;
#if !defined(__EMSCRIPTEN__)
  auto session = adapter.impl_->CurrentSession();
  if (!session) {
    co_return out;
  }
  {
    std::lock_guard lock(session->cap_mutex);
    out.supports_resolve = session->supports_completion_resolve;
  }
  Json params{
      {"textDocument", Json{{"uri", NormalizeLspUri(uri)}}},
      {"position", SerializePosition(position)},
  };
  const int clamped_kind = std::clamp(trigger_kind, 1, 3);
  if (clamped_kind == 2 && trigger_character && !trigger_character->empty()) {
    params["context"] = Json{{"triggerKind", 2}, {"triggerCharacter", *trigger_character}};
  } else {
    params["context"] = Json{{"triggerKind", clamped_kind}};
  }
  auto res = co_await session->SendRequestAsync("textDocument/completion", std::move(params));
  if (!res || res->is_null()) {
    co_return out;
  }
  const Json* items = nullptr;
  if (res->is_array()) {
    items = &(*res);
  } else if (res->is_object() && res->contains("items") && (*res)["items"].is_array()) {
    out.is_incomplete = res->value("isIncomplete", false);
    items = &((*res)["items"]);
  }
  if (!items) {
    co_return out;
  }
  out.items.reserve(items->size());
  for (const auto& it : *items) {
    if (!it.is_object() || !it.contains("label") || !it["label"].is_string()) {
      continue;
    }
    sdk::CompletionItem ci;
    ci.label = it["label"].get<std::string>();
    if (it.contains("detail") && it["detail"].is_string()) {
      ci.detail = it["detail"].get<std::string>();
    }
    if (it.contains("labelDetails") && it["labelDetails"].is_object()) {
      const auto& ld = it["labelDetails"];
      const std::string ld_detail = ld.value("detail", std::string{});
      const std::string ld_desc = ld.value("description", std::string{});
      if (ci.detail.empty()) {
        if (!ld_detail.empty() && !ld_desc.empty()) {
          ci.detail = ld_detail + " · " + ld_desc;
        } else if (!ld_detail.empty()) {
          ci.detail = ld_detail;
        } else {
          ci.detail = ld_desc;
        }
      } else if (!ld_desc.empty() && ci.detail.find(ld_desc) == std::string::npos) {
        ci.detail += " · " + ld_desc;
      }
    }
    if (it.contains("documentation")) {
      ci.documentation = ParseMarkupValue(it["documentation"]);
    }
    if (it.contains("insertText") && it["insertText"].is_string()) {
      ci.insert_text = it["insertText"].get<std::string>();
    }
    if (it.contains("insertTextFormat") && it["insertTextFormat"].is_number_integer()) {
      ci.is_snippet = (it["insertTextFormat"].get<int>() == 2);
    }
    if (it.contains("textEdit")) {
      ci.text_edit = ParseTextEdit(it["textEdit"]);
    }
    if (it.contains("additionalTextEdits") && it["additionalTextEdits"].is_array()) {
      for (const auto& extra : it["additionalTextEdits"]) {
        if (auto parsed = ParseTextEdit(extra)) {
          ci.additional_text_edits.push_back(std::move(*parsed));
        }
      }
    }
    if (it.contains("kind")) {
      ci.kind = ParseCompletionKind(it["kind"]);
    }
    if (it.contains("sortText") && it["sortText"].is_string()) {
      ci.sort_text = it["sortText"].get<std::string>();
    }
    if (it.contains("filterText") && it["filterText"].is_string()) {
      ci.filter_text = it["filterText"].get<std::string>();
    }
    detail::DetailedCompletionItem entry;
    if (out.supports_resolve && (ci.documentation.empty() || ci.additional_text_edits.empty())) {
      entry.resolve_payload_json = it.dump();
    }
    entry.item = std::move(ci);
    out.items.push_back(std::move(entry));
  }
#else
  (void)uri;
  (void)position;
  (void)trigger_kind;
  (void)trigger_character;
#endif
  co_return out;
}

Task<std::optional<detail::ResolvedCompletionDetails>> detail::LanguageInternal::ResolveAdapterCompletionItemAsync(
    LspLanguageAdapter& adapter, std::string raw_item_json) {
#if !defined(__EMSCRIPTEN__)
  auto session = adapter.impl_->CurrentSession();
  if (!session || raw_item_json.empty()) {
    co_return std::nullopt;
  }
  Json payload = Json::parse(raw_item_json, nullptr, false);
  if (payload.is_discarded() || !payload.is_object()) {
    co_return std::nullopt;
  }
  auto res = co_await session->SendRequestAsync("completionItem/resolve", std::move(payload));
  if (!res || !res->is_object()) {
    co_return std::nullopt;
  }
  detail::ResolvedCompletionDetails details;
  if (res->contains("detail") && (*res)["detail"].is_string()) {
    details.detail = (*res)["detail"].get<std::string>();
  }
  if (res->contains("documentation")) {
    details.documentation = ParseMarkupValue((*res)["documentation"]);
  }
  if (res->contains("additionalTextEdits") && (*res)["additionalTextEdits"].is_array()) {
    for (const auto& extra : (*res)["additionalTextEdits"]) {
      if (auto parsed = ParseTextEdit(extra)) {
        details.additional_text_edits.push_back(std::move(*parsed));
      }
    }
  }
  co_return details;
#else
  (void)adapter;
  (void)raw_item_json;
  co_return std::nullopt;
#endif
}

Task<std::vector<sdk::CompletionItem>> LspLanguageAdapter::CompleteAsync(std::string uri, sdk::TextPosition position,
    std::optional<std::string> trigger_character) {
  const int kind = (trigger_character && !trigger_character->empty()) ? 2 : 1;
  auto detailed = co_await detail::LanguageInternal::TryAdapterCompleteDetailedAsync(*this, std::move(uri), position,
      kind, std::move(trigger_character));
  std::vector<sdk::CompletionItem> out;
  out.reserve(detailed.items.size());
  for (auto& entry : detailed.items) {
    out.push_back(std::move(entry.item));
  }
  co_return out;
}

Task<std::optional<sdk::HoverInfo>> LspLanguageAdapter::HoverAsync(std::string uri, sdk::TextPosition position) {
#if !defined(__EMSCRIPTEN__)
  auto session = impl_->CurrentSession();
  if (!session) {
    co_return std::nullopt;
  }
  auto res = co_await session->SendRequestAsync(
      "textDocument/hover",
      Json{
          {"textDocument", Json{{"uri", NormalizeLspUri(uri)}}},
          {"position", SerializePosition(position)},
      }
  );
  if (!res || !res->is_object() || !res->contains("contents")) {
    co_return std::nullopt;
  }
  const std::string md = ParseMarkupValue((*res)["contents"]);
  if (md.empty()) {
    co_return std::nullopt;
  }
  sdk::HoverInfo info;
  info.markdown = md;
  if (res->contains("range") && (*res)["range"].is_object()) {
    info.range = ParseRange((*res)["range"]);
  }
  co_return info;
#else
  (void)uri;
  (void)position;
  co_return std::nullopt;
#endif
}

Task<std::vector<sdk::Location>> LspLanguageAdapter::DefinitionAsync(std::string uri, sdk::TextPosition position) {
#if !defined(__EMSCRIPTEN__)
  auto session = impl_->CurrentSession();
  if (!session) {
    co_return std::vector<sdk::Location>{};
  }
  auto res = co_await session->SendRequestAsync(
      "textDocument/definition",
      Json{
          {"textDocument", Json{{"uri", NormalizeLspUri(uri)}}},
          {"position", SerializePosition(position)},
      }
  );
  if (!res) {
    co_return std::vector<sdk::Location>{};
  }
  co_return ParseLocations(*res);
#else
  (void)uri;
  (void)position;
  co_return std::vector<sdk::Location>{};
#endif
}

Task<std::vector<sdk::Location>> LspLanguageAdapter::ImplementationAsync(std::string uri, sdk::TextPosition position) {
#if !defined(__EMSCRIPTEN__)
  auto session = impl_->CurrentSession();
  if (!session) {
    co_return std::vector<sdk::Location>{};
  }
  bool supported = false;
  {
    std::lock_guard lock(session->cap_mutex);
    supported = session->supports_implementation;
  }
  if (!supported) {
    co_return std::vector<sdk::Location>{};
  }
  auto res = co_await session->SendRequestAsync(
      "textDocument/implementation",
      Json{
          {"textDocument", Json{{"uri", NormalizeLspUri(uri)}}},
          {"position", SerializePosition(position)},
      }
  );
  if (!res) {
    co_return std::vector<sdk::Location>{};
  }
  co_return ParseLocations(*res);
#else
  (void)uri;
  (void)position;
  co_return std::vector<sdk::Location>{};
#endif
}

Task<std::vector<sdk::Location>> LspLanguageAdapter::TypeDefinitionAsync(std::string uri, sdk::TextPosition position) {
#if !defined(__EMSCRIPTEN__)
  auto session = impl_->CurrentSession();
  if (!session) {
    co_return std::vector<sdk::Location>{};
  }
  bool supported = false;
  {
    std::lock_guard lock(session->cap_mutex);
    supported = session->supports_type_definition;
  }
  if (!supported) {
    co_return std::vector<sdk::Location>{};
  }
  auto res = co_await session->SendRequestAsync(
      "textDocument/typeDefinition",
      Json{
          {"textDocument", Json{{"uri", NormalizeLspUri(uri)}}},
          {"position", SerializePosition(position)},
      }
  );
  if (!res) {
    co_return std::vector<sdk::Location>{};
  }
  co_return ParseLocations(*res);
#else
  (void)uri;
  (void)position;
  co_return std::vector<sdk::Location>{};
#endif
}

Task<std::optional<std::string>> LspLanguageAdapter::SwitchSourceHeaderAsync(std::string uri) {
#if !defined(__EMSCRIPTEN__)
  auto session = impl_->CurrentSession();
  if (!session) {
    co_return std::nullopt;
  }
  auto res = co_await session->SendRequestAsync(
      "textDocument/switchSourceHeader",
      Json{{"uri", NormalizeLspUri(uri)}}
  );
  if (!res || !res->is_string()) {
    co_return std::nullopt;
  }
  const std::string target = res->get<std::string>();
  if (target.empty()) {
    co_return std::nullopt;
  }
  co_return NormalizeLspUri(target);
#else
  (void)uri;
  co_return std::nullopt;
#endif
}

Task<std::vector<sdk::CallHierarchyItem>> LspLanguageAdapter::PrepareCallHierarchyAsync(std::string uri,
    sdk::TextPosition position) {
  std::vector<sdk::CallHierarchyItem> out;
#if !defined(__EMSCRIPTEN__)
  auto session = impl_->CurrentSession();
  if (!session) {
    co_return out;
  }
  bool supported = false;
  {
    std::lock_guard lock(session->cap_mutex);
    supported = session->supports_call_hierarchy;
  }
  if (!supported) {
    co_return out;
  }
  auto res = co_await session->SendRequestAsync(
      "textDocument/prepareCallHierarchy",
      Json{
          {"textDocument", Json{{"uri", NormalizeLspUri(uri)}}},
          {"position", SerializePosition(position)},
      }
  );
  if (!res || res->is_null()) {
    co_return out;
  }
  if (res->is_array()) {
    for (const auto& entry : *res) {
      if (auto parsed = ParseCallHierarchyItem(entry)) {
        out.push_back(std::move(*parsed));
      }
    }
  } else if (res->is_object()) {
    if (auto parsed = ParseCallHierarchyItem(*res)) {
      out.push_back(std::move(*parsed));
    }
  }
#else
  (void)uri;
  (void)position;
#endif
  co_return out;
}

Task<std::vector<sdk::CallHierarchyCall>> LspLanguageAdapter::IncomingCallsAsync(sdk::CallHierarchyItem item) {
#if !defined(__EMSCRIPTEN__)
  auto session = impl_->CurrentSession();
  if (!session) {
    co_return std::vector<sdk::CallHierarchyCall>{};
  }
  bool supported = false;
  {
    std::lock_guard lock(session->cap_mutex);
    supported = session->supports_call_hierarchy;
  }
  if (!supported) {
    co_return std::vector<sdk::CallHierarchyCall>{};
  }
  auto res = co_await session->SendRequestAsync(
      "callHierarchy/incomingCalls",
      Json{{"item", SerializeCallHierarchyItem(item)}}
  );
  if (!res) {
    co_return std::vector<sdk::CallHierarchyCall>{};
  }
  co_return ParseCallHierarchyCalls(*res, "from");
#else
  (void)item;
  co_return std::vector<sdk::CallHierarchyCall>{};
#endif
}

Task<std::vector<sdk::CallHierarchyCall>> LspLanguageAdapter::OutgoingCallsAsync(sdk::CallHierarchyItem item) {
#if !defined(__EMSCRIPTEN__)
  auto session = impl_->CurrentSession();
  if (!session) {
    co_return std::vector<sdk::CallHierarchyCall>{};
  }
  bool supported = false;
  {
    std::lock_guard lock(session->cap_mutex);
    supported = session->supports_call_hierarchy;
  }
  if (!supported) {
    co_return std::vector<sdk::CallHierarchyCall>{};
  }
  auto res = co_await session->SendRequestAsync(
      "callHierarchy/outgoingCalls",
      Json{{"item", SerializeCallHierarchyItem(item)}}
  );
  if (!res) {
    co_return std::vector<sdk::CallHierarchyCall>{};
  }
  co_return ParseCallHierarchyCalls(*res, "to");
#else
  (void)item;
  co_return std::vector<sdk::CallHierarchyCall>{};
#endif
}

Task<std::vector<sdk::Location>> LspLanguageAdapter::ReferencesAsync(std::string uri, sdk::TextPosition position,
    bool include_declaration) {
#if !defined(__EMSCRIPTEN__)
  auto session = impl_->CurrentSession();
  if (!session) {
    co_return std::vector<sdk::Location>{};
  }
  auto res = co_await session->SendRequestAsync(
      "textDocument/references",
      Json{
          {"textDocument", Json{{"uri", NormalizeLspUri(uri)}}},
          {"position", SerializePosition(position)},
          {"context", Json{{"includeDeclaration", include_declaration}}},
      }
  );
  if (!res) {
    co_return std::vector<sdk::Location>{};
  }
  co_return ParseLocations(*res);
#else
  (void)uri;
  (void)position;
  (void)include_declaration;
  co_return std::vector<sdk::Location>{};
#endif
}

Task<std::vector<sdk::FileTextEdits>> LspLanguageAdapter::RenameAsync(std::string uri, sdk::TextPosition position,
    std::string new_name) {
#if !defined(__EMSCRIPTEN__)
  auto session = impl_->CurrentSession();
  if (!session) {
    co_return std::vector<sdk::FileTextEdits>{};
  }
  auto res = co_await session->SendRequestAsync(
      "textDocument/rename",
      Json{
          {"textDocument", Json{{"uri", NormalizeLspUri(uri)}}},
          {"position", SerializePosition(position)},
          {"newName", std::move(new_name)},
      }
  );
  if (!res) {
    co_return std::vector<sdk::FileTextEdits>{};
  }
  co_return ParseWorkspaceEdit(*res);
#else
  (void)uri;
  (void)position;
  (void)new_name;
  co_return std::vector<sdk::FileTextEdits>{};
#endif
}

Task<std::vector<sdk::DocumentSymbolEntry>> LspLanguageAdapter::DocumentSymbolsAsync(std::string uri) {
  std::vector<sdk::DocumentSymbolEntry> out;
#if !defined(__EMSCRIPTEN__)
  auto session = impl_->CurrentSession();
  if (!session) {
    co_return out;
  }
  auto res = co_await session->SendRequestAsync("textDocument/documentSymbol",
      Json{{"textDocument", Json{{"uri", NormalizeLspUri(uri)}}}});
  if (res && res->is_array()) {
    FlattenDocumentSymbols(*res, -1, out);
  }
#else
  (void)uri;
#endif
  co_return out;
}

Task<std::vector<sdk::WorkspaceSymbolEntry>> detail::LanguageInternal::TryAdapterWorkspaceSymbolsAsync(
    LspLanguageAdapter& adapter, std::string query) {
  std::vector<sdk::WorkspaceSymbolEntry> out;
#if !defined(__EMSCRIPTEN__)
  auto session = adapter.impl_->CurrentSession();
  if (!session) {
    co_return out;
  }
  bool supported = false;
  {
    std::lock_guard lock(session->cap_mutex);
    supported = session->supports_workspace_symbols;
  }
  if (!supported) {
    co_return out;
  }
  auto res = co_await session->SendRequestAsync("workspace/symbol", Json{{"query", std::move(query)}});
  if (!res || !res->is_array()) {
    co_return out;
  }
  out.reserve(std::min<std::size_t>(res->size(), 200U));
  for (const auto& item : *res) {
    if (!item.is_object() || !item.contains("name") || !item["name"].is_string()) {
      continue;
    }
    if (!item.contains("location") || !item["location"].is_object()) {
      continue;
    }
    const auto& loc = item["location"];
    if (!loc.contains("uri") || !loc["uri"].is_string()) {
      continue;
    }
    sdk::WorkspaceSymbolEntry entry;
    entry.name = item["name"].get<std::string>();
    if (item.contains("containerName") && item["containerName"].is_string()) {
      entry.container_name = item["containerName"].get<std::string>();
    }
    if (item.contains("kind") && item["kind"].is_number_unsigned()) {
      entry.kind = item["kind"].get<std::uint32_t>();
    }
    entry.location.uri = NormalizeLspUri(loc["uri"].get<std::string>());
    if (loc.contains("range") && loc["range"].is_object()) {
      entry.location.range = ParseRange(loc["range"]);
    }
    out.push_back(std::move(entry));
    if (out.size() >= 200U) {
      break;
    }
  }
#else
  (void)adapter;
  (void)query;
#endif
  co_return out;
}

Task<std::vector<sdk::CodeAction>> LspLanguageAdapter::CodeActionsAsync(std::string uri, sdk::TextRange range,
    std::vector<sdk::Diagnostic> context_diagnostics) {
  std::vector<sdk::CodeAction> out;
#if !defined(__EMSCRIPTEN__)
  auto session = impl_->CurrentSession();
  if (!session) {
    co_return out;
  }
  Json diags_json = Json::array();
  for (const auto& d : context_diagnostics) {
    diags_json.push_back(SerializeDiagnostic(d));
  }
  auto res = co_await session->SendRequestAsync(
      "textDocument/codeAction",
      Json{
          {"textDocument", Json{{"uri", NormalizeLspUri(uri)}}},
          {"range", SerializeRange(range)},
          {"context", Json{{"diagnostics", std::move(diags_json)}}},
      }
  );
  if (!res || !res->is_array()) {
    co_return out;
  }
  for (const auto& item : *res) {
    if (!item.is_object() || !item.contains("title") || !item["title"].is_string()) {
      continue;
    }
    if (!item.contains("edit") || !item["edit"].is_object()) {
      continue;
    }
    auto edits = ParseWorkspaceEdit(item["edit"]);
    if (edits.empty()) {
      continue;
    }
    out.push_back(sdk::CodeAction{
        .title = item["title"].get<std::string>(),
        .kind = item.value("kind", std::string{}),
        .is_preferred = item.value("isPreferred", false),
        .edits = std::move(edits),
    });
  }
#else
  (void)uri;
  (void)range;
  (void)context_diagnostics;
#endif
  co_return out;
}

Task<std::optional<std::vector<sdk::InlayHint>>> detail::LanguageInternal::TryAdapterInlayHintsAsync(
    LspLanguageAdapter& adapter, std::string uri, sdk::TextRange range) {
  std::vector<sdk::InlayHint> out;
#if !defined(__EMSCRIPTEN__)
  auto session = adapter.impl_->CurrentSession();
  if (!session) {
    co_return std::nullopt;
  }
  const std::string norm_uri = NormalizeLspUri(uri);
  bool supported = true;
  std::uint64_t start_gen = 0;
  {
    std::lock_guard lock(session->cap_mutex);
    supported = session->supports_inlay_hints;
    start_gen = session->doc_generations[norm_uri];
  }
  if (!supported) {
    co_return out;
  }
  auto send_once = [&]() {
    return session->SendRequestDetailedAsync(
        "textDocument/inlayHint",
        Json{
            {"textDocument", Json{{"uri", norm_uri}}},
            {"range", SerializeRange(range)},
        }
    );
  };
  auto outcome = co_await send_once();
  if (outcome.failed && outcome.error_code == kLspErrorContentModified) {
    co_await RunWorker([] { std::this_thread::sleep_for(std::chrono::milliseconds{60}); });
    if (adapter.impl_->CurrentSession() != session) {
      co_return std::nullopt;
    }
    std::uint64_t cur_gen = 0;
    {
      std::lock_guard lock(session->cap_mutex);
      cur_gen = session->doc_generations[norm_uri];
    }
    if (cur_gen != start_gen) {
      co_return std::nullopt;
    }
    outcome = co_await send_once();
  }
  if (outcome.failed) {
    co_return std::nullopt;
  }
  if (!outcome.result || outcome.result->is_null()) {
    co_return out;
  }
  if (!outcome.result->is_array()) {
    co_return std::nullopt;
  }
  for (const auto& item : *outcome.result) {
    if (!item.is_object() || !item.contains("position") || !item.contains("label")) {
      continue;
    }
    const std::string label = ParseInlayHintLabel(item["label"]);
    if (label.empty()) {
      continue;
    }
    sdk::InlayHint hint;
    hint.position = ParsePosition(item["position"]);
    hint.label = label;
    if (item.contains("kind") && item["kind"].is_number_integer()) {
      hint.kind = static_cast<std::uint8_t>(std::clamp<int>(item["kind"].get<int>(), 1, 2));
    }
    hint.padding_left = item.value("paddingLeft", false);
    hint.padding_right = item.value("paddingRight", false);
    out.push_back(std::move(hint));
  }
#else
  (void)adapter;
  (void)uri;
  (void)range;
#endif
  co_return out;
}

Task<std::vector<sdk::InlayHint>> LspLanguageAdapter::InlayHintsAsync(std::string uri, sdk::TextRange range) {
  auto res = co_await detail::LanguageInternal::TryAdapterInlayHintsAsync(*this, std::move(uri), range);
  co_return res.value_or(std::vector<sdk::InlayHint>{});
}

Task<std::optional<std::vector<sdk::SemanticToken>>> detail::LanguageInternal::TryAdapterSemanticTokensAsync(
    LspLanguageAdapter& adapter, std::string uri, std::optional<sdk::TextRange> range) {
  std::vector<sdk::SemanticToken> out;
#if !defined(__EMSCRIPTEN__)
  auto session = adapter.impl_->CurrentSession();
  if (!session) {
    co_return std::nullopt;
  }
  const std::string norm_uri = NormalizeLspUri(uri);
  bool can_range = false;
  bool can_full = false;
  std::vector<sdk::SemanticTokenKind> legend_types;
  std::vector<std::uint32_t> legend_mods;
  std::uint64_t start_gen = 0;
  std::optional<std::vector<sdk::SemanticToken>> cached_full;
  {
    std::lock_guard lock(session->cap_mutex);
    can_range = session->supports_semantic_tokens_range;
    can_full = session->supports_semantic_tokens_full;
    legend_types = session->semantic_legend_types;
    legend_mods = session->semantic_legend_modifiers;
    start_gen = session->doc_generations[norm_uri];
    if (!can_range && can_full) {
      if (const auto it = session->semantic_full_cache.find(norm_uri); it != session->semantic_full_cache.end()) {
        cached_full = it->second;
      }
    }
  }

  auto slice_range = [&](const std::vector<sdk::SemanticToken>& all) {
    if (!range) {
      return all;
    }
    std::vector<sdk::SemanticToken> sliced;
    for (const auto& tok : all) {
      if (tok.line >= range->start.line && tok.line <= range->end.line) {
        sliced.push_back(tok);
      }
    }
    return sliced;
  };

  if (cached_full) {
    co_return slice_range(*cached_full);
  }
  const bool use_range = range.has_value() && can_range;
  if (!use_range && !can_full) {
    co_return out;
  }
  auto send_once = [&]() {
    if (use_range) {
      return session->SendRequestDetailedAsync(
          "textDocument/semanticTokens/range",
          Json{
              {"textDocument", Json{{"uri", norm_uri}}},
              {"range", SerializeRange(*range)},
          }
      );
    }
    return session->SendRequestDetailedAsync("textDocument/semanticTokens/full",
        Json{{"textDocument", Json{{"uri", norm_uri}}}});
  };
  auto outcome = co_await send_once();
  if (outcome.failed && outcome.error_code == kLspErrorContentModified) {
    co_await RunWorker([] { std::this_thread::sleep_for(std::chrono::milliseconds{60}); });
    if (adapter.impl_->CurrentSession() != session) {
      co_return std::nullopt;
    }
    std::uint64_t cur_gen = 0;
    {
      std::lock_guard lock(session->cap_mutex);
      cur_gen = session->doc_generations[norm_uri];
    }
    if (cur_gen != start_gen) {
      co_return std::nullopt;
    }
    outcome = co_await send_once();
  }
  if (outcome.failed) {
    co_return std::nullopt;
  }
  if (!outcome.result || outcome.result->is_null()) {
    co_return out;
  }
  if (!outcome.result->is_object() || !outcome.result->contains("data")) {
    co_return std::nullopt;
  }
  auto decoded = DecodeSemanticTokensData((*outcome.result)["data"], legend_types, legend_mods);
  if (use_range) {
    co_return decoded;
  }
  {
    std::lock_guard lock(session->cap_mutex);
    if (session->doc_generations[norm_uri] == start_gen) {
      session->semantic_full_cache[norm_uri] = decoded;
    }
  }
  co_return slice_range(decoded);
#else
  (void)adapter;
  (void)uri;
  (void)range;
  co_return out;
#endif
}

Task<std::vector<sdk::SemanticToken>> LspLanguageAdapter::SemanticTokensAsync(std::string uri,
    std::optional<sdk::TextRange> range) {
  auto res = co_await detail::LanguageInternal::TryAdapterSemanticTokensAsync(*this, std::move(uri), range);
  co_return res.value_or(std::vector<sdk::SemanticToken>{});
}

void detail::LanguageInternal::SetAdapterDecorationsRefreshCallback(LspLanguageAdapter& adapter,
    std::function<void(detail::LanguageDecorationRefreshKind)> callback) {
  std::lock_guard lock(adapter.impl_->mutex);
  adapter.impl_->on_decorations_refresh = callback;
#if !defined(__EMSCRIPTEN__)
  if (adapter.impl_->session) {
    std::lock_guard cap_lock(adapter.impl_->session->cap_mutex);
    adapter.impl_->session->on_decorations_refresh = std::move(callback);
  }
#endif
}

Task<std::vector<sdk::DocumentHighlight>> LspLanguageAdapter::DocumentHighlightsAsync(std::string uri,
    sdk::TextPosition position) {
  std::vector<sdk::DocumentHighlight> out;
#if !defined(__EMSCRIPTEN__)
  auto session = impl_->CurrentSession();
  if (!session) {
    co_return out;
  }
  bool supported = false;
  {
    std::lock_guard lock(session->cap_mutex);
    supported = session->supports_document_highlights;
  }
  if (!supported) {
    co_return out;
  }
  auto res = co_await session->SendRequestAsync(
      "textDocument/documentHighlight",
      Json{
          {"textDocument", Json{{"uri", NormalizeLspUri(uri)}}},
          {"position", SerializePosition(position)},
      }
  );
  if (!res || !res->is_array()) {
    co_return out;
  }
  for (const auto& item : *res) {
    if (!item.is_object() || !item.contains("range")) {
      continue;
    }
    sdk::DocumentHighlightKind kind = sdk::DocumentHighlightKind::Text;
    if (item.contains("kind") && item["kind"].is_number_integer()) {
      const int k = item["kind"].get<int>();
      if (k == 2) {
        kind = sdk::DocumentHighlightKind::Read;
      } else if (k == 3) {
        kind = sdk::DocumentHighlightKind::Write;
      }
    }
    out.push_back(sdk::DocumentHighlight{
        .range = ParseRange(item["range"]),
        .kind = kind,
    });
  }
#else
  (void)uri;
  (void)position;
#endif
  co_return out;
}

Task<std::optional<sdk::SignatureHelp>> LspLanguageAdapter::SignatureHelpAsync(std::string uri,
    sdk::TextPosition position, std::optional<std::string> trigger_character) {
#if !defined(__EMSCRIPTEN__)
  auto session = impl_->CurrentSession();
  if (!session) {
    co_return std::nullopt;
  }
  bool supported = false;
  {
    std::lock_guard lock(session->cap_mutex);
    supported = session->supports_signature_help;
  }
  if (!supported) {
    co_return std::nullopt;
  }
  Json params{
      {"textDocument", Json{{"uri", NormalizeLspUri(uri)}}},
      {"position", SerializePosition(position)},
  };
  if (trigger_character && !trigger_character->empty()) {
    params["context"] = Json{
        {"triggerKind", 2},
        {"triggerCharacter", *trigger_character},
        {"isRetrigger", false},
    };
  }
  auto res = co_await session->SendRequestAsync("textDocument/signatureHelp", std::move(params));
  if (!res || res->is_null()) {
    co_return std::nullopt;
  }
  co_return ParseSignatureHelp(*res);
#else
  (void)uri;
  (void)position;
  (void)trigger_character;
  co_return std::nullopt;
#endif
}

Task<std::vector<sdk::TextEdit>> detail::LanguageInternal::TryAdapterFormatDocumentAsync(LspLanguageAdapter& adapter,
    std::string uri, std::optional<sdk::TextRange> range, sdk::FormattingOptions options, std::int64_t timeout_ms) {
  std::vector<sdk::TextEdit> out;
#if !defined(__EMSCRIPTEN__)
  auto session = adapter.impl_->CurrentSession();
  if (!session) {
    co_return out;
  }
  bool can_full = false;
  bool can_range = false;
  {
    std::lock_guard lock(session->cap_mutex);
    can_full = session->supports_formatting;
    can_range = session->supports_range_formatting;
  }
  const bool use_range = range.has_value() && can_range;
  if (!use_range && !can_full) {
    co_return out;
  }
  Json opts{
      {"tabSize", options.tab_size},
      {"insertSpaces", options.insert_spaces},
      {"trimTrailingWhitespace", options.trim_trailing_whitespace},
      {"insertFinalNewline", options.insert_final_newline},
  };
  Json params{
      {"textDocument", Json{{"uri", NormalizeLspUri(uri)}}},
      {"options", std::move(opts)},
  };
  std::string method = "textDocument/formatting";
  if (use_range) {
    method = "textDocument/rangeFormatting";
    params["range"] = SerializeRange(*range);
  }
  auto res = co_await session->SendRequestAsync(std::move(method), std::move(params), timeout_ms);
  if (!res || !res->is_array()) {
    co_return out;
  }
  for (const auto& item : *res) {
    if (auto edit = ParseTextEdit(item)) {
      out.push_back(std::move(*edit));
    }
  }
#else
  (void)adapter;
  (void)uri;
  (void)range;
  (void)options;
  (void)timeout_ms;
#endif
  co_return out;
}

Task<std::vector<sdk::TextEdit>> LspLanguageAdapter::FormatDocumentAsync(std::string uri,
    std::optional<sdk::TextRange> range, sdk::FormattingOptions options) {
  co_return co_await detail::LanguageInternal::TryAdapterFormatDocumentAsync(
      *this, std::move(uri), std::move(range), options, 0);
}

} // namespace huxerui::ide
