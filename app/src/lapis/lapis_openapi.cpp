#include "lapis/lapis_openapi.h"

#include <functional>
#include <string>
#include <vector>

#include <Poco/URI.h>
#include <yaml-cpp/yaml.h>

#include "lapis/lapis_handler.h"
#include "lapis/lapis_output.h"

namespace rhydb_app::lapis {

using Json = nlohmann::ordered_json;

namespace {

Json ref(const std::string& name) {
   return Json{{"$ref", "#/components/schemas/" + name}};
}

Json stringArray(const std::string& description = "") {
   Json schema{{"type", "array"}, {"items", {{"type", "string"}}}};
   if (!description.empty()) {
      schema["description"] = description;
   }
   return schema;
}

Json enumArray(const std::vector<std::string>& values) {
   return Json{{"type", "array"}, {"items", {{"type", "string"}, {"enum", values}}}};
}

std::string_view jsonType(FieldType type) {
   switch (type) {
      case FieldType::INT:
         return "integer";
      case FieldType::FLOAT:
         return "number";
      case FieldType::BOOLEAN:
         return "boolean";
      default:
         return "string";
   }
}

/// Filter keys as in LAPIS' SequenceFilters schema: value or list of values per field, plus the
/// `.regex`, `From`/`To` and `.isNull` variants.
Json filterProperties(const LapisSchema& schema) {
   Json properties = Json::object();
   for (const auto& field : schema.metadata) {
      const Json value{{"type", jsonType(field.type)}};
      properties[field.name] = {
         {
            "anyOf",
            {
               value,
               {
                  {"type", "array"},
                  {"description", "Logical \"or\" concatenation of a list of values."},
                  {"items", value},
               },
            },
         },
      };
      if (field.type == FieldType::STRING) {
         properties[field.name + ".regex"] = {
            {"type", "string"},
            {"description", "A regex pattern (RE2 syntax) for filtering '" + field.name + "'."},
         };
      }
      if (
         field.type == FieldType::DATE || field.type == FieldType::INT ||
         field.type == FieldType::FLOAT
      ) {
         properties[field.name + "From"] = value;
         properties[field.name + "To"] = value;
      }
      properties[field.name + ".isNull"] = {{"type", "boolean"}};
   }
   properties["advancedQuery"] = {
      {"type", "string"},
      {"description", "A query in LAPIS' advanced query language."},
   };
   return properties;
}

std::vector<std::string> metadataNames(const LapisSchema& schema) {
   std::vector<std::string> names;
   names.reserve(schema.metadata.size());
   for (const auto& field : schema.metadata) {
      names.push_back(field.name);
   }
   return names;
}

const std::vector<std::string> MUTATION_FIELDS = {
   "mutation",
   "count",
   "coverage",
   "proportion",
   "sequenceName",
   "mutationFrom",
   "mutationTo",
   "position",
};

/// The non-filter request properties, by name.
Json specialProperties(const LapisSchema& schema) {
   auto names = metadataNames(schema);
   auto aggregated_order = names;
   aggregated_order.emplace_back("count");
   for (const auto& field : schema.metadata) {
      if (field.is_lineage) {
         aggregated_order.push_back(field.name + "*");
      }
   }
   // POST takes names or {"field", "type"} objects (LAPIS' *OrderByFields); GET takes names
   auto order_by = [](const std::vector<std::string>& fields) {
      const Json name{{"type", "string"}, {"enum", fields}};
      const Json object{
         {"type", "object"},
         {
            "properties",
            {
               {"field", name},
               {
                  "type",
                  {
                     {"type", "string"},
                     {"default", "ascending"},
                     {"enum", {"ascending", "descending"}},
                  },
               },
            },
         },
         {"required", {"field"}},
      };
      // Same shape as LAPIS (oneOf list / random object), so generated clients serialize alike;
      // the shim answers {"random": ...} with 400
      const Json random{
         {"type", "object"},
         {"properties", {{"random", {{"oneOf", {{{"type", "boolean"}}, {{"type", "integer"}}}}}}}},
         {"required", {"random"}},
      };
      return std::pair{
         Json{{"oneOf", {{{"type", "array"}, {"items", {{"anyOf", {name, object}}}}}, random}}},
         Json{{"type", "array"}, {"items", name}},
      };
   };
   const std::vector<std::pair<std::string, std::vector<std::string>>> order_kinds = {
      {"aggregatedOrderBy", aggregated_order},
      {"detailsOrderBy", names},
      {"mutationsOrderBy", MUTATION_FIELDS},
      {"insertionsOrderBy", {"insertion", "count", "position", "sequenceName", "insertedSymbols"}},
      {"sequencesOrderBy", names},
   };
   Json specials{
      {
         "nucleotideMutations",
         stringArray("Logical \"and\" concatenation of nucleotide mutations, e.g. A123T."),
      },
      {
         "aminoAcidMutations",
         stringArray("Logical \"and\" concatenation of amino acid mutations, e.g. S:501Y."),
      },
      {
         "nucleotideInsertions",
         stringArray("Logical \"and\" concatenation of insertions, e.g. ins_123:ACG."),
      },
      {
         "aminoAcidInsertions",
         stringArray("Logical \"and\" concatenation of insertions, e.g. ins_S:123:EPE."),
      },
      {"limit", {{"type", "integer"}, {"description", "The maximum number of entries to return"}}},
      {"offset", {{"type", "integer"}, {"description", "The number of entries to skip"}}},
      {
         "dataFormat",
         {
            {"type", "string"},
            {"enum", {"JSON", "CSV", "CSV-WITHOUT-HEADERS", "TSV", "TSV-ESCAPED"}},
         },
      },
      {"sequencesDataFormat", {{"type", "string"}, {"enum", {"FASTA", "JSON", "NDJSON"}}}},
      {"downloadAsFile", {{"type", "boolean"}}},
      {"downloadFileBasename", {{"type", "string"}}},
      {"compression", {{"type", "string"}, {"enum", {"gzip", "zstd"}}}},
      {"aggregatedFields", enumArray(names)},
      {"detailsFields", enumArray(names)},
      {"mutationsFields", enumArray(MUTATION_FIELDS)},
      {
         "minProportion",
         {
            {"type", "number"},
            {"description", "Minimal proportion of a mutation to be included (default 0.05)"},
         },
      },
      {
         "fastaHeaderTemplate",
         {
            {"type", "string"},
            {
               "description",
               "FASTA header template with {field}, {.segment} or {.gene} placeholders",
            },
         },
      },
      {"segments", enumArray(schema.nucleotide_sequences)},
      {"genes", enumArray(schema.genes)},
   };
   for (const auto& [key, fields] : order_kinds) {
      auto [post, get] = order_by(fields);
      specials[key] = post;
      specials[key + "Get"] = get;
   }
   return specials;
}

/// Which special properties an endpoint takes; the key `fields` maps onto one of the field lists.
struct EndpointSpec {
   std::string path;
   std::string tag;
   std::string get_operation;
   std::string post_operation;
   std::string request_schema;
   std::string response_schema;
   bool sequences;
   std::vector<std::pair<std::string, std::string>> specials;  // request name -> special schema key
   std::string path_parameter;                                 // "", "gene" or "segment"
   std::string description;
};

const std::vector<std::pair<std::string, std::string>> COMMON = {
   {"nucleotideMutations", "nucleotideMutations"},
   {"aminoAcidMutations", "aminoAcidMutations"},
   {"nucleotideInsertions", "nucleotideInsertions"},
   {"aminoAcidInsertions", "aminoAcidInsertions"},
   {"limit", "limit"},
   {"offset", "offset"},
   {"downloadAsFile", "downloadAsFile"},
   {"downloadFileBasename", "downloadFileBasename"},
   {"compression", "compression"},
};

std::vector<std::pair<std::string, std::string>> with(
   std::vector<std::pair<std::string, std::string>> extra
) {
   auto result = COMMON;
   result.insert(result.end(), extra.begin(), extra.end());
   return result;
}

std::vector<EndpointSpec> endpointSpecs(const LapisSchema& schema) {
   const auto table_format = std::pair{"dataFormat", "dataFormat"};
   const auto sequences_format = std::pair{"dataFormat", "sequencesDataFormat"};
   const auto header = std::pair{"fastaHeaderTemplate", "fastaHeaderTemplate"};
   const bool single = schema.isSingleSegmented();
   const std::string sequence_tag =
      single ? "single-segmented-sequence-controller" : "multi-segmented-sequence-controller";
   std::vector<EndpointSpec> specs = {
      {
         .path = "/sample/aggregated",
         .tag = "lapis-controller",
         .get_operation = "getAggregatedAsCsv",
         .post_operation = "postAggregated",
         .request_schema = "AggregatedPostRequest",
         .response_schema = "AggregatedResponse",
         .sequences = false,
         .specials =
            with({{"fields", "aggregatedFields"}, {"orderBy", "aggregatedOrderBy"}, table_format}),
         .path_parameter = "",
         .description = "Returns the number of sequences matching the specified sequence filters.",
      },
      {
         .path = "/sample/details",
         .tag = "lapis-controller",
         .get_operation = "getDetailsAsCsv",
         .post_operation = "postDetails",
         .request_schema = "DetailsPostRequest",
         .response_schema = "DetailsResponse",
         .sequences = false,
         .specials =
            with({{"fields", "detailsFields"}, {"orderBy", "detailsOrderBy"}, table_format}),
         .path_parameter = "",
         .description = "Returns the specified metadata fields of sequences matching the filter.",
      },
      {
         .path = "/sample/nucleotideMutations",
         .tag = "lapis-controller",
         .get_operation = "getNucleotideMutationsAsCsv",
         .post_operation = "postNucleotideMutations",
         .request_schema = "SequenceFiltersWithMinProportion",
         .response_schema = "NucleotideMutationsResponse",
         .sequences = false,
         .specials = with({
            {"minProportion", "minProportion"},
            {"fields", "mutationsFields"},
            {"orderBy", "mutationsOrderBy"},
            table_format,
         }),
         .path_parameter = "",
         .description =
            "Returns a list of nucleotide mutations along with their counts and proportions.",
      },
      {
         .path = "/sample/aminoAcidMutations",
         .tag = "lapis-controller",
         .get_operation = "getAminoAcidMutationsAsCsv",
         .post_operation = "postAminoAcidMutations",
         .request_schema = "SequenceFiltersWithMinProportion",
         .response_schema = "AminoAcidMutationsResponse",
         .sequences = false,
         .specials = with({
            {"minProportion", "minProportion"},
            {"fields", "mutationsFields"},
            {"orderBy", "mutationsOrderBy"},
            table_format,
         }),
         .path_parameter = "",
         .description =
            "Returns a list of amino acid mutations along with their counts and proportions.",
      },
      {
         .path = "/sample/nucleotideInsertions",
         .tag = "lapis-controller",
         .get_operation = "getNucleotideInsertionsAsCsv",
         .post_operation = "postNucleotideInsertions",
         .request_schema = "InsertionsRequest",
         .response_schema = "NucleotideInsertionsResponse",
         .sequences = false,
         .specials = with({{"orderBy", "insertionsOrderBy"}, table_format}),
         .path_parameter = "",
         .description = "Returns a list of nucleotide insertions with their counts.",
      },
      {
         .path = "/sample/aminoAcidInsertions",
         .tag = "lapis-controller",
         .get_operation = "getAminoAcidInsertionsAsCsv",
         .post_operation = "postAminoAcidInsertions",
         .request_schema = "InsertionsRequest",
         .response_schema = "AminoAcidInsertionsResponse",
         .sequences = false,
         .specials = with({{"orderBy", "insertionsOrderBy"}, table_format}),
         .path_parameter = "",
         .description = "Returns a list of amino acid insertions with their counts.",
      },
      {
         .path = "/sample/alignedAminoAcidSequences",
         .tag = "lapis-controller",
         .get_operation = "getAllAlignedAminoAcidSequences",
         .post_operation = "postAllAlignedAminoAcidSequences",
         .request_schema = "AllAminoAcidSequenceRequest",
         .response_schema = "AllAminoAcidSequencesResponse",
         .sequences = true,
         .specials =
            with({{"genes", "genes"}, {"orderBy", "sequencesOrderBy"}, sequences_format, header}),
         .path_parameter = "",
         .description = "Returns the aligned amino acid sequences of all requested genes.",
      },
      {
         .path = "/sample/alignedAminoAcidSequences/{gene}",
         .tag = "lapis-controller",
         .get_operation = "getAlignedAminoAcidSequence",
         .post_operation = "postAlignedAminoAcidSequence",
         .request_schema = "AminoAcidSequenceRequest",
         .response_schema = "AminoAcidSequencesResponse",
         .sequences = true,
         .specials = with({{"orderBy", "sequencesOrderBy"}, sequences_format, header}),
         .path_parameter = "gene",
         .description = "Returns the aligned amino acid sequences of a gene.",
      },
   };
   for (const auto* kind : {"aligned", "unaligned"}) {
      const std::string name = kind == std::string("aligned") ? "Aligned" : "Unaligned";
      const std::string path = std::string("/sample/") + kind + "NucleotideSequences";
      if (single) {
         specs.push_back({
            .path = path,
            .tag = sequence_tag,
            .get_operation = "get" + name + "NucleotideSequences",
            .post_operation = "post" + name + "NucleotideSequence",
            .request_schema = "NucleotideSequenceRequest",
            .response_schema = "NucleotideSequencesResponse",
            .sequences = true,
            .specials = with({{"orderBy", "sequencesOrderBy"}, sequences_format, header}),
            .path_parameter = "",
            .description = "Returns the " + std::string(kind) + " nucleotide sequences.",
         });
         continue;
      }
      specs.push_back({
         .path = path,
         .tag = sequence_tag,
         .get_operation = "getAll" + name + "NucleotideSequences",
         .post_operation = "postAll" + name + "NucleotideSequences",
         .request_schema = "AllNucleotideSequenceRequest",
         .response_schema = "AllNucleotideSequencesResponse",
         .sequences = true,
         .specials = with(
            {{"segments", "segments"}, {"orderBy", "sequencesOrderBy"}, sequences_format, header}
         ),
         .path_parameter = "",
         .description =
            "Returns the " + std::string(kind) + " sequences of all requested segments.",
      });
      specs.push_back({
         .path = path + "/{segment}",
         .tag = sequence_tag,
         .get_operation = "get" + name + "NucleotideSequence",
         .post_operation = "post" + name + "NucleotideSequence",
         .request_schema = "NucleotideSequenceRequest",
         .response_schema = "NucleotideSequencesResponse",
         .sequences = true,
         .specials = with({{"orderBy", "sequencesOrderBy"}, sequences_format, header}),
         .path_parameter = "segment",
         .description = "Returns the " + std::string(kind) + " sequences of a segment.",
      });
   }
   return specs;
}

Json errorResponses() {
   const Json error{{"application/json", {{"schema", ref("LapisErrorResponse")}}}};
   return Json{
      {"400", {{"description", "Bad Request"}, {"content", error}}},
      {"500", {{"description", "Internal Server Error"}, {"content", error}}},
   };
}

const std::string REQUEST_ID_DESCRIPTION =
   "A UUID that uniquely identifies the request for tracing purposes. If none is provided in the "
   "request, one is generated.";

Json requestIdParameter() {
   return Json{
      {"name", "X-Request-ID"},
      {"in", "header"},
      {"description", REQUEST_ID_DESCRIPTION},
      {"required", false},
      {"schema", {{"type", "string"}}},
   };
}

/// 200 response carrying the X-Request-ID and Lapis-Data-Version headers every response has.
Json okResponse(const Json& content) {
   const Json header{{"style", "simple"}, {"schema", {{"type", "string"}}}};
   Json request_id = header;
   request_id["description"] = REQUEST_ID_DESCRIPTION;
   Json data_version = header;
   data_version["description"] = "The data version of the data in RhyDB.";
   return Json{
      {"description", "OK"},
      {"headers", {{"X-Request-ID", request_id}, {"Lapis-Data-Version", data_version}}},
      {"content", content},
   };
}

Json pathParameter(const std::string& name, const std::vector<std::string>& values) {
   return Json{
      {"name", name},
      {"in", "path"},
      {"required", true},
      {"schema", {{"type", "string"}, {"enum", values}}},
   };
}

Json successContent(const EndpointSpec& spec) {
   if (spec.sequences) {
      return Json{
         {
            "application/json",
            {{"schema", {{"type", "array"}, {"items", ref(spec.response_schema)}}}},
         },
         {"text/x-fasta", {{"schema", {{"type", "string"}}}}},
         {"application/x-ndjson", {{"schema", ref(spec.response_schema)}}},
      };
   }
   return Json{
      {"application/json", {{"schema", ref(spec.response_schema)}}},
      {"text/csv", {{"schema", {{"type", "string"}}}}},
      {"text/tab-separated-values", {{"schema", {{"type", "string"}}}}},
   };
}

Json responseWithInfo(const Json& item) {
   return Json{
      {"type", "object"},
      {"properties", {{"data", {{"type", "array"}, {"items", item}}}, {"info", ref("LapisInfo")}}},
      {"required", {"data", "info"}},
   };
}

Json objectOf(const Json& properties, const std::vector<std::string>& required = {}) {
   Json schema{{"type", "object"}, {"properties", properties}};
   if (!required.empty()) {
      schema["required"] = required;
   }
   return schema;
}

Json componentSchemas(const LapisSchema& schema) {
   Json schemas = Json::object();
   Json metadata = Json::object();
   for (const auto& field : schema.metadata) {
      metadata[field.name] = {{"type", jsonType(field.type)}};
   }
   Json aggregated = metadata;
   aggregated["count"] = {{"type", "integer"}};
   schemas["AggregatedResponse"] = responseWithInfo(objectOf(aggregated, {"count"}));
   schemas["DetailsResponse"] = responseWithInfo(objectOf(metadata));
   Json mutation = objectOf({
      {"mutation", {{"type", "string"}}},
      {"count", {{"type", "integer"}}},
      {"coverage", {{"type", "integer"}}},
      {"proportion", {{"type", "number"}}},
      {"sequenceName", {{"type", {"string", "null"}}}},
      {"mutationFrom", {{"type", "string"}}},
      {"mutationTo", {{"type", "string"}}},
      {"position", {{"type", "integer"}}},
   });
   schemas["NucleotideMutationsResponse"] = responseWithInfo(mutation);
   schemas["AminoAcidMutationsResponse"] = responseWithInfo(mutation);
   const Json insertion = objectOf(
      {
         {"insertion", {{"type", "string"}}},
         {"count", {{"type", "integer"}}},
         {"insertedSymbols", {{"type", "string"}}},
         {"position", {{"type", "integer"}}},
         {"sequenceName", {{"type", {"string", "null"}}}},
      },
      {"insertion", "count", "insertedSymbols", "position"}
   );
   schemas["NucleotideInsertionsResponse"] = responseWithInfo(insertion);
   schemas["AminoAcidInsertionsResponse"] = responseWithInfo(insertion);
   Json nucleotide_sequences = Json{{schema.primary_key, {{"type", "string"}}}};
   for (const auto& name : schema.nucleotide_sequences) {
      nucleotide_sequences[name] = {{"type", {"string", "null"}}};
   }
   schemas["NucleotideSequencesResponse"] = objectOf(nucleotide_sequences, {schema.primary_key});
   schemas["AllNucleotideSequencesResponse"] = schemas["NucleotideSequencesResponse"];
   Json amino_acid_sequences = Json{{schema.primary_key, {{"type", "string"}}}};
   for (const auto& name : schema.genes) {
      amino_acid_sequences[name] = {{"type", {"string", "null"}}};
   }
   schemas["AllAminoAcidSequencesResponse"] = objectOf(amino_acid_sequences, {schema.primary_key});
   schemas["AminoAcidSequencesResponse"] = schemas["AllAminoAcidSequencesResponse"];
   schemas["LapisInfo"] = objectOf(
      {
         {"dataVersion", {{"type", {"string", "null"}}}},
         {"requestId", {{"type", {"string", "null"}}}},
         {"requestInfo", {{"type", {"string", "null"}}}},
         {"reportTo", {{"type", "string"}}},
         {"lapisVersion", {{"type", {"string", "null"}}}},
         {"rhydbVersion", {{"type", {"string", "null"}}}},
      },
      {"reportTo"}
   );
   schemas["ProblemDetail"] = objectOf({
      {"type", {{"type", "string"}}},
      {"title", {{"type", "string"}}},
      {"status", {{"type", "integer"}}},
      {"detail", {{"type", "string"}}},
      {"instance", {{"type", "string"}}},
   });
   schemas["LapisErrorResponse"] =
      objectOf({{"error", ref("ProblemDetail")}, {"info", ref("LapisInfo")}}, {"error", "info"});
   schemas["LineageDefinition"] = {
      {"type", "object"},
      {"additionalProperties", objectOf({{"parents", stringArray()}, {"aliases", stringArray()}})},
   };
   schemas["SequenceFilters"] = {
      {"type", "object"},
      {"description", "valid filters for sequence data"},
      {"properties", filterProperties(schema)},
   };
   return schemas;
}

}  // namespace

Json buildOpenApi(
   const LapisSchema& schema,
   const std::string& server_url,
   const std::string& instance_name
) {
   Json spec{
      {"openapi", "3.1.0"},
      {
         "info",
         {
            {"title", "LAPIS - " + instance_name},
            {"version", "rhydb-lapis-shim"},
            {"description", "LAPIS API served by RhyDB"},
         },
      },
      {"servers", {{{"url", server_url}}}},
      {"paths", Json::object()},
      {"components", {{"schemas", componentSchemas(schema)}}},
   };
   auto& schemas = spec["components"]["schemas"];
   const auto specials = specialProperties(schema);
   const auto filters = filterProperties(schema);

   for (const auto& endpoint : endpointSpecs(schema)) {
      Json body = filters;
      Json get_parameters = Json::array();
      get_parameters.push_back({
         {"name", "sequenceFilters"},
         {"in", "query"},
         {"required", false},
         {"style", "form"},
         {"explode", true},
         {"schema", ref("SequenceFilters")},
      });
      for (const auto& [name, key] : endpoint.specials) {
         body[name] = specials[key];
         const auto get_key = specials.contains(key + "Get") ? key + "Get" : key;
         get_parameters.push_back(
            {{"name", name}, {"in", "query"}, {"required", false}, {"schema", specials[get_key]}}
         );
      }
      schemas[endpoint.request_schema] = {
         {"type", "object"},
         {"description", "valid filters for sequence data"},
         {"properties", body},
      };
      Json path_parameters = Json::array({requestIdParameter()});
      if (endpoint.path_parameter == "gene") {
         path_parameters.push_back(pathParameter("gene", schema.genes));
      } else if (endpoint.path_parameter == "segment") {
         path_parameters.push_back(pathParameter("segment", schema.nucleotide_sequences));
      }
      auto responses = errorResponses();
      responses["200"] = okResponse(successContent(endpoint));

      Json get{
         {"tags", {endpoint.tag}},
         {"description", endpoint.description},
         {"operationId", endpoint.get_operation},
         {"parameters", path_parameters},
         {"responses", responses},
      };
      for (const auto& parameter : get_parameters) {
         get["parameters"].push_back(parameter);
      }
      const Json request_body = ref(endpoint.request_schema);
      Json post{
         {"tags", {endpoint.tag}},
         {"description", endpoint.description},
         {"operationId", endpoint.post_operation},
         {"parameters", path_parameters},
         {
            "requestBody",
            {
               {"required", true},
               {
                  "content",
                  {
                     {"application/json", {{"schema", request_body}}},
                     {"application/x-www-form-urlencoded", {{"schema", request_body}}},
                  },
               },
            },
         },
         {"responses", responses},
      };
      spec["paths"][endpoint.path] = {{"get", get}, {"post", post}};
   }

   auto simple_get = [&](const std::string& operation, const Json& content, Json parameters) {
      auto responses = errorResponses();
      responses["200"] = okResponse(content);
      parameters.push_back(requestIdParameter());
      return Json{
         {
            "get",
            {
               {"tags", {"info-controller"}},
               {"operationId", operation},
               {"parameters", parameters},
               {"responses", responses},
            },
         },
      };
   };
   spec["paths"]["/sample/info"] =
      simple_get("getInfo", {{"application/json", {{"schema", ref("LapisInfo")}}}}, Json::array());
   std::vector<std::string> lineage_columns;
   for (const auto& field : schema.metadata) {
      if (field.is_lineage) {
         lineage_columns.push_back(field.name);
      }
   }
   spec["paths"]["/sample/lineageDefinition/{column}"] = simple_get(
      "getLineageDefinition",
      {
         {"application/json", {{"schema", ref("LineageDefinition")}}},
         {"application/yaml", {{"schema", {{"type", "string"}}}}},
      },
      Json::array({pathParameter("column", lineage_columns)})
   );
   spec["paths"]["/actuator/health"] = {
      {
         "get",
         {
            {"tags", {"Actuator"}},
            {"operationId", "health"},
            {"parameters", {requestIdParameter()}},
            {
               "responses",
               {{"200", okResponse({{"application/json", {{"schema", {{"type", "object"}}}}}})}},
            },
         },
      },
   };
   return spec;
}

namespace {

// NOLINTNEXTLINE(misc-no-recursion)
YAML::Node toYaml(const Json& json) {
   YAML::Node node;
   if (json.is_object()) {
      node = YAML::Node(YAML::NodeType::Map);
      for (const auto& [key, value] : json.items()) {
         node[key] = toYaml(value);
      }
   } else if (json.is_array()) {
      node = YAML::Node(YAML::NodeType::Sequence);
      for (const auto& value : json) {
         node.push_back(toYaml(value));
      }
   } else if (json.is_string()) {
      node = json.get<std::string>();
   } else if (!json.is_null()) {
      node = json.dump();
   }
   return node;
}

/// Swagger UI from a pinned CDN version: no assets to vendor into the binary; the browser that
/// shows it needs internet access anyway for LAPIS' usual users.
std::string swaggerUiPage(const std::string& title) {
   return R"(<!DOCTYPE html>
<html lang="en">
<head>
  <meta charset="utf-8">
  <title>)" +
          title +
          R"( - Swagger UI</title>
  <link rel="stylesheet" href="https://cdn.jsdelivr.net/npm/swagger-ui-dist@5.17.14/swagger-ui.css">
</head>
<body>
  <div id="swagger-ui"></div>
  <script src="https://cdn.jsdelivr.net/npm/swagger-ui-dist@5.17.14/swagger-ui-bundle.js"></script>
  <script>
    window.ui = SwaggerUIBundle({url: '../api-docs', dom_id: '#swagger-ui', operationsSorter: 'alpha'});
  </script>
</body>
</html>
)";
}

}  // namespace

