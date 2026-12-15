#include "lapis_query.h"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <map>
#include <set>

#include <fast_float/fast_float.h>
#include <re2/re2.h>

namespace rhydb_app::lapis {

namespace {

std::string lower(std::string_view text) {
   std::string result(text);
   std::ranges::transform(result, result.begin(), [](unsigned char c) { return std::tolower(c); });
   return result;
}

std::string upper(std::string_view text) {
   std::string result(text);
   std::ranges::transform(result, result.begin(), [](unsigned char c) { return std::toupper(c); });
   return result;
}

std::string join(const std::vector<std::string>& items, std::string_view separator) {
   std::string result;
   for (size_t i = 0; i < items.size(); ++i) {
      if (i > 0) {
         result += separator;
      }
      result += items[i];
   }
   return result;
}

/// Mirrors LAPIS' SaneQlAnd/SaneQlOr rendering: nested And/Or get parentheses, empty And is
/// `true`, empty Or is `false`.
struct Expr {
   enum class Kind { LEAF, AND, OR } kind = Kind::LEAF;
   std::string text;
   std::vector<Expr> children;

   static Expr leaf(std::string text) { return {Kind::LEAF, std::move(text), {}}; }
   static Expr junction(Kind kind, std::vector<Expr> children) {
      return {kind, "", std::move(children)};
   }

