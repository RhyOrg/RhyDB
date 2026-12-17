#include "rhydb/query_engine/rhyql/function_definitions.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <ranges>
#include <set>
#include <string>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include <fmt/format.h>
#include <fmt/ranges.h>

#include "rhydb/common/panic.h"
#include "rhydb/query_engine/catalog.h"
#include "rhydb/query_engine/illegal_query_exception.h"
#include "rhydb/query_engine/rhyql/parse_exception.h"
#include "rhydb/query_engine/rhyql/parser.h"
#include "rhydb/query_engine/rhyql/standard_library.h"

namespace rhydb::query_engine::rhyql {

namespace {

/// Whether `expression` refers to no column or table, i.e. contains no identifier.
// NOLINTNEXTLINE(misc-no-recursion)
bool isConstant(const ast::Expression& expression) {
   return std::visit(
      // NOLINTNEXTLINE(misc-no-recursion)
      [](const auto& node) -> bool {
         using Node = std::decay_t<decltype(node)>;
         if constexpr (std::is_same_v<Node, ast::Identifier>) {
            return false;
         } else if constexpr (std::is_same_v<Node, ast::BinaryExpr>) {
            return isConstant(*node.left) && isConstant(*node.right);
         } else if constexpr (std::is_same_v<Node, ast::LogicalExpr>) {
            return std::ranges::all_of(node.operands, [](const auto& operand) {
               return isConstant(*operand);
            });
         } else if constexpr (std::is_same_v<Node, ast::SetLiteral>) {
            return std::ranges::all_of(node.elements, [](const auto& element) {
               return isConstant(*element);
            });
         } else if constexpr (
            std::is_same_v<Node, ast::UnaryNotExpr> || std::is_same_v<Node, ast::TypeCast>
         ) {
            return isConstant(*node.operand);
         } else if constexpr (std::is_same_v<Node, ast::FunctionCall>) {
            return std::ranges::all_of(
                      node.positional_arguments,
                      [](const auto& argument) { return isConstant(*argument.value); }
                   ) &&
                   std::ranges::all_of(node.named_arguments, [](const auto& argument) {
                      return isConstant(*argument.value);
                   });
         } else if constexpr (std::is_same_v<Node, ast::RecordLiteral>) {
            return std::ranges::all_of(node.fields, [](const auto& field) {
               return isConstant(*field.value);
            });
         } else {
            return true;
         }
      },
      expression.value
   );
}

/// Whether `expression` can be a table: a table name or a call of a (pipeline) function.
bool isTableExpression(const ast::Expression& expression) {
   return std::holds_alternative<ast::Identifier>(expression.value) ||
          std::holds_alternative<ast::FunctionCall>(expression.value);
}

/// Throws if `argument` cannot be bound to `parameter` of `definition`.
void checkArgument(
   const std::string& definition,
   const Definition::Parameter& parameter,
   const ast::Expression& argument
) {
   switch (parameter.type) {
      case ParameterType::SCALAR:
         CHECK_RHYDB_QUERY(
            isConstant(argument),
            "{}(): the argument '{}' must be a constant, as it is a scalar, but {} at {} refers to "
            "a column or table; declare the parameter as '{} expression' to pass an expression",
            definition,
            parameter.name,
            argument.toString(),
            argument.location.toString(),
            parameter.name
         );
         return;
      case ParameterType::EXPRESSION:
         return;
      case ParameterType::TABLE:
         CHECK_RHYDB_QUERY(
            isTableExpression(argument),
            "{}(): the argument '{}' must be a table, but is {} at {}",
            definition,
            parameter.name,
            argument.toString(),
            argument.location.toString()
         );
         return;
      case ParameterType::SYMBOL:
         CHECK_RHYDB_QUERY(
            std::holds_alternative<ast::Identifier>(argument.value),
            "{}(): the argument '{}' must be a name, but is {} at {}",
            definition,
            parameter.name,
            argument.toString(),
            argument.location.toString()
         );
         return;
   }
   RHYDB_UNREACHABLE();
}

/// The signature of `definition`, whose `table` parameters are its relation parameters.
FunctionSignature signatureOf(const Definition& definition) {
   FunctionSignature signature;
   for (const auto& parameter : definition.parameters) {
      signature.parameters.push_back({
         .name = parameter.name,
         .required = parameter.default_value == nullptr,
         .positional = true,
         .relation = parameter.type == ParameterType::TABLE,
      });
   }
   return signature;
}

/// The argument bound to a parameter of the definition whose body is being expanded. The argument
/// is final: it was expanded where the call is, checked against the parameter, and is inserted
/// into the body as it is.
struct Binding {
   ParameterType type;
   ast::ExpressionPtr value;
};

/// Where an expression is expanded.
struct Scope {
   /// The visible definitions: the first `count` definitions of `definitions`, and those of its
   /// enclosing scopes.
   const FunctionDefinitions& definitions;
   size_t count;
   /// The parameters of the definition whose body is expanded, empty outside of any body.
   std::map<std::string, Binding> bindings;
   /// Within a body, the location of the outermost call, which the nodes of the body take, so
   /// that errors point at the call site.
   std::optional<SourceLocation> location = std::nullopt;
   /// The origin (ast::Expression::origin) of the nodes of the body that is expanded, null outside
   /// of any body.
   ast::OriginPtr origin = nullptr;