LapisDocsHandler::LapisDocsHandler(
   std::shared_ptr<ActiveDatabase> database_handle,
   rhydb::config::QueryOptions query_options,
   LapisTarget target,
   Kind kind
)
    : database_handle(std::move(database_handle)),
      query_options(query_options),
      target(std::move(target)),
      kind(kind) {}

void LapisDocsHandler::get(
   Poco::Net::HTTPServerRequest& request,
   Poco::Net::HTTPServerResponse& response
) {
   std::string body;
   const auto instance_name = target.instanceName();
   const auto title = "LAPIS - " + instance_name;
   if (kind == Kind::SWAGGER_UI) {
      response.setContentType("text/html");
      body = swaggerUiPage(title);
   } else if (kind == Kind::LANDING_PAGE) {
      // relative links; `/<table>` without trailing slash resolves them next to `<table>`
      const auto path = Poco::URI(request.getURI()).getPath();
      const auto base = !target.path_prefix.empty() && !path.ends_with('/')
                           ? target.path_prefix.substr(1) + "/"
                           : std::string{};
      const Json links{
         {"Swagger UI", base + "swagger-ui/index.html"},
         {"OpenAPI specification JSON", base + "api-docs"},
         {"OpenAPI specification YAML", base + "api-docs.yaml"},
         {"GitHub", "https://github.com/GenSpectrum/LAPIS"},
         {"Instance name", instance_name},
      };
      const std::string accept = request.has("Accept") ? request.get("Accept") : "";
      if (accept.contains("text/html")) {
         response.setContentType("text/html");
         body = "<!DOCTYPE html>\n<html lang=\"en\">\n<head><meta charset=\"utf-8\"><title>" +
                title + "</title></head>\n<body>\n<h1>" + title + "</h1>\n<ul>\n";
         for (const auto& [name, link] : links.items()) {
            if (name != "Instance name") {
               body += "<li><a href=\"" + link.get<std::string>() + "\">" + name + "</a></li>\n";
            }
         }
         body += "</ul>\n</body>\n</html>\n";
      } else {
         response.setContentType("application/json");
         body = links.dump();
      }
   } else {
      const auto database = database_handle->getActiveDatabase();
      LapisSchema schema;
      try {
         schema = introspectSchema(*database, query_options, response.get("X-Request-Id"), target);
      } catch (const LapisNotFound&) {
         sendNotFound(request, response, instance_name, target.path_prefix);
         return;
      }
      const auto spec =
         buildOpenApi(schema, "http://" + request.getHost() + target.path_prefix, instance_name);
      if (kind == Kind::API_DOCS_YAML) {
         YAML::Emitter emitter;
         emitter << toYaml(spec);
         response.setContentType("application/vnd.oai.openapi");
         body = emitter.c_str();
      } else {
         response.setContentType("application/json");
         body = spec.dump();
      }
   }
   response.sendBuffer(body.data(), body.size());
}

}  // namespace rhydb_app::lapis