   [[nodiscard]] std::string render() const {
      if (kind == Kind::LEAF) {
         return text;
      }
      if (children.empty()) {
         return kind == Kind::AND ? "true" : "false";
      }
      std::vector<std::string> parts;
      for (const auto& child : children) {
         parts.push_back(child.kind == Kind::LEAF ? child.render() : "(" + child.render() + ")");
      }
      return join(parts, kind == Kind::AND ? " && " : " || ");
   }
};

const std::set<std::string> SPECIAL_KEYS = {
   "dataFormat",
   "minProportion",
   "fields",
   "nucleotideMutations",
   "aminoAcidMutations",
   "nucleotideInsertions",
   "aminoAcidInsertions",
   "orderBy",
   "limit",
   "offset",
   "downloadAsFile",
   "downloadFileBasename",
   "compression",
   "segments",
   "genes",
   "fastaHeaderTemplate",
   "printNodesNotInTree",
   "phyloTreeField",
};

enum class FilterKind { EQUALS, FROM, TO, REGEX, IS_NULL };

struct AllowedKey {
   const MetadataField* field;
   FilterKind kind;
};

std::map<std::string, AllowedKey> allowedFilterKeys(const LapisSchema& schema, std::string& names) {
   std::map<std::string, AllowedKey> keys;
   std::vector<std::string> display;
   auto add = [&](const MetadataField& field, const std::string& name, FilterKind kind) {
      keys.emplace(lower(name), AllowedKey{&field, kind});
      display.push_back(name);
   };
   for (const auto& field : schema.metadata) {
      add(field, field.name, FilterKind::EQUALS);
      if (
         field.type == FieldType::DATE || field.type == FieldType::INT ||
         field.type == FieldType::FLOAT
      ) {
         add(field, field.name + "From", FilterKind::FROM);
         add(field, field.name + "To", FilterKind::TO);
      }
      if (field.type == FieldType::STRING) {
         add(field, field.name + ".regex", FilterKind::REGEX);
      }
      add(field, field.name + ".isNull", FilterKind::IS_NULL);
   }
   names = join(display, ", ");
   return keys;
}

bool isValidDate(const std::string& value) {
   if (value.size() != 10 || value[4] != '-' || value[7] != '-') {
      return false;
   }
   for (const size_t i : {0, 1, 2, 3, 5, 6, 8, 9}) {
      if (!std::isdigit(static_cast<unsigned char>(value[i]))) {
         return false;
      }
   }
   const int month = std::stoi(value.substr(5, 2));
   const int day = std::stoi(value.substr(8, 2));
   return month >= 1 && month <= 12 && day >= 1 && day <= 31;
}

std::string dateLiteral(const std::string& value, const std::string& key) {
   if (!isValidDate(value)) {
      throw LapisBadRequest(key + " '" + value + "' is not a valid date");
   }
   return quoteString(value) + "::date";
}

int parseInt(const std::string& value, const std::string& what) {
   int result = 0;
   const auto [ptr, ec] = std::from_chars(value.data(), value.data() + value.size(), result);
   if (ec != std::errc{} || ptr != value.data() + value.size()) {
      throw LapisBadRequest(what + " '" + value + "' is not a valid integer");
   }
   return result;
}

double parseDouble(const std::string& value, const std::string& what) {
   double result = 0;
   // fast_float instead of std::from_chars: libc++ (macOS) lacks floating-point from_chars
   const auto [ptr, ec] = fast_float::from_chars(value.data(), value.data() + value.size(), result);
   if (ec != std::errc{} || ptr != value.data() + value.size()) {
      throw LapisBadRequest(what + " '" + value + "' is not a valid float");
   }
   return result;
}

std::string isNull(const std::string& column) {
   return "isNull(" + quoteIdentifier(column) + ")";
}

std::string equals(const std::string& column, const std::string& literal) {
   return quoteIdentifier(column) + " = " + literal;
}

/// LAPIS `range()`: between, >=, <= or isNotNull.
std::string range(
   const std::string& column,
   const std::optional<std::string>& from,
   const std::optional<std::string>& to
) {
   if (from && to) {
      return quoteIdentifier(column) + ".between(" + *from + ", " + *to + ")";
   }
   if (from) {
      return quoteIdentifier(column) + " >= " + *from;
   }
   if (to) {
      return quoteIdentifier(column) + " <= " + *to;
   }
   return "isNotNull(" + quoteIdentifier(column) + ")";
}

struct FilterGroup {
   const MetadataField* field;
   int group_kind;  // 0 equals/range (by type), 1 regex, 2 isNull
   std::vector<std::pair<FilterKind, const Param*>> entries;
};

std::optional<std::string> singleValue(const Param& param) {
   if (param.values.size() != 1) {
      throw LapisBadRequest(
         "Expected exactly one value for '" + param.key + "' but got " +
         std::to_string(param.values.size()) + " values."
      );
   }
   return param.values[0];
}

Expr renderGroup(const FilterGroup& group) {
   const MetadataField& field = *group.field;
   const auto& column = field.name;
   if (group.group_kind == 2) {
      const auto value = singleValue(*group.entries[0].second);
      const auto flag = value ? lower(*value) : "";
      if (flag != "true" && flag != "false") {
         throw LapisBadRequest(
            "'" + value.value_or("null") + "' is not a valid boolean value for '" +
            group.entries[0].second->key + "'"
         );
      }
      return Expr::leaf(
         flag == "true" ? isNull(column) : "isNotNull(" + quoteIdentifier(column) + ")"
      );
   }
   if (group.group_kind == 1) {
      std::vector<Expr> terms;
      for (const auto& value : group.entries[0].second->values) {
         if (!value) {
            throw LapisBadRequest(
               "String search value for '" + group.entries[0].second->key + "' must not be null"
            );
         }
         terms.push_back(
            Expr::leaf(quoteIdentifier(column) + ".like(" + quoteString(*value) + ")")
         );
      }
      return Expr::junction(Expr::Kind::OR, terms);
   }

   const bool has_exact = std::ranges::any_of(group.entries, [](const auto& entry) {
      return entry.first == FilterKind::EQUALS;
   });
   const bool has_range = std::ranges::any_of(group.entries, [](const auto& entry) {
      return entry.first != FilterKind::EQUALS;
   });
   if (has_exact && has_range) {
      throw LapisBadRequest(
         "Cannot filter by exact field '" + column + "' and by a range of the same field."
      );
   }

   if (has_range) {
      if (field.type == FieldType::STRING || field.type == FieldType::BOOLEAN) {
         throw LapisBadRequest("Range filters are not supported for '" + column + "'");
      }
      std::optional<std::string> from;
      std::optional<std::string> to;
      for (const auto& [kind, param] : group.entries) {
         const auto value = singleValue(*param);
         if (!value) {
            continue;
         }
         std::string literal;
         switch (field.type) {
            case FieldType::DATE:
               literal = dateLiteral(*value, param->key);
               break;
            case FieldType::INT:
               literal = std::to_string(parseInt(*value, param->key));
               break;
            default:
               literal = renderFloat(parseDouble(*value, param->key));
         }
         (kind == FilterKind::FROM ? from : to) = literal;
      }
      return Expr::leaf(range(column, from, to));
   }

   // exact match on one or more values: Or over the values, null -> isNull
   const Param& param = *group.entries[0].second;
   std::vector<Expr> terms;
   for (const auto& value : param.values) {
      if (!value) {
         terms.push_back(Expr::leaf(isNull(column)));
         continue;
      }
      std::string term;
      switch (field.type) {
         case FieldType::STRING:
            if (field.is_lineage) {
               std::string lineage = *value;
               bool sublineages = false;
               if (lineage.ends_with(".*")) {
                  lineage.resize(lineage.size() - 2);
                  sublineages = true;
               } else if (lineage.ends_with('*')) {
                  lineage.pop_back();
                  sublineages = true;
               } else if (lineage.ends_with('.')) {
                  throw LapisBadRequest(
                     "Invalid pango lineage: " + lineage +
                     " must not end with a dot. Did you mean '" + lineage + "*'?"
                  );
               }
               // Not `column.lineage(...)`: that only finds the lineage tables of `data`, so
               // name the lineage tables of this table explicitly.
               const auto& lineages = field.lineage_table.empty() ? column : field.lineage_table;
               const auto tables =
                  quoteIdentifier(lineages) + ", " + quoteIdentifier(lineages + "_aliases");
               if (sublineages) {
                  term = quoteIdentifier(column) + ".in(cladeOf(lineageEdges(" + tables + "), " +
                         quoteString(lineage) + "))";
               } else {
                  term = quoteIdentifier(column) + ".lineageFromTables(" + quoteString(lineage) +
                         ", " + tables + ", includeSublineages:=false)";
               }
            } else {
               term = equals(column, quoteString(*value));
            }
            break;
         case FieldType::DATE: {
            const auto literal = dateLiteral(*value, param.key);
            term = range(column, literal, literal);
            break;
         }
         case FieldType::INT:
            term = equals(column, std::to_string(parseInt(*value, column)));
            break;
         case FieldType::FLOAT:
            term = equals(column, renderFloat(parseDouble(*value, column)));
            break;
         case FieldType::BOOLEAN: {
            const auto flag = lower(*value);
            if (flag != "true" && flag != "false") {
               throw LapisBadRequest("'" + *value + "' is not a valid boolean.");
            }
            term = equals(column, flag);
            break;
         }
      }
      terms.push_back(Expr::leaf(term));
   }
   return Expr::junction(Expr::Kind::OR, terms);
}

std::string resolveName(
   const std::vector<std::string>& names,
   const std::string& requested,
   const std::string& what
) {
   for (const auto& name : names) {
      if (lower(name) == lower(requested)) {
         return name;
      }
   }
   throw LapisBadRequest("Unknown " + what + ": " + requested);
}

/// Whole-string match with RE2 (linear time). Group i+1 of the pattern is result[i]; groups that
/// did not participate are nullopt.
std::optional<std::vector<std::optional<std::string>>> fullMatch(
   const RE2& pattern,
   std::string_view text
) {
   const int groups = pattern.NumberOfCapturingGroups();
   std::vector<absl::string_view> pieces(groups + 1);
   if (!pattern.Match(text, 0, text.size(), RE2::ANCHOR_BOTH, pieces.data(), groups + 1)) {
      return std::nullopt;
   }
   std::vector<std::optional<std::string>> result;
   for (int i = 1; i <= groups; ++i) {
      if (pieces[i].data() == nullptr) {
         result.emplace_back(std::nullopt);
      } else {
         result.emplace_back(std::string(pieces[i]));
      }
   }
   return result;
}

/// smatch-like view of fullMatch() groups: match[i] is group i (1-based).
struct Groups {
   struct Group {
      const std::optional<std::string>& value;
      bool matched;
      std::string str() const { return value.value_or(""); }
   };
   const std::vector<std::optional<std::string>>& groups;
   Group operator[](size_t i) const { return {groups.at(i - 1), groups.at(i - 1).has_value()}; }
};

/// `MAYBE(x)` -> (x, true)
std::pair<std::string, bool> unwrapMaybe(const std::string& token) {
   if (token.size() >= 7 && lower(token.substr(0, 6)) == "maybe(" && token.back() == ')') {
      return {token.substr(6, token.size() - 7), true};
   }
   return {token, false};
}

std::string wrapMaybe(const std::string& expression, bool maybe) {
   return maybe ? "maybe(" + expression + ")" : expression;
}

std::string nucleotideMutation(const std::string& raw, const LapisSchema& schema) {
   static const RE2 REGEX{R"((([a-zA-Z0-9_-]+):)?[a-zA-Z]?(\d+)([a-zA-Z.-])?)"};
   const auto [token, maybe] = unwrapMaybe(raw);
   const auto groups = fullMatch(REGEX, token);
   if (!groups) {
      throw LapisBadRequest("Invalid nucleotide mutation: " + raw);
   }
   const Groups match{*groups};
   std::string segment;
   if (match[2].matched) {
      segment = resolveName(schema.nucleotide_sequences, match[2].str(), "nucleotide sequence");
   } else if (schema.isSingleSegmented()) {
      segment = schema.nucleotide_sequences.at(0);
   } else {
      throw LapisBadRequest(
         "The reference genome is multi-segmented, but no segment was specified in the nucleotide "
         "mutation '" +
         raw + "'. Please specify one, e.g. 'segmentName:A123T'."
      );
   }
   const auto position = match[3].str();
   std::string expression;
   if (match[4].matched) {
      expression = "nucleotideEquals(position:=" + position +
                   ", symbol:=" + quoteString(upper(match[4].str())) +
                   ", sequenceName:=" + quoteString(segment) + ")";
   } else {
      expression =
         "hasMutation(position:=" + position + ", sequenceName:=" + quoteString(segment) + ")";
   }
   return wrapMaybe(expression, maybe);
}

std::string aminoAcidMutation(const std::string& raw, const LapisSchema& schema) {
   static const RE2 REGEX{R"(([a-zA-Z0-9_-]+):[a-zA-Z*]?(\d+)([a-zA-Z*.-])?)"};
   const auto [token, maybe] = unwrapMaybe(raw);
   const auto groups = fullMatch(REGEX, token);
   if (!groups) {
      throw LapisBadRequest("Invalid amino acid mutation: " + raw);
   }
   const Groups match{*groups};
   const auto gene = resolveName(schema.genes, match[1].str(), "gene");
   const auto position = match[2].str();
   std::string expression;
   if (match[3].matched) {
      expression = "aminoAcidEquals(position:=" + position +
                   ", symbol:=" + quoteString(upper(match[3].str())) +
                   ", sequenceName:=" + quoteString(gene) + ")";
   } else {
      expression =
         "hasAAMutation(position:=" + position + ", sequenceName:=" + quoteString(gene) + ")";
   }
   return wrapMaybe(expression, maybe);
}

std::string replaceAll(std::string text, std::string_view from, std::string_view to) {
   for (size_t pos = 0; (pos = text.find(from, pos)) != std::string::npos; pos += to.size()) {
      text.replace(pos, from.size(), to);
   }
   return text;
}

std::string nucleotideInsertion(const std::string& raw, const LapisSchema& schema) {
   static const RE2 REGEX{R"((?i)ins_(([a-zA-Z0-9_-]+):)?(\d+):(([a-zA-Z?]|(\.\*))+))"};
   const auto groups = fullMatch(REGEX, raw);
   if (!groups) {
      throw LapisBadRequest("Invalid nucleotide insertion: " + raw);
   }
   const Groups match{*groups};
   std::string segment;
   if (match[2].matched) {
      segment = resolveName(schema.nucleotide_sequences, match[2].str(), "nucleotide sequence");
   } else if (schema.isSingleSegmented()) {
      segment = schema.nucleotide_sequences.at(0);
   } else {
      throw LapisBadRequest(
         "The reference genome is multi-segmented, but no segment was specified in the nucleotide "
         "insertion '" +
         raw + "'. Please specify one, e.g. 'ins_segmentName:123:ABC'."
      );
   }
   const auto value = upper(replaceAll(match[4].str(), "?", ".*"));
   return "insertionContains(position:=" + match[3].str() + ", value:=" + quoteString(value) +
          ", sequenceName:=" + quoteString(segment) + ")";
}

std::string aminoAcidInsertion(const std::string& raw, const LapisSchema& schema) {
   static const RE2 REGEX{R"((?i)ins_([a-zA-Z0-9_-]+):(\d+):(([a-zA-Z?]|(\*))+))"};
   const auto groups = fullMatch(REGEX, raw);
   if (!groups) {
      throw LapisBadRequest("Invalid amino acid insertion: " + raw);
   }
   const Groups match{*groups};
   const auto gene = resolveName(schema.genes, match[1].str(), "gene");
   const auto value = upper(replaceAll(replaceAll(match[3].str(), "*", "\\*"), "?", ".*"));
   return "aminoAcidInsertionContains(position:=" + match[2].str() +
          ", value:=" + quoteString(value) + ", sequenceName:=" + quoteString(gene) + ")";
}

/// GET binds list parameters from comma-separated values; JSON arrays arrive as several values.
std::vector<std::string> listValues(const Param& param) {
   std::vector<std::string> result;
   for (const auto& value : param.values) {
      if (!value) {
         continue;
      }
      size_t start = 0;
      while (start <= value->size()) {
         const size_t end = std::min(value->find(',', start), value->size());
         auto item = value->substr(start, end - start);
         if (!item.empty()) {
            result.push_back(item);
         }
         start = end + 1;
      }
   }
   return result;
}

/// Recursive-descent parser for LAPIS' advancedQuery (AdvancedQuery.g4): `!`/`not`, `&`/`and`,
/// `|`/`or` (in that precedence), parentheses, `maybe(...)`, `[n-of: ...]`, metadata leaves
/// (`f=v`, `f.regex='r'`, `f>=v`, `f<=v`, `isNull(f)`) and mutation/insertion leaves. Metadata
/// leaves reuse the filter-key mapping of the plain request parameters.
class AdvancedQueryParser {
   std::string_view text;
   size_t pos = 0;
   const LapisSchema& schema;
   const std::map<std::string, AllowedKey>& allowed;
   int maybe_depth = 0;
   int depth = 0;
   static constexpr int MAX_DEPTH =
      100;  // inside MAYBE only mutation expressions are allowed (variantExpr)

