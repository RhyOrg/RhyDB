#include <chrono>
#include <cmath>
#include <functional>
#include <limits>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

#include <arrow/api.h>
#include <arrow/compute/exec.h>
#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include <rhydb/query_engine/exec_node/ndjson_sink.h>

#include "lapis/lapis_output.h"

using rhydb_app::lapis::Endpoint;
using rhydb_app::lapis::LapisRequest;
using rhydb_app::lapis::LapisSchema;
using rhydb_app::lapis::LapisWriter;
using rhydb_app::lapis::SequencesFormat;
using Json = nlohmann::ordered_json;

namespace {

/// Splits NDJSON into parsed rows, as the shim read RhyDB's results before writing batches.
class NdjsonLines : public std::streambuf {
   std::string partial;

  public:
   std::vector<Json> rows;

  protected:
   std::streamsize xsputn(const char* data, std::streamsize count) override {
      for (std::streamsize i = 0; i < count; ++i) {
         if (data[i] == '\n') {
            rows.push_back(Json::parse(partial));
            partial.clear();
         } else {
            partial += data[i];
         }
      }
      return count;
   }

   int_type overflow(int_type character) override {
      const char as_char = traits_type::to_char_type(character);
      return xsputn(&as_char, 1) == 1 ? character : traits_type::eof();
   }
};

template <typename Builder, typename Value>
std::shared_ptr<arrow::Array> column(
   const std::shared_ptr<arrow::DataType>& type,
   const std::vector<std::optional<Value>>& values
) {
   Builder builder(type, arrow::default_memory_pool());
   for (const auto& value : values) {
      EXPECT_TRUE((value ? builder.Append(*value) : builder.AppendNull()).ok());
   }
   return builder.Finish().ValueOrDie();
}

struct Table {
   std::shared_ptr<arrow::Schema> schema;
   arrow::compute::ExecBatch batch;
};

Table table(std::vector<std::pair<std::string, std::shared_ptr<arrow::Array>>> columns) {
   arrow::FieldVector fields;
   std::vector<arrow::Datum> values;
   for (auto& [name, array] : columns) {
      fields.push_back(arrow::field(name, array->type()));
      values.emplace_back(std::move(array));
   }
   const auto length = values.front().length();
   return {
      .schema = arrow::schema(fields),
      .batch = arrow::compute::ExecBatch(std::move(values), length),
   };
}

const std::vector<std::optional<std::string>> NASTY_STRINGS = {
   "plain",
   "a,b",
   "tab\there",
   "new\nline",
   "quote\"d",
   "#hash",
   "trailing ",
   "",
   std::nullopt,
   "gr\xc3\xbc\xc3\x9f",
   "control\x01",
   "back\\slash",
   " leading",
   "cr\r",
};

Table metadata() {
   const auto rows = NASTY_STRINGS.size();
   std::vector<std::optional<int32_t>> ints;
   std::vector<std::optional<int64_t>> longs;
   std::vector<std::optional<double>> doubles;
   std::vector<std::optional<float>> floats;
   std::vector<std::optional<int32_t>> dates;
   std::vector<std::optional<bool>> bools;
   std::vector<std::optional<std::string>> binaries;
   std::vector<std::optional<std::string>> keys;
   const std::vector<double> double_values = {
      0.1,
      5.0,
      1e20,
      -0.0,
      1.0 / 3,
      std::nan(""),
      123456789.125,
      1e-7,
      -2.5,
   };
   for (size_t i = 0; i < rows; ++i) {
      keys.emplace_back("key" + std::to_string(i));
      ints.push_back(i % 5 == 4 ? std::nullopt : std::optional<int32_t>(static_cast<int>(i) - 3));
      longs.emplace_back(i % 2 == 0 ? std::numeric_limits<int64_t>::max() : -7);
      doubles.push_back(
         i % 7 == 6 ? std::nullopt : std::optional<double>(double_values[i % double_values.size()])
      );
      floats.emplace_back(static_cast<float>(i) / 10);
      dates.push_back(i % 6 == 5 ? std::nullopt : std::optional<int32_t>(19000 + i));
      bools.push_back(i % 3 == 2 ? std::nullopt : std::optional<bool>(i % 2 == 0));
      binaries.push_back(
         i % 4 == 3 ? std::nullopt : std::optional<std::string>("\x01\xff" + std::to_string(i))
      );
   }
   return table({
      {"primaryKey", column<arrow::LargeStringBuilder>(arrow::large_utf8(), keys)},
      {"text", column<arrow::LargeStringBuilder>(arrow::large_utf8(), NASTY_STRINGS)},
      {"int", column<arrow::Int32Builder>(arrow::int32(), ints)},
      {"long", column<arrow::Int64Builder>(arrow::int64(), longs)},
      {"double", column<arrow::DoubleBuilder>(arrow::float64(), doubles)},
      {"float", column<arrow::FloatBuilder>(arrow::float32(), floats)},
      {"date", column<arrow::Date32Builder>(arrow::date32(), dates)},
      {"flag", column<arrow::BooleanBuilder>(arrow::boolean(), bools)},
      {"blob", column<arrow::LargeBinaryBuilder>(arrow::large_binary(), binaries)},
   });
}

Table sequences(const std::string& prefix) {
   using Strings = std::vector<std::optional<std::string>>;
   return table({
      {
         "primaryKey",
         column<arrow::LargeStringBuilder>(arrow::large_utf8(), Strings{"a\"b", std::nullopt, "k"}),
      },
      {
         prefix + "L",
         column<arrow::LargeStringBuilder>(
            arrow::large_utf8(), Strings{"AC", std::nullopt, std::nullopt}
         ),
      },
      {
         prefix + "S",
         column<arrow::LargeStringBuilder>(arrow::large_utf8(), Strings{std::nullopt, "GG", "T"}),
      },
   });
}

Table mutations() {
   return table({
      {
         "mutationFrom",
         column<arrow::LargeStringBuilder>(
            arrow::large_utf8(), std::vector<std::optional<std::string>>{"A", "C"}
         ),
      },
      {
         "position",
         column<arrow::Int32Builder>(arrow::int32(), std::vector<std::optional<int32_t>>{12, 7}),
      },
      {
         "mutationTo",
         column<arrow::LargeStringBuilder>(
            arrow::large_utf8(), std::vector<std::optional<std::string>>{"T", "-"}
         ),
      },
      {
         "sequenceName",
         column<arrow::LargeStringBuilder>(
            arrow::large_utf8(), std::vector<std::optional<std::string>>{"L", "S"}
         ),
      },
      {
         "count",
         column<arrow::Int64Builder>(arrow::int64(), std::vector<std::optional<int64_t>>{3, 1}),
      },
      {
         "coverage",
         column<arrow::Int64Builder>(arrow::int64(), std::vector<std::optional<int64_t>>{4, 3}),
      },
      {
         "proportion",
         column<arrow::DoubleBuilder>(
            arrow::float64(), std::vector<std::optional<double>>{0.75, 1.0 / 3}
         ),
      },
   });
}

LapisSchema lapisSchema(const Table& data) {
   LapisSchema schema;
   for (const auto& field : data.schema->fields()) {
      schema.metadata.push_back(
         {.name = field->name(), .type = rhydb_app::lapis::FieldType::STRING}
      );
   }
   schema.nucleotide_sequences = {"L", "S"};
   schema.genes = {"S"};
   return schema;
}

/// What the writer makes of the rows that NdjsonSink writes for the batch.
std::string viaRows(const LapisRequest& request, const std::string& accept, const Table& data) {
   NdjsonLines lines;
   std::ostream ndjson{&lines};
   rhydb::query_engine::exec_node::NdjsonSink sink{&ndjson, data.schema};
   EXPECT_TRUE(sink.writeBatch(data.batch).ok());
   const auto schema = lapisSchema(data);
   std::ostringstream out;
   LapisWriter writer{request, schema, rhydb_app::lapis::chooseOutput(request, accept), out};
   for (auto& row : lines.rows) {
      writer.writeRow(std::move(row));
   }
   writer.finish();
   return out.str();
}

std::string viaBatches(
   const LapisRequest& request,
   const std::string& accept,
   const Table& data,
   int batches = 1
) {
   const auto schema = lapisSchema(data);
   std::ostringstream out;
   LapisWriter writer{request, schema, rhydb_app::lapis::chooseOutput(request, accept), out};
   for (int i = 0; i < batches; ++i) {
      EXPECT_TRUE(writer.writeBatch(data.batch, *data.schema).ok());
   }
   writer.finish();
   return out.str();
}

}  // namespace

