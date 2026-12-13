#pragma once

#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

/// Translation of LAPIS `/sample/*` requests into SaneQL text (port of LAPIS'
/// RhyDbFilterExpressionMapper + RhyDbQuery.toSaneQl for the round-1 subset).
/// Pure functions, no RhyDB or Poco dependency, so they can be unit tested alone.
namespace rhydb_app::lapis {

/// A request the client got wrong; rendered as a LAPIS 400 error.
class LapisBadRequest : public std::runtime_error {
  public:
   using std::runtime_error::runtime_error;
};

/// A route LAPIS does not serve for this database (e.g. a segment route on a single-segmented
/// genome); rendered as 404.
class LapisNotFound : public std::runtime_error {
  public:
   using std::runtime_error::runtime_error;
};

/// A dataFormat the endpoint cannot produce; rendered as 406.
class LapisNotAcceptable : public std::runtime_error {
  public:
   using std::runtime_error::runtime_error;
};

enum class FieldType { STRING, DATE, INT, FLOAT, BOOLEAN };

struct MetadataField {
   std::string name;
   FieldType type;
   bool is_lineage = false;
   /// The lineage relation table of a lineage column (its alias table is
   /// `<lineage_table>_aliases`). Preprocessing names it after the column, prefixed with `<table>_`
   /// for a table other than `data`. Empty means the unprefixed column name.
   std::string lineage_table;
};

struct LapisSchema {
   std::string table = "data";
   std::string primary_key;
   std::vector<MetadataField> metadata;
   std::vector<std::string> nucleotide_sequences;
   std::vector<std::string> genes;

   [[nodiscard]] const MetadataField* findField(std::string_view name) const;  // case-insensitive
   [[nodiscard]] bool isSingleSegmented() const { return nucleotide_sequences.size() == 1; }
};

/// One request key with its values in request order; JSON null is std::nullopt.
struct Param {
   std::string key;
   std::vector<std::optional<std::string>> values;
};
using Params = std::vector<Param>;

enum class Endpoint {
   AGGREGATED,
   DETAILS,
   NUCLEOTIDE_MUTATIONS,
   AMINO_ACID_MUTATIONS,
   NUCLEOTIDE_INSERTIONS,
   AMINO_ACID_INSERTIONS,
   ALIGNED_NUCLEOTIDE_SEQUENCES,
   UNALIGNED_NUCLEOTIDE_SEQUENCES,
   ALIGNED_AMINO_ACID_SEQUENCES,
};

bool isSequencesEndpoint(Endpoint endpoint);

enum class SequencesFormat { FASTA, JSON, NDJSON };

/// What the request carries outside its parameters.
struct RequestContext {
   std::optional<std::string> route_sequence;  // `/sample/<endpoint>/<segment or gene>`
   std::string accept;                          // Accept header
};

struct OrderBy {
   std::string field;
   bool descending = false;
};

struct LapisRequest {
   Endpoint endpoint;
   std::string filter;                    // SaneQL predicate
   std::vector<std::string> fields;       // as requested (canonical names)
   std::vector<OrderBy> order_by;         // as requested
   std::optional<int> limit;
   std::optional<int> offset;
   std::optional<double> min_proportion;  // mutations only
   std::string data_format;               // lowercased dataFormat, "" if absent
   std::string compression;               // lowercased compression property, "" if absent
   bool download_as_file = false;
   std::string download_file_basename;    // "" if absent
   // sequence endpoints only
   std::vector<std::string> sequence_names;  // segments or genes, without `unaligned_` prefix
   std::string fasta_header_template;
   std::vector<std::string> header_fields;   // metadata fields used by the template
   SequencesFormat sequences_format = SequencesFormat::FASTA;
};

/// The `/sample/<name>` path segment of an endpoint.
std::string endpointName(Endpoint endpoint);

LapisRequest parseRequest(
   Endpoint endpoint,
   const Params& params,
   const LapisSchema& schema,
   const RequestContext& context = {}
);

/// The RhyDB column of a sequence (`unaligned_<segment>` for unaligned nucleotide sequences).
std::string sequenceColumn(Endpoint endpoint, const std::string& sequence_name);

std::string toSaneQl(const LapisRequest& request, const LapisSchema& schema);

/// Exposed for tests.
std::string quoteIdentifier(std::string_view name);
std::string quoteString(std::string_view value);
std::string renderFloat(double value);

/// A `{name}` placeholder in a FASTA header template, at text[offset, offset + length).
struct Placeholder {
   size_t offset;
   size_t length;
   std::string name;
};

std::vector<Placeholder> fastaPlaceholders(std::string_view text);

}  // namespace rhydb_app::lapis