   [[nodiscard]] std::optional<FunctionDefinitions::Lookup> find(const std::string& name) const {
      return definitions.find(name, count);
   }

   /// The binding of the parameter `name`, or null if `name` is no parameter.
   [[nodiscard]] const Binding* binding(const std::string& name) const {
      const auto found = bindings.find(name);
      return found == bindings.end() ? nullptr : &found->second;
   }
};

/// The views of a query and what is needed to find where they may be named.
struct Views {
   const Catalog& catalog;
   /// The signatures of the builtin functions, whose relation parameters
   /// (ParameterDefinition::relation) are where a view may be named
   SignatureLookup builtin_signature;
};

/// Whether the argument at `position` among the positional arguments of a call with `signature`
/// binds to a relation parameter; false without a signature.
bool isRelation(const FunctionSignature* signature, size_t position) {
   const auto* parameter =
      signature == nullptr ? nullptr : signature->positionalParameter(position);
   return parameter != nullptr && parameter->relation;
}

/// Whether the argument named `name` of a call with `signature` binds to a relation parameter;
/// false without a signature.
bool isRelation(const FunctionSignature* signature, const std::string& name) {
   const auto* parameter = signature == nullptr ? nullptr : signature->namedParameter(name);
   return parameter != nullptr && parameter->relation;
}

class Expander {
  public:
   /// Without `views`, no view is expanded.
   Expander(const ExpansionLimits& limits, std::optional<Views> views)
       : limits_(limits),
         views_(std::move(views)) {}

   /// Expands the calls `name(...)` of the definitions visible in `scope`, and the references
   /// `name` of those without parameters, and substitutes the bindings of `scope`. If `expression`
   /// is at a relation position (see ParameterDefinition::relation), i.e. `relation` is true, a
   /// name in its place that is neither a binding nor a definition refers to a table or, if there
   /// is no table of that name, to a view, which is expanded. So is a name substituted from a
   /// binding, which refers to no definition (those were expanded where the argument was written).
   // NOLINTNEXTLINE(misc-no-recursion)
   ast::ExpressionPtr expand(const ast::Expression& expression, const Scope& scope, bool relation) {
      const SourceLocation location = scope.location.value_or(expression.location);
      if (const auto* identifier = std::get_if<ast::Identifier>(&expression.value)) {
         if (const auto* binding = scope.binding(identifier->name)) {
            return substitute(*binding, relation);
         }
         if (
            const auto lookup = scope.find(identifier->name);
            lookup.has_value() && lookup->definition->parameters.empty()
         ) {
            return expandCall(identifier->name, {}, {}, location, *lookup, scope, relation);
         }
         if (const auto* view = findView(identifier->name, relation)) {
            return expandView(*view, location, scope.origin);
         }
      }
      const FunctionSignature* signature = nullptr;
      if (const auto* call = std::get_if<ast::FunctionCall>(&expression.value)) {
         if (const auto lookup = scope.find(call->function_name)) {
            return expandCall(
               call->function_name,
               call->positional_arguments,
               call->named_arguments,
               location,
               *lookup,
               scope,
               relation
            );
         }
         signature = builtinSignature(call->function_name);
      }
      return rebuild(
         expression,
         // NOLINTNEXTLINE(misc-no-recursion)
         [&](const ast::Expression& child, bool child_relation) {
            return expand(child, scope, child_relation);
         },
         [&](const std::string& field_name) {
            const auto* binding = scope.binding(field_name);
            if (binding != nullptr && binding->type == ParameterType::SYMBOL) {
               // checkArgument() made sure that the argument of a symbol is a name
               const auto* name = std::get_if<ast::Identifier>(&binding->value->value);
               if (name == nullptr) {
                  RHYDB_PANIC("the symbol {} is bound to no name", field_name);
               }
               return name->name;
            }
            return field_name;
         },
         signature,
         location,
         scope.origin
      );
   }