TEST(LapisBatchOutput, metadataEqualsTheRowPathInEveryFormat) {
   const auto data = metadata();
   const std::vector<std::pair<LapisRequest, std::string>> cases = {
      {LapisRequest{.endpoint = Endpoint::DETAILS}, ""},
      {LapisRequest{.endpoint = Endpoint::DETAILS, .download_as_file = true}, ""},
      {LapisRequest{.endpoint = Endpoint::DETAILS, .data_format = "csv"}, ""},
      {LapisRequest{.endpoint = Endpoint::DETAILS, .data_format = "csv-without-headers"}, ""},
      {LapisRequest{.endpoint = Endpoint::DETAILS, .data_format = "tsv"}, ""},
      {LapisRequest{.endpoint = Endpoint::DETAILS, .data_format = "tsv-escaped"}, ""},
      {LapisRequest{.endpoint = Endpoint::DETAILS}, "text/tab-separated-values;headers=false"},
      // Requested fields in another order than the result's, and one the result lacks
      {
         LapisRequest{
            .endpoint = Endpoint::DETAILS,
            .fields = {"date", "text", "missing", "primaryKey"},
            .data_format = "csv",
         },
         "",
      },
      {LapisRequest{.endpoint = Endpoint::AGGREGATED, .fields = {"text", "int"}}, "text/csv"},
      {LapisRequest{.endpoint = Endpoint::AGGREGATED, .fields = {"text", "int"}}, ""},
   };
   for (const auto& [request, accept] : cases) {
      const auto expected = viaRows(request, accept, data);
      ASSERT_FALSE(expected.empty());
      EXPECT_EQ(viaBatches(request, accept, data), expected) << request.data_format << accept;
   }
}