   [[noreturn]] void fail(const std::string& message) const {
      throw LapisBadRequest(
         "Failed to parse advanced query (line 1:" + std::to_string(pos) + "): " + message
      );
   }

   void skipWhitespace() {
      while (pos < text.size() && std::isspace(static_cast<unsigned char>(text[pos]))) {
         ++pos;
      }
   }

   /// Consumes a symbol, or a keyword followed by whitespace (`and `, `not `), case-insensitive.
   bool accept(std::string_view token, bool keyword = false) {
      skipWhitespace();
      if (lower(text.substr(pos, token.size())) != token) {
         return false;
      }
      const size_t end = pos + token.size();
      if (keyword && (end >= text.size() || !std::isspace(static_cast<unsigned char>(text[end])))) {
         return false;
      }
      pos = end;
      return true;
   }

   void expect(std::string_view token) {
      if (!accept(token)) {
         fail("expected '" + std::string(token) + "'");
      }
   }

   static bool isWordChar(char character) {
      return std::isalnum(static_cast<unsigned char>(character)) || character == '_' ||
             character == '-' || character == '.' || character == '*' || character == ':' ||
             character == '?' || static_cast<unsigned char>(character) >= 0x80;
   }

   std::string word() {
      skipWhitespace();
      const size_t start = pos;
      while (pos < text.size() && isWordChar(text[pos])) {
         ++pos;
      }
      if (start == pos) {
         fail("unexpected input");
      }
      return std::string(text.substr(start, pos - start));
   }