  private:
   ExpansionLimits limits_;
   std::optional<Views> views_;
   size_t nested_calls_ = 0;
   size_t created_nodes_ = 0;
   /// The depth (ast::Expression::depth) in the expanded expression of the node being built
   uint32_t depth_ = 0;
   /// The names of the views whose queries are being expanded, the innermost last
   std::vector<std::string> views_in_expansion_;
   /// The queries of the views expanded so far, by name, each parsed once per expansion
   std::map<std::string, ast::ExpressionPtr> view_queries_;

   /// What the limits of the expansion count, for their messages
   [[nodiscard]] std::string_view expandedKinds() const {
      return views_.has_value() ? "definitions or views" : "definitions";
   }

   /// Counts the nested calls while it is alive.
   class NestedCall {
      Expander& expander;

     public:
      /// `origin` names what is called, as ast::Origin::text does.
      NestedCall(Expander& expander, const std::string& origin, const SourceLocation& location)
          : expander(expander) {
         CHECK_RHYDB_QUERY(
            expander.nested_calls_ < expander.limits_.max_nested_calls,
            "the expansion of {} at {} nests more than {} calls of {}",
            origin,
            location.toString(),
            expander.limits_.max_nested_calls,
            expander.expandedKinds()
         );
         ++expander.nested_calls_;
      }
      NestedCall(const NestedCall&) = delete;
      NestedCall& operator=(const NestedCall&) = delete;
      NestedCall(NestedCall&&) = delete;
      NestedCall& operator=(NestedCall&&) = delete;
      ~NestedCall() { --expander.nested_calls_; }
   };

   /// The signature of the builtin function `name` if views are expanded, to find the relation
   /// positions among its arguments; otherwise null, as there are no relation positions.
   [[nodiscard]] const FunctionSignature* builtinSignature(const std::string& name) const {
      return views_.has_value() ? views_->builtin_signature(name) : nullptr;
   }

   /// The value of `binding`, substituted at a relation position if `relation` is true, where a
   /// name refers to a table or view.
   // NOLINTNEXTLINE(misc-no-recursion)
   ast::ExpressionPtr substitute(const Binding& binding, bool relation) {
      if (const auto* name = std::get_if<ast::Identifier>(&binding.value->value)) {
         if (const auto* view = findView(name->name, relation)) {
            return expandView(*view, binding.value->location, binding.value->origin);
         }
      }
      return copy(*binding.value);
   }

   /// The view that the name `name` refers to, or null if it refers to none: if `relation` is
   /// true and views are expanded, a table takes precedence over a view of the same name.
   [[nodiscard]] const ViewDefinition* findView(const std::string& name, bool relation) const {
      if (!relation || !views_.has_value() || views_->catalog.findTable(name) != nullptr) {
         return nullptr;
      }
      return views_->catalog.findView(name);
   }

   /// Expands the query of `view`, named at `location` in an expansion with the origin `origin`,
   /// against the standard library. The nodes of the query take `location` and extend `origin`
   /// with the view. Throws if the query does not parse or if the view refers to itself, directly
   /// or through other views.
   // NOLINTNEXTLINE(misc-no-recursion)
   ast::ExpressionPtr expandView(
      const ViewDefinition& view,
      const SourceLocation& location,
      const ast::OriginPtr& origin
   ) {
      const auto earlier = std::ranges::find(views_in_expansion_, view.name);
      if (earlier != views_in_expansion_.end()) {
         std::vector<std::string> cycle{earlier, views_in_expansion_.end()};
         cycle.push_back(view.name);
         throw IllegalQueryException(
            "the view '{}' refers to itself: {}", view.name, fmt::join(cycle, " -> ")
         );
      }
      auto view_origin = std::make_shared<const ast::Origin>(ast::Origin{
         .text = fmt::format("view '{}'", view.name),
         .location = location,
         .parent = origin,
      });
      const NestedCall nested_call{*this, view_origin->text, location};
      // NOLINTNEXTLINE(misc-no-recursion)
      return withOriginInErrors(view_origin, [&] {
         const auto& query = parseView(view);
         views_in_expansion_.push_back(view.name);
         auto result = expand(
            query,
            Scope{
               .definitions = standardLibrary(),
               .count = SIZE_MAX,
               .bindings = {},
               .location = location,
               .origin = view_origin,
            },
            /*relation=*/true
         );
         // An exception abandons the whole expansion, so this is only needed on success.
         views_in_expansion_.pop_back();
         return result;
      });
   }