TEST(LapisBatchOutput, sequencesInEveryFormat) {
   const std::string records =
      R"({"primaryKey":"a\"b","L":"AC","S":null},{"primaryKey":null,"L":null,"S":"GG"},)"
      R"({"primaryKey":"k","L":null,"S":"T"})";
   const std::string lines =
      "{\"primaryKey\":\"a\\\"b\",\"L\":\"AC\",\"S\":null}\n"
      "{\"primaryKey\":null,\"L\":null,\"S\":\"GG\"}\n"
      "{\"primaryKey\":\"k\",\"L\":null,\"S\":\"T\"}\n";
   const std::string fasta = ">a\"b|L|\nAC\n>|S|\nGG\n>k|S|\nT\n";
   for (const auto endpoint :
        {Endpoint::ALIGNED_NUCLEOTIDE_SEQUENCES, Endpoint::UNALIGNED_NUCLEOTIDE_SEQUENCES}) {
      const auto data =
         sequences(endpoint == Endpoint::UNALIGNED_NUCLEOTIDE_SEQUENCES ? "unaligned_" : "");
      LapisRequest request{
         .endpoint = endpoint,
         .sequence_names = {"S", "L"},
         .fasta_header_template = "{PRIMARYKEY}|{.segment}|{unknown}",
      };
      // Two batches, to cover the separators between them
      EXPECT_EQ(viaBatches(request, "", data, 2), fasta + fasta);
      request.sequences_format = SequencesFormat::JSON;
      const std::string array =
         std::string{"["}.append(records).append(",").append(records).append("]");
      EXPECT_EQ(viaBatches(request, "", data, 2), array);
      request.sequences_format = SequencesFormat::NDJSON;
      EXPECT_EQ(viaBatches(request, "", data, 2), lines + lines);
   }
}