   std::string value() {
      skipWhitespace();
      if (pos >= text.size() || text[pos] != '\'') {
         return word();
      }
      std::string result;
      for (++pos; pos < text.size() && text[pos] != '\''; ++pos) {
         if (text[pos] == '\\' && pos + 1 < text.size()) {
            ++pos;
         }
         result += text[pos];
      }
      if (pos >= text.size()) {
         fail("unterminated string");
      }
      ++pos;
      return result;
   }

   Expr metadata(const std::string& key, const std::string& literal) {
      const auto iter = allowed.find(lower(key));
      if (iter == allowed.end()) {
         fail("'" + key + "' is not a valid metadata field");
      }
      const Param param{key, {literal}};
      const auto [field, kind] = iter->second;
      const int group_kind = kind == FilterKind::REGEX ? 1 : kind == FilterKind::IS_NULL ? 2 : 0;
      return renderGroup(FilterGroup{field, group_kind, {{kind, &param}}});
   }

   Expr sequenceLeaf(const std::string& token) {
      if (lower(token).starts_with("ins_")) {
         const auto rest = token.substr(4);
         const auto colon = rest.find(':');
         const bool named =
            colon != std::string::npos && rest.find(':', colon + 1) != std::string::npos;
         if (named && std::ranges::none_of(schema.nucleotide_sequences, [&](const auto& name) {
                return lower(name) == lower(rest.substr(0, colon));
             })) {
            return Expr::leaf(aminoAcidInsertion(token, schema));
         }
         return Expr::leaf(nucleotideInsertion(token, schema));
      }
      const auto colon = token.find(':');
      if (
         colon != std::string::npos &&
         std::ranges::none_of(schema.nucleotide_sequences, [&](const auto& name) {
            return lower(name) == lower(token.substr(0, colon));
         })
      ) {
         return Expr::leaf(aminoAcidMutation(token, schema));
      }
      return Expr::leaf(nucleotideMutation(token, schema));
   }