   /// The query of `view`, parsed on its first expansion. Throws if it does not parse, e.g.
   /// because the language changed since the view was created.
   const ast::Expression& parseView(const ViewDefinition& view) {
      auto parsed = view_queries_.find(view.name);
      if (parsed == view_queries_.end()) {
         try {
            parsed = view_queries_.emplace(view.name, Parser(view.query).parse()).first;
         } catch (const ParseException& exception) {
            throw IllegalQueryException(exception.what());
         }
      }
      return *parsed->second;
   }

   ast::ExpressionPtr make(
      ast::ExpressionVariant value,
      const SourceLocation& location,
      const ast::OriginPtr& origin
   ) {
      auto expression = ast::makeExpr(std::move(value), location);
      expression->origin = origin;
      if (nested_calls_ > 0) {
         ++created_nodes_;
         CHECK_RHYDB_QUERY(
            created_nodes_ <= limits_.max_created_nodes,
            "the expansion of the {} in the query creates more than {} nodes",
            expandedKinds(),
            limits_.max_created_nodes
         );
      }
      return expression;
   }

   /// Throws if a node at `location` would nest the expanded expression deeper than the limit.
   void checkDepth(const SourceLocation& location) const {
      CHECK_RHYDB_QUERY(
         depth_ < limits_.max_depth,
         "the expansion of the {} in the query at {} is nested too deeply, the maximum nesting "
         "depth is {}",
         expandedKinds(),
         location.toString(),
         limits_.max_depth
      );
   }

   /// A copy of `expression` with its children mapped through `child`, its record field names
   /// through `field_name`, and the given location and origin (ast::Expression::origin).
   /// `child` also receives whether the child is at a relation position: an argument of a call that
   /// binds to a relation parameter of `signature`, the signature of the called builtin function,
   /// if any. Throws before the expanded expression would nest deeper than the limit, so that the
   /// recursion is bounded as well.
   template <typename Child, typename FieldName>
   // NOLINTNEXTLINE(misc-no-recursion)
   ast::ExpressionPtr rebuild(
      const ast::Expression& expression,
      const Child& child,
      const FieldName& field_name,
      const FunctionSignature* signature,
      const SourceLocation& location,
      const ast::OriginPtr& origin
   ) {
      checkDepth(location);
      ++depth_;
      auto value = std::visit(
         // NOLINTNEXTLINE(misc-no-recursion)
         [&](const auto& node) -> ast::ExpressionVariant {
            using Node = std::decay_t<decltype(node)>;
            if constexpr (std::is_same_v<Node, ast::BinaryExpr>) {
               return ast::BinaryExpr{
                  .op = node.op,
                  .left = child(*node.left, false),
                  .right = child(*node.right, false),
               };
            } else if constexpr (std::is_same_v<Node, ast::LogicalExpr>) {
               ast::LogicalExpr result{.op = node.op, .operands = {}};
               result.operands.reserve(node.operands.size());
               for (const auto& operand : node.operands) {
                  result.operands.push_back(child(*operand, false));
               }
               return result;
            } else if constexpr (std::is_same_v<Node, ast::UnaryNotExpr>) {
               return ast::UnaryNotExpr{.operand = child(*node.operand, false)};
            } else if constexpr (std::is_same_v<Node, ast::FunctionCall>) {
               ast::FunctionCall result{
                  .function_name = node.function_name,
                  .positional_arguments = {},
                  .named_arguments = {},
               };
               for (size_t index = 0; index < node.positional_arguments.size(); ++index) {
                  const auto& argument = node.positional_arguments[index];
                  const bool relation = isRelation(signature, index);
                  result.positional_arguments.push_back(
                     {.value = child(*argument.value, relation), .location = argument.location}
                  );
               }
               for (const auto& argument : node.named_arguments) {
                  const bool relation = isRelation(signature, argument.name);
                  result.named_arguments.push_back({
                     .name = argument.name,
                     .value = child(*argument.value, relation),
                     .location = argument.location,
                  });
               }
               return result;
            } else if constexpr (std::is_same_v<Node, ast::TypeCast>) {
               return ast::TypeCast{
                  .operand = child(*node.operand, false),
                  .target_type = node.target_type,
               };
            } else if constexpr (std::is_same_v<Node, ast::SetLiteral>) {
               ast::SetLiteral result;
               result.elements.reserve(node.elements.size());
               for (const auto& element : node.elements) {
                  result.elements.push_back(child(*element, false));
               }
               return result;
            } else if constexpr (std::is_same_v<Node, ast::RecordLiteral>) {
               ast::RecordLiteral result;
               result.fields.reserve(node.fields.size());
               for (const auto& field : node.fields) {
                  result.fields.push_back(
                     {.name = field_name(field.name), .value = child(*field.value, false)}
                  );
               }
               return result;
            } else {
               return node;
            }
         },
         expression.value
      );
      --depth_;
      return make(std::move(value), location, origin);
   }

