#include "rhydb/query_engine/rhyql/function_registry.h"

#include <algorithm>
#include <cstddef>
#include <set>

#include "rhydb/query_engine/illegal_query_exception.h"

namespace rhydb::query_engine::rhyql {

// --- BoundArguments ---

BoundArguments::BoundArguments(
   std::string function_name,
   std::map<std::string, const ast::Expression*> bound
)
    : function_name_(std::move(function_name)),
      bound_(std::move(bound)) {}

const ast::Expression& BoundArguments::at(const std::string& name) const {
   auto it = bound_.find(name);
   CHECK_RHYDB_QUERY(
      it != bound_.end(), "{}(): required argument '{}' is missing", function_name_, name
   );
   return *it->second;
}

const ast::Expression* BoundArguments::get(const std::string& name) const {
   auto it = bound_.find(name);
   if (it == bound_.end()) {
      return nullptr;
   }
   return it->second;
}

bool BoundArguments::has(const std::string& name) const {
   return bound_.contains(name);
}

const std::string& BoundArguments::functionName() const {
   return function_name_;
}

std::optional<std::string> BoundArguments::getOptionalString(const std::string& name) const {
   if (const auto* expr = get(name)) {
      return extractStringLiteral(*expr);
   }
   return std::nullopt;
}

std::optional<uint32_t> BoundArguments::getOptionalUint32(const std::string& name) const {
   if (const auto* expr = get(name)) {
      return extractUint32Literal(*expr);
   }
   return std::nullopt;
}

// --- FunctionSignature ---

const ParameterDefinition* FunctionSignature::positionalParameter(size_t position) const {
   for (const auto& parameter : parameters) {
      if (parameter.positional) {
         if (position == 0) {
            return &parameter;
         }
         --position;
      }
   }
   return nullptr;
}

const ParameterDefinition* FunctionSignature::namedParameter(const std::string& name) const {
   const auto found = std::ranges::find(parameters, name, &ParameterDefinition::name);
   return found == parameters.end() ? nullptr : &*found;
}

BoundArguments bindArguments(
   const std::string& function_name,
   const FunctionSignature& signature,
   const std::vector<ast::PositionalArgument>& positional,
   const std::vector<ast::NamedArgument>& named
) {
   std::map<std::string, const ast::Expression*> bound;

   for (size_t position = 0; position < positional.size(); ++position) {
      const auto* target = signature.positionalParameter(position);
      CHECK_RHYDB_QUERY(
         target != nullptr, "{}() received too many positional arguments", function_name
      );
      bound[target->name] = positional[position].value.get();
   }

   // Build set of valid parameter names for validation
   std::set<std::string> valid_names;
   for (const auto& param : signature.parameters) {
      valid_names.insert(param.name);
   }

   // Bind named arguments
   for (const auto& named_arg : named) {
      CHECK_RHYDB_QUERY(
         valid_names.contains(named_arg.name),
         "{}() received unknown argument '{}'",
         function_name,
         named_arg.name
      );
      CHECK_RHYDB_QUERY(
         !bound.contains(named_arg.name),
         "{}() received duplicate argument '{}'",
         function_name,
         named_arg.name
      );
      bound[named_arg.name] = named_arg.value.get();
   }

   // Check that all required parameters are bound
   for (const auto& param : signature.parameters) {
      CHECK_RHYDB_QUERY(
         !param.required || bound.contains(param.name),
         "{}() requires argument '{}'",
         function_name,
         param.name
      );
   }

   return {function_name, std::move(bound)};
}

// --- FunctionRegistry ---

void FunctionRegistry::registerFunction(
   std::string name,
   FunctionSignature signature,
   FunctionHandler handler
) {
   entries_[std::move(name)] =
      Entry{.signature = std::move(signature), .handler = std::move(handler)};
}

const FunctionRegistry::Entry* FunctionRegistry::findFunction(const std::string& name) const {
   auto it = entries_.find(name);
   if (it == entries_.end()) {
      return nullptr;
   }
   return &it->second;
}

// --- ScalarFunctionRegistry ---

void ScalarFunctionRegistry::registerFunction(
   std::string name,
   FunctionSignature signature,
   ScalarFunctionHandler handler
) {
   entries_[std::move(name)] =
      Entry{.signature = std::move(signature), .handler = std::move(handler)};
}

const ScalarFunctionRegistry::Entry* ScalarFunctionRegistry::findFunction(
   const std::string& name
) const {
   auto it = entries_.find(name);
   if (it == entries_.end()) {
      return nullptr;
   }
   return &it->second;
}

}  // namespace rhydb::query_engine::rhyql