   Expr nOf() {
      const bool exactly = accept("exactly-");
      skipWhitespace();
      const size_t start = pos;
      while (pos < text.size() && std::isdigit(static_cast<unsigned char>(text[pos]))) {
         ++pos;
      }
      const auto count = std::string(text.substr(start, pos - start));
      if (count.empty()) {
         fail("expected a number in n-of");
      }
      expect("-of:");
      std::vector<std::string> children{parseOr().render()};
      while (accept(",")) {
         children.push_back(parseOr().render());
      }
      expect("]");
      return Expr::leaf(
         "nOf(" + count + ", {" + join(children, ", ") + "}" +
         (exactly ? ", matchExactly:=true" : "") + ")"
      );
   }

   Expr parseUnary() {
      if (++depth > MAX_DEPTH) {
         fail("expressions are nested more than " + std::to_string(MAX_DEPTH) + " levels deep");
      }
      struct Leave {
         int& depth;
         ~Leave() { --depth; }
      } leave{depth};
      if (accept("!") || accept("not", true)) {
         return Expr::leaf("!(" + parseUnary().render() + ")");
      }
      if (accept("(")) {
         auto inner = parseOr();
         expect(")");
         return inner;
      }
      if (accept("[")) {
         return nOf();
      }
      if (accept("maybe(")) {
         ++maybe_depth;
         auto inner = parseOr();
         --maybe_depth;
         expect(")");
         return Expr::leaf("maybe(" + inner.render() + ")");
      }
      if (accept("isnull(")) {
         if (maybe_depth > 0) {
            fail("metadata expressions are not allowed inside MAYBE");
         }
         const auto name = word();
         expect(")");
         return metadata(name + ".isNull", "true");
      }
      const auto name = word();
      if (maybe_depth > 0 && (accept(">=") || accept("<=") || accept("="))) {
         fail("metadata expressions are not allowed inside MAYBE");
      }
      if (accept(">=")) {
         return metadata(name + "From", value());
      }
      if (accept("<=")) {
         return metadata(name + "To", value());
      }
      if (accept("=")) {
         return metadata(name, value());
      }
      return sequenceLeaf(name);
   }

   Expr parseAnd() {
      std::vector<Expr> children{parseUnary()};
      while (accept("&") || accept("and", true)) {
         children.push_back(parseUnary());
      }
      return children.size() == 1 ? children[0] : Expr::junction(Expr::Kind::AND, children);
   }

   Expr parseOr() {
      std::vector<Expr> children{parseAnd()};
      while (accept("|") || accept("or", true)) {
         children.push_back(parseAnd());
      }
      return children.size() == 1 ? children[0] : Expr::junction(Expr::Kind::OR, children);
   }

  public:
   AdvancedQueryParser(
      std::string_view text,
      const LapisSchema& schema,
      const std::map<std::string, AllowedKey>& allowed
   )
       : text(text),
         schema(schema),
         allowed(allowed) {}