TEST(LapisBatchOutput, datesEqualTheRowPath) {
   // 1970-01-01, 1969-12-31, 2000-02-29, 1900-02-28, 0001-01-01, 0000-01-01, year -1, 9999-12-31,
   // 10000-01-01
   const std::vector<std::optional<int32_t>> days = {
      0,
      -1,
      11016,
      -25509,
      -719162,
      -719528,
      -719529,
      2932896,
      2932897,
      std::nullopt,
   };
   const auto data = table({{"date", column<arrow::Date32Builder>(arrow::date32(), days)}});
   for (const std::string data_format : {"", "tsv"}) {
      const LapisRequest request{.endpoint = Endpoint::DETAILS, .data_format = data_format};
      EXPECT_EQ(viaBatches(request, "", data), viaRows(request, "", data));
   }
}

TEST(LapisBatchOutput, mutationsAreAssembledAsInTheRowPath) {
   const auto data = mutations();
   for (const auto endpoint : {Endpoint::NUCLEOTIDE_MUTATIONS, Endpoint::AMINO_ACID_MUTATIONS}) {
      for (const std::string data_format : {"", "tsv"}) {
         const LapisRequest request{.endpoint = endpoint, .data_format = data_format};
         EXPECT_EQ(viaBatches(request, "", data), viaRows(request, "", data));
      }
   }
}

TEST(LapisBatchOutput, unsupportedColumnTypesAreAnError) {
   const auto data = table({
      {
         "small",
         column<arrow::Int16Builder>(arrow::int16(), std::vector<std::optional<int16_t>>{1}),
      },
   });
   const LapisRequest request{.endpoint = Endpoint::DETAILS};
   const auto schema = lapisSchema(data);
   std::ostringstream out;
   LapisWriter writer{request, schema, rhydb_app::lapis::chooseOutput(request, ""), out};
   EXPECT_FALSE(writer.writeBatch(data.batch, *data.schema).ok());
}

#ifdef __has_feature
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer)
#define LAPIS_TEST_SANITIZED
#endif
#endif
#if defined(NDEBUG) && !defined(__SANITIZE_ADDRESS__) && !defined(__SANITIZE_THREAD__) && \
   !defined(LAPIS_TEST_SANITIZED)
/// A floor far below what a Release build reaches, to catch a return to per-row JSON round trips
/// (which ran at ~20 MB/s for metadata tables like this one).
TEST(LapisBatchOutput, writesDelimitedMetadataFast) {
   const size_t rows = 20000;
   std::vector<std::pair<std::string, std::shared_ptr<arrow::Array>>> columns;
   for (int i = 0; i < 100; ++i) {
      std::vector<std::optional<std::string>> values;
      for (size_t row = 0; row < rows; ++row) {
         values.emplace_back("value-" + std::to_string((row * 31 + static_cast<size_t>(i)) % 9973));
      }
      columns.emplace_back(
         "field" + std::to_string(i), column<arrow::LargeStringBuilder>(arrow::large_utf8(), values)
      );
   }
   const auto data = table(std::move(columns));
   const auto schema = lapisSchema(data);
   const LapisRequest request{.endpoint = Endpoint::DETAILS, .data_format = "tsv"};
   std::ostringstream out;
   LapisWriter writer{request, schema, rhydb_app::lapis::chooseOutput(request, ""), out};
   const auto start = std::chrono::steady_clock::now();
   ASSERT_TRUE(writer.writeBatch(data.batch, *data.schema).ok());
   writer.finish();
   const std::chrono::duration<double> seconds = std::chrono::steady_clock::now() - start;
   const double megabytes_per_second = static_cast<double>(out.tellp()) / 1e6 / seconds.count();
   EXPECT_GT(megabytes_per_second, 200) << out.tellp() << " bytes in " << seconds.count() << " s";
}
#endif