   // NOLINTNEXTLINE(misc-no-recursion)
   ast::ExpressionPtr copy(const ast::Expression& expression) {
      return rebuild(
         expression,
         // NOLINTNEXTLINE(misc-no-recursion)
         [&](const ast::Expression& child, bool /*relation*/) { return copy(child); },
         [](const std::string& field_name) { return field_name; },
         /*signature=*/nullptr,
         expression.location,
         expression.origin
      );
   }

   /// Expands a call to `lookup.definition` with the given arguments, made in `scope` at a
   /// relation position if `relation` is true. The arguments are expanded in `scope`, those of
   /// `table` parameters at a relation position (see signatureOf()), and then bound to the
   /// parameters, against which the body is expanded with the definitions before
   /// `lookup.definition`, at the position of the call. The nodes of the body take the location of
   /// the call and extend the origin of `scope` with the call.
   // NOLINTNEXTLINE(misc-no-recursion)
   ast::ExpressionPtr expandCall(
      const std::string& function_name,
      const std::vector<ast::PositionalArgument>& call_positional,
      const std::vector<ast::NamedArgument>& call_named,
      const SourceLocation& call_location,
      const FunctionDefinitions::Lookup& lookup,
      const Scope& scope,
      bool relation
   ) {
      const auto origin = std::make_shared<const ast::Origin>(ast::Origin{
         .text = function_name + "(...)",
         .location = call_location,
         .parent = scope.origin,
      });
      const NestedCall nested_call{*this, origin->text, call_location};
      const auto& definition = *lookup.definition;
      const auto signature = signatureOf(definition);

      std::vector<ast::PositionalArgument> positional;
      positional.reserve(call_positional.size());
      for (size_t index = 0; index < call_positional.size(); ++index) {
         const auto& argument = call_positional[index];
         positional.push_back({
            .value = expand(*argument.value, scope, isRelation(&signature, index)),
            .location = argument.location,
         });
      }
      std::vector<ast::NamedArgument> named;
      named.reserve(call_named.size());
      for (const auto& argument : call_named) {
         named.push_back({
            .name = argument.name,
            .value = expand(*argument.value, scope, isRelation(&signature, argument.name)),
            .location = argument.location,
         });
      }
      // Throws if the arguments do not fit the parameters
      (void)bindArguments(function_name, signature, positional, named);
      std::map<std::string, ast::ExpressionPtr> arguments;
      for (size_t index = 0; index < positional.size(); ++index) {
         arguments.emplace(
            definition.parameters.at(index).name, std::move(positional[index].value)
         );
      }
      for (auto& argument : named) {
         arguments.emplace(argument.name, std::move(argument.value));
      }

      // The body sees the definitions before `lookup.definition`, and the parameters. The default
      // value of a parameter sees the same definitions, and the parameters before it.
      Scope body_scope{
         .definitions = *lookup.scope,
         .count = lookup.index,
         .bindings = {},
         .location = call_location,
         .origin = origin,
      };
      for (const auto& parameter : definition.parameters) {
         auto argument = arguments.extract(parameter.name);
         ast::ExpressionPtr value;
         if (argument.empty()) {
            // NOLINTNEXTLINE(misc-no-recursion)
            value = withOriginInErrors(origin, [&] {
               return expand(
                  *parameter.default_value, body_scope, parameter.type == ParameterType::TABLE
               );
            });
         } else {
            value = std::move(argument.mapped());
         }
         checkArgument(function_name, parameter, *value);
         body_scope.bindings.emplace(
            parameter.name, Binding{.type = parameter.type, .value = std::move(value)}
         );
      }
      // NOLINTNEXTLINE(misc-no-recursion)
      return withOriginInErrors(origin, [&] {
         return expand(definition.body(), body_scope, relation);
      });
   }
};

}  // namespace

FunctionDefinitions::FunctionDefinitions(const FunctionDefinitions* parent)
    : parent_(parent) {}

void FunctionDefinitions::checkNewName(
   const std::string& name,
   const SourceLocation& location
) const {
   CHECK_RHYDB_QUERY(
      std::ranges::none_of(definitions_, [&](const auto& other) { return other.name == name; }),
      "duplicate let '{}' at {}",
      name,
      location.toString()
   );
}

void FunctionDefinitions::add(ast::FunctionDefinition definition) {
   checkNewName(definition.name, definition.location);
   auto source = std::make_shared<const ast::FunctionDefinition>(std::move(definition));
   Definition result{
      .name = source->name,
      .parameters = {},
      .location = source->location,
      .source = source,
   };
   std::set<std::string> parameter_names;
   for (const auto& parameter : source->parameters) {
      CHECK_RHYDB_QUERY(
         parameter_names.insert(parameter.name).second,
         "duplicate parameter '{}' of let '{}' at {}",
         parameter.name,
         source->name,
         parameter.location.toString()
      );
      result.parameters.push_back({
         .name = parameter.name,
         .type = parameter.type,
         .default_value = parameter.default_value.get(),
      });
   }
   definitions_.push_back(std::move(result));
}

void FunctionDefinitions::addFromSource(std::string_view source) {
   for (auto& definition : Parser(source).parseDefinitions()) {
      add(std::move(definition));
   }
}

std::optional<FunctionDefinitions::Lookup> FunctionDefinitions::find(
   const std::string& name
) const {
   return find(name, definitions_.size());
}

std::optional<FunctionDefinitions::Lookup> FunctionDefinitions::find(
   const std::string& name,
   size_t count
) const {
   for (const auto* scope = this; scope != nullptr; scope = scope->parent_) {
      const auto& definitions = scope->definitions_;
      // Only this scope is limited to its first `count` definitions.
      for (size_t index = scope == this ? std::min(count, definitions.size()) : definitions.size();
           index > 0;
           --index) {
         if (definitions[index - 1].name == name) {
            return Lookup{
               .definition = &definitions[index - 1],
               .scope = scope,
               .index = index - 1,
            };
         }
      }
   }
   return std::nullopt;
}

ast::ExpressionPtr expandFunctionDefinitions(
   const ast::Expression& expression,
   const FunctionDefinitions& definitions,
   const ExpansionLimits& limits
) {
   Expander expander{limits, std::nullopt};
   return expander.expand(
      expression,
      Scope{.definitions = definitions, .count = SIZE_MAX, .bindings = {}},
      /*relation=*/true
   );
}

namespace {

/// Parses `source`, a program, and expands its body with the program's own definitions, which
/// shadow those of the standard library, and with `views`, if any. The body is at a relation
/// position if `relation` is true.
ast::ExpressionPtr parseAndExpand(
   std::string_view source,
   std::optional<Views> views,
   bool relation
) {
   auto program = Parser(source).parseProgram();
   FunctionDefinitions definitions{&standardLibrary()};
   for (auto& definition : program.definitions) {
      definitions.add(std::move(definition));
   }
   Expander expander{ExpansionLimits{}, views};
   return expander.expand(
      *program.body, Scope{.definitions = definitions, .count = SIZE_MAX, .bindings = {}}, relation
   );
}

}  // namespace

void throwWithOrigin(const IllegalQueryException& exception, const ast::Origin& origin) {
   std::vector<const ast::Origin*> chain;
   for (const auto* link = &origin; link != nullptr; link = link->parent.get()) {
      chain.push_back(link);
   }
   std::string message;
   for (const auto* link : chain | std::views::reverse) {
      message += fmt::format("in {} at {}: ", link->text, link->location.toString());
   }
   message += exception.what();
   throw IllegalQueryInExpansionException(message);
}

ast::ExpressionPtr parseQuery(std::string_view query) {
   return parseAndExpand(query, std::nullopt, /*relation=*/true);
}

ast::ExpressionPtr parseQuery(
   std::string_view query,
   const Catalog& catalog,
   SignatureLookup builtin_signature
) {
   return parseAndExpand(
      query, Views{.catalog = catalog, .builtin_signature = builtin_signature}, /*relation=*/true
   );
}

ast::ExpressionPtr parseFilter(
   std::string_view filter,
   const Catalog& catalog,
   SignatureLookup builtin_signature
) {
   return parseAndExpand(
      filter, Views{.catalog = catalog, .builtin_signature = builtin_signature}, /*relation=*/false
   );
}

}  // namespace rhydb::query_engine::rhyql