   Expr parse() {
      auto result = parseOr();
      skipWhitespace();
      if (pos != text.size()) {
         fail("unexpected input");
      }
      return result;
   }
};

std::string buildFilter(const Params& params, const LapisSchema& schema) {
   std::string valid_names;
   const auto allowed = allowedFilterKeys(schema, valid_names);
   std::vector<FilterGroup> groups;
   std::vector<Expr> sequence_terms;
   for (const auto& param : params) {
      if (param.key == "nucleotideMutations") {
         for (const auto& token : listValues(param)) {
            sequence_terms.push_back(Expr::leaf(nucleotideMutation(token, schema)));
         }
         continue;
      }
      if (param.key == "aminoAcidMutations") {
         for (const auto& token : listValues(param)) {
            sequence_terms.push_back(Expr::leaf(aminoAcidMutation(token, schema)));
         }
         continue;
      }
      if (param.key == "nucleotideInsertions") {
         for (const auto& token : listValues(param)) {
            sequence_terms.push_back(Expr::leaf(nucleotideInsertion(token, schema)));
         }
         continue;
      }
      if (param.key == "aminoAcidInsertions") {
         for (const auto& token : listValues(param)) {
            sequence_terms.push_back(Expr::leaf(aminoAcidInsertion(token, schema)));
         }
         continue;
      }
      if (SPECIAL_KEYS.contains(param.key)) {
         continue;
      }
      if (param.key == "advancedQuery") {
         const auto query = singleValue(param);
         if (!query || query->find_first_not_of(" \t\r\n") == std::string::npos) {
            throw LapisBadRequest("advancedQuery must not be empty");
         }
         sequence_terms.push_back(AdvancedQueryParser(*query, schema, allowed).parse());
         continue;
      }
      if (param.key == "variantQuery") {
         throw LapisBadRequest("'" + param.key + "' is not supported by this server yet");
      }
      const auto iter = allowed.find(lower(param.key));
      if (iter == allowed.end()) {
         throw LapisBadRequest(
            "'" + param.key + "' is not a valid sequence filter key. Valid keys are: " + valid_names
         );
      }
      const auto [field, kind] = iter->second;
      const int group_kind = kind == FilterKind::REGEX ? 1 : kind == FilterKind::IS_NULL ? 2 : 0;
      auto group = std::ranges::find_if(groups, [&](const FilterGroup& existing) {
         return existing.field == field && existing.group_kind == group_kind;
      });
      if (group == groups.end()) {
         groups.push_back(FilterGroup{field, group_kind, {}});
         group = groups.end() - 1;
      }
      group->entries.emplace_back(kind, &param);
   }
   if (groups.empty() && sequence_terms.empty()) {
      return "true";
   }
   std::vector<Expr> terms;
   for (const auto& group : groups) {
      terms.push_back(renderGroup(group));
   }
   std::ranges::move(sequence_terms, std::back_inserter(terms));
   return Expr::junction(Expr::Kind::AND, terms).render();
}

std::optional<int> optionalInt(const Param& param) {
   const auto value = singleValue(param);
   if (!value) {
      return std::nullopt;
   }
   return parseInt(*value, param.key);
}

std::vector<OrderBy> parseOrderBy(const Param& param) {
   std::vector<OrderBy> result;
   for (const auto& item : listValues(param)) {
      // JSON objects {"field": "x", "type": "descending"} arrive pre-encoded as "x:descending"
      const auto colon = item.rfind(':');
      if (colon != std::string::npos && item.substr(colon + 1) == "descending") {
         result.push_back({item.substr(0, colon), true});
      } else if (colon != std::string::npos && item.substr(colon + 1) == "ascending") {
         result.push_back({item.substr(0, colon), false});
      } else if (item.starts_with("random")) {
         throw LapisBadRequest("orderBy random is not supported by this server yet");
      } else {
         result.push_back({item, false});
      }
   }
   return result;
}

const std::vector<std::string> MUTATION_FIELDS = {
   "mutation",
   "count",
   "coverage",
   "proportion",
   "sequenceName",
   "mutationFrom",
   "mutationTo",
   "position"
};

std::string orderStep(const std::vector<OrderBy>& order_by) {
   if (order_by.empty()) {
      return "";
   }
   std::vector<std::string> parts;
   for (const auto& item : order_by) {
      parts.push_back(quoteIdentifier(item.field) + (item.descending ? ".desc()" : ""));
   }
   return ".order(by:={" + join(parts, ", ") + "})";
}

std::string identifierList(const std::vector<std::string>& names) {
   std::vector<std::string> quoted;
   for (const auto& name : names) {
      quoted.push_back(quoteIdentifier(name));
   }
   return "{" + join(quoted, ", ") + "}";
}

/// Replace an order key that RhyDB cannot sort by (an assembled field) by its components.
std::vector<OrderBy> expandOrderBy(
   const std::vector<OrderBy>& order_by,
   const std::string& assembled,
   const std::vector<std::string>& components
) {
   std::vector<OrderBy> result;
   for (const auto& item : order_by) {
      if (item.field == assembled) {
         for (const auto& component : components) {
            result.push_back({component, item.descending});
         }
      } else {
         result.push_back(item);
      }
   }
   return result;
}

SequencesFormat sequencesFormat(const std::string& data_format, const std::string& accept) {
   const auto format = data_format.empty() ? lower(accept) : data_format;
   if (format.contains("ndjson")) {
      return SequencesFormat::NDJSON;
   }
   if (format.contains("json")) {
      return SequencesFormat::JSON;
   }
   return SequencesFormat::FASTA;
}

/// Segments/genes, FASTA header template and output format of the sequence endpoints
/// (LAPIS' sequence controllers and FastaHeaderTemplateParser).
void parseSequencesRequest(
   LapisRequest& request,
   const Params& params,
   const LapisSchema& schema,
   const RequestContext& context
) {
   const bool nucleotide = request.endpoint != Endpoint::ALIGNED_AMINO_ACID_SEQUENCES;
   const auto& known = nucleotide ? schema.nucleotide_sequences : schema.genes;
   const std::string what = nucleotide ? "nucleotide sequence" : "gene";
   const std::string pk = "{" + schema.primary_key + "}";
   std::string default_template;
   if (context.route_sequence) {
      if (nucleotide && schema.isSingleSegmented()) {
         throw LapisNotFound(
            "No static resource sample/" + endpointName(request.endpoint) + "/" +
            *context.route_sequence + "."
         );
      }
      request.sequence_names = {resolveName(known, *context.route_sequence, what)};
      default_template = pk;
   } else {
      const auto selection = std::ranges::find_if(params, [&](const Param& param) {
         return param.key == (nucleotide ? "segments" : "genes");
      });
      if (selection != params.end()) {
         for (const auto& name : listValues(*selection)) {
            request.sequence_names.push_back(resolveName(known, name, what));
         }
      } else {
         request.sequence_names = known;
      }
      default_template =
         nucleotide ? (schema.isSingleSegmented() ? pk : pk + "|{.segment}") : pk + "|{.gene}";
   }

   request.sequences_format = sequencesFormat(request.data_format, context.accept);
   const auto template_param = std::ranges::find_if(params, [](const Param& param) {
      return param.key == "fastaHeaderTemplate";
   });
   request.fasta_header_template = default_template;
   if (template_param != params.end()) {
      const auto value = singleValue(*template_param).value_or("");
      if (request.sequences_format != SequencesFormat::FASTA) {
         throw LapisBadRequest(
            "fastaHeaderTemplate is only applicable for FASTA format, but received: " + value
         );
      }
      request.fasta_header_template = value;
   }

   for (const auto& placeholder : fastaPlaceholders(request.fasta_header_template)) {
      const auto name = lower(placeholder.name);
      if (name == ".segment" || name == ".gene") {
         if ((name == ".segment") != nucleotide) {
            throw LapisBadRequest(
               "Invalid FASTA header template: '" + name + "' is only valid for " +
               (nucleotide ? "amino acid" : "nucleotide") + " sequences."
            );
         }
         continue;
      }
      const auto* field = schema.findField(name);
      if (field == nullptr) {
         throw LapisBadRequest(
            "Invalid FASTA header template: '" + name + "' is not a valid metadata field."
         );
      }
      if (std::ranges::find(request.header_fields, field->name) == request.header_fields.end()) {
         request.header_fields.push_back(field->name);
      }
   }

   // ordering by a sequence orders by its column
   for (auto& item : request.order_by) {
      for (const auto& name : known) {
         if (lower(item.field) == lower(name)) {
            item.field = sequenceColumn(request.endpoint, name);
         }
      }
   }
}

}  // namespace

const MetadataField* LapisSchema::findField(std::string_view name) const {
   const auto lowered = lower(name);
   for (const auto& field : metadata) {
      if (lower(field.name) == lowered) {
         return &field;
      }
   }
   return nullptr;
}

std::string endpointName(Endpoint endpoint) {
   switch (endpoint) {
      case Endpoint::AGGREGATED:
         return "aggregated";
      case Endpoint::DETAILS:
         return "details";
      case Endpoint::NUCLEOTIDE_MUTATIONS:
         return "nucleotideMutations";
      case Endpoint::AMINO_ACID_MUTATIONS:
         return "aminoAcidMutations";
      case Endpoint::NUCLEOTIDE_INSERTIONS:
         return "nucleotideInsertions";
      case Endpoint::AMINO_ACID_INSERTIONS:
         return "aminoAcidInsertions";
      case Endpoint::ALIGNED_NUCLEOTIDE_SEQUENCES:
         return "alignedNucleotideSequences";
      case Endpoint::UNALIGNED_NUCLEOTIDE_SEQUENCES:
         return "unalignedNucleotideSequences";
      case Endpoint::ALIGNED_AMINO_ACID_SEQUENCES:
         return "alignedAminoAcidSequences";
   }
   return "data";
}

std::string quoteIdentifier(std::string_view name) {
   return "\"" + replaceAll(std::string(name), "\"", "\"\"") + "\"";
}

std::string quoteString(std::string_view value) {
   return "'" + replaceAll(std::string(value), "'", "''") + "'";
}

std::string renderFloat(double value) {
   char buffer[64];
   const auto [ptr, ec] = std::to_chars(buffer, buffer + sizeof(buffer), value);
   std::string result(buffer, ptr);
   if (result.find_first_of(".eEn") == std::string::npos) {
      result += ".0";
   }
   return result;
}

bool isSequencesEndpoint(Endpoint endpoint) {
   return endpoint == Endpoint::ALIGNED_NUCLEOTIDE_SEQUENCES ||
          endpoint == Endpoint::UNALIGNED_NUCLEOTIDE_SEQUENCES ||
          endpoint == Endpoint::ALIGNED_AMINO_ACID_SEQUENCES;
}

std::string sequenceColumn(Endpoint endpoint, const std::string& sequence_name) {
   return endpoint == Endpoint::UNALIGNED_NUCLEOTIDE_SEQUENCES ? "unaligned_" + sequence_name
                                                               : sequence_name;
}

LapisRequest parseRequest(
   Endpoint endpoint,
   const Params& params,
   const LapisSchema& schema,
   const RequestContext& context
) {
   LapisRequest request{.endpoint = endpoint};
   request.filter = buildFilter(params, schema);
   const bool is_mutations =
      endpoint == Endpoint::NUCLEOTIDE_MUTATIONS || endpoint == Endpoint::AMINO_ACID_MUTATIONS;
   for (const auto& param : params) {
      if (param.key == "limit") {
         request.limit = optionalInt(param);
      } else if (param.key == "offset") {
         request.offset = optionalInt(param);
      } else if (param.key == "orderBy") {
         request.order_by = parseOrderBy(param);
      } else if (param.key == "dataFormat") {
         const auto value = singleValue(param);
         request.data_format = value ? lower(*value) : "";
      } else if (param.key == "compression") {
         const auto value = singleValue(param);
         request.compression = value ? lower(*value) : "";
         if (
            !request.compression.empty() && request.compression != "gzip" &&
            request.compression != "zstd"
         ) {
            throw LapisBadRequest("Unknown compression format: " + *value);
         }
      } else if (param.key == "downloadAsFile") {
         const auto value = singleValue(param);
         request.download_as_file = value && lower(*value) == "true";
      } else if (param.key == "downloadFileBasename") {
         request.download_file_basename = singleValue(param).value_or("");
      } else if (param.key == "minProportion" && is_mutations) {
         const auto value = singleValue(param);
         if (value) {
            request.min_proportion = parseDouble(*value, "minProportion");
         }
      } else if (param.key == "fields") {
         for (const auto& name : listValues(param)) {
            std::string canonical;
            if (is_mutations) {
               canonical = resolveName(MUTATION_FIELDS, name, "mutations field");
            } else if (endpoint == Endpoint::AGGREGATED || endpoint == Endpoint::DETAILS) {
               const auto* field = schema.findField(name);
               if (field == nullptr) {
                  throw LapisBadRequest("Unknown field: '" + name + "', known values are " + [&] {
                     std::vector<std::string> names;
                     for (const auto& field : schema.metadata) {
                        names.push_back(field.name);
                     }
                     return join(names, ", ");
                  }());
               }
               canonical = field->name;
            } else {
               continue;  // insertions take no fields
            }
            if (std::ranges::find(request.fields, canonical) == request.fields.end()) {
               request.fields.push_back(canonical);
            }
         }
      }
   }
   if (is_mutations && !request.min_proportion) {
      request.min_proportion = 0.05;
   }
   if (isSequencesEndpoint(endpoint)) {
      parseSequencesRequest(request, params, schema, context);
   }
   return request;
}

std::string toSaneQl(const LapisRequest& request, const LapisSchema& schema) {
   std::string query = quoteIdentifier(schema.table) + ".filter(" + request.filter + ")";
   auto order_by = request.order_by;
   switch (request.endpoint) {
      case Endpoint::AGGREGATED:
         query += ".group(by:=" + identifierList(request.fields) + ", aggs:={\"count\":=count()})";
         break;
      case Endpoint::DETAILS: {
         std::vector<std::string> fields = request.fields;
         if (fields.empty()) {
            for (const auto& field : schema.metadata) {
               fields.push_back(field.name);
            }
         }
         query += ".project(" + identifierList(fields) + ")";
         break;
      }
      case Endpoint::NUCLEOTIDE_MUTATIONS:
      case Endpoint::AMINO_ACID_MUTATIONS: {
         const bool order_by_mutation = std::ranges::any_of(order_by, [](const OrderBy& item) {
            return item.field == "mutation";
         });
         std::vector<std::string> rhydb_fields;
         if (!request.fields.empty()) {
            for (const auto& field : request.fields) {
               if (field != "mutation") {
                  rhydb_fields.push_back(field);
               }
            }
            if (
               order_by_mutation ||
               std::ranges::find(request.fields, "mutation") != request.fields.end()
            ) {
               for (const auto* component :
                    {"mutationFrom", "mutationTo", "position", "sequenceName"}) {
                  if (std::ranges::find(rhydb_fields, component) == rhydb_fields.end()) {
                     rhydb_fields.emplace_back(component);
                  }
               }
            }
         }
         query += request.endpoint == Endpoint::NUCLEOTIDE_MUTATIONS ? ".mutations("
                                                                     : ".aminoAcidMutations(";
         query += "minProportion:=" + renderFloat(*request.min_proportion);
         if (!rhydb_fields.empty()) {
            query += ", fields:=" + identifierList(rhydb_fields);
         }
         query += ")";
         order_by = expandOrderBy(
            order_by, "mutation", {"sequenceName", "mutationFrom", "position", "mutationTo"}
         );
         break;
      }
      case Endpoint::ALIGNED_NUCLEOTIDE_SEQUENCES:
      case Endpoint::UNALIGNED_NUCLEOTIDE_SEQUENCES:
      case Endpoint::ALIGNED_AMINO_ACID_SEQUENCES: {
         auto columns = request.header_fields;
         for (const auto& name : request.sequence_names) {
            columns.push_back(sequenceColumn(request.endpoint, name));
         }
         query += ".project(" + identifierList(columns) + ")";
         break;
      }
      case Endpoint::NUCLEOTIDE_INSERTIONS:
      case Endpoint::AMINO_ACID_INSERTIONS:
         query += request.endpoint == Endpoint::NUCLEOTIDE_INSERTIONS ? ".insertions()"
                                                                      : ".aminoAcidInsertions()";
         order_by =
            expandOrderBy(order_by, "insertion", {"sequenceName", "position", "insertedSymbols"});
         break;
   }
   query += orderStep(order_by);
   if (request.offset) {
      query += ".offset(" + std::to_string(*request.offset) + ")";
   }
   if (request.limit) {
      query += ".limit(" + std::to_string(*request.limit) + ")";
   }
   return query;
}

std::vector<Placeholder> fastaPlaceholders(std::string_view text) {
   std::vector<Placeholder> result;
   for (size_t open = text.find('{'); open != std::string_view::npos;
        open = text.find('{', open + 1)) {
      const size_t close = text.find('}', open + 1);
      if (close == std::string_view::npos) {
         break;
      }
      if (close > open + 1) {
         result.push_back(
            {open, close - open + 1, std::string(text.substr(open + 1, close - open - 1))}
         );
         open = close;
      }
   }
   return result;
}

}  // namespace rhydb_app::lapis
