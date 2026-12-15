#include "lapis/lapis_output.h"

#include <algorithm>
#include <chrono>
#include <future>
#include <ios>
#include <sstream>
#include <string>
#include <thread>
#include <tuple>
#include <vector>

#include <Poco/DeflatingStream.h>
#include <Poco/InflatingStream.h>
#include <Poco/Net/HTTPMessage.h>
#include <Poco/StreamCopier.h>
#include <arrow/api.h>
#include <arrow/compute/exec.h>
#include <gtest/gtest.h>
#include <zstd.h>

#include "lapis/lapis_cache.h"
#include "manual_poco_mocks.test.h"
#include "response_body_stream.h"

using rhydb_app::lapis::Encoding;
using rhydb_app::lapis::EncodingStream;
using rhydb_app::lapis::Endpoint;
using rhydb_app::lapis::LapisRequest;
using rhydb_app::lapis::LapisSchema;
using rhydb_app::lapis::LapisWriter;
using rhydb_app::lapis::ResponseInfo;
using rhydb_app::lapis::SequencesFormat;
using Json = nlohmann::ordered_json;

namespace {

const ResponseInfo INFO{
   .data_version = "1",
   .request_id = "id",
   .request_info = "at",
   .rhydb_version = "v",
};

/// The rows as one Arrow batch: columns from the first row's keys, typed by their values.
std::pair<std::shared_ptr<arrow::Schema>, arrow::compute::ExecBatch> batchOf(
   const std::vector<Json>& rows
) {
   arrow::FieldVector fields;
   std::vector<arrow::Datum> columns;
   for (const auto& [key, ignored] : rows.front().items()) {
      Json::value_t type = Json::value_t::null;
      for (const auto& row : rows) {
         if (!row.at(key).is_null()) {
            type = row.at(key).type();
         }
      }
      std::shared_ptr<arrow::Array> array;
      auto build = [&](auto builder, auto append) {
         for (const auto& row : rows) {
            const auto& value = row.at(key);
            EXPECT_TRUE((value.is_null() ? builder.AppendNull() : append(builder, value)).ok());
         }
         array = builder.Finish().ValueOrDie();
      };
      switch (type) {
         case Json::value_t::number_integer:
         case Json::value_t::number_unsigned:
            build(arrow::Int64Builder{}, [](auto& builder, const Json& value) {
               return builder.Append(value.get<int64_t>());
            });
            break;
         case Json::value_t::number_float:
            build(arrow::DoubleBuilder{}, [](auto& builder, const Json& value) {
               return builder.Append(value.get<double>());
            });
            break;
         default:
            build(arrow::LargeStringBuilder{}, [](auto& builder, const Json& value) {
               return builder.Append(value.get<std::string>());
            });
            break;
      }
      fields.push_back(arrow::field(key, array->type()));
      columns.emplace_back(array);
   }
   const auto length = static_cast<int64_t>(rows.size());
   return {arrow::schema(fields), arrow::compute::ExecBatch(std::move(columns), length)};
}

/// Writes rows as the handler does, as one batch.
void writeRows(LapisWriter& writer, const std::vector<Json>& rows) {
   if (!rows.empty()) {
      const auto [schema, batch] = batchOf(rows);
      EXPECT_TRUE(writer.writeBatch(batch, *schema).ok());
   }
}

std::string render(
   const LapisRequest& request,
   const LapisSchema& schema,
   const std::vector<Json>& rows,
   const std::string& accept = "",
   Encoding encoding = Encoding::NONE
) {
   const auto format = rhydb_app::lapis::chooseOutput(request, accept);
   std::ostringstream out;
   // Without timed flushes, so that the bytes do not depend on timing
   EncodingStream body{out, encoding, std::nullopt};
   LapisWriter writer{request, schema, format, body};
   writeRows(writer, rows);
   writer.finish();
   body << rhydb_app::lapis::responseSuffix(format, INFO);
   body.finish();
   return out.str();
}

std::string gzip(const std::string& input) {
   std::ostringstream output;
   Poco::DeflatingOutputStream deflater(output, Poco::DeflatingStreamBuf::STREAM_GZIP);
   deflater << input;
   deflater.close();
   return output.str();
}

std::string gunzip(const std::string& input) {
   std::istringstream compressed(input);
   Poco::InflatingInputStream inflater(compressed, Poco::InflatingStreamBuf::STREAM_GZIP);
   std::string output;
   Poco::StreamCopier::copyToString(inflater, output);
   return output;
}

std::string zstd(const std::string& input) {
   std::string output(ZSTD_compressBound(input.size()), '\0');
   output.resize(ZSTD_compress(output.data(), output.size(), input.data(), input.size(), 3));
   return output;
}

std::string unzstd(const std::string& input) {
   std::unique_ptr<ZSTD_DCtx, size_t (*)(ZSTD_DCtx*)> context{ZSTD_createDCtx(), ZSTD_freeDCtx};
   std::string output;
   std::string chunk(ZSTD_DStreamOutSize(), '\0');
   ZSTD_inBuffer input_buffer{.src = input.data(), .size = input.size(), .pos = 0};
   while (input_buffer.pos < input_buffer.size) {
      ZSTD_outBuffer out{.dst = chunk.data(), .size = chunk.size(), .pos = 0};
      EXPECT_EQ(ZSTD_isError(ZSTD_decompressStream(context.get(), &out, &input_buffer)), 0);
      output.append(chunk.data(), out.pos);
   }
   return output;
}

LapisSchema schema(size_t segments = 1) {
   LapisSchema result;
   result.metadata = {
      {.name = "primaryKey", .type = rhydb_app::lapis::FieldType::STRING},
      {.name = "age", .type = rhydb_app::lapis::FieldType::INT},
   };
   result.nucleotide_sequences =
      segments == 1 ? std::vector<std::string>{"main"} : std::vector<std::string>{"L", "S"};
   result.genes = {"S"};
   return result;
}

const std::vector<Json> DETAILS_ROWS = {
   Json{{"primaryKey", "k1"}, {"age", 5}},
   Json{{"primaryKey", "a,b"}, {"age", nullptr}},
   Json{{"primaryKey", "x\ty\nz"}, {"age", 7}},
};

}  // namespace

TEST(LapisOutput, csvQuotesLikeCommonsCsv) {
   const LapisRequest request{
      .endpoint = Endpoint::DETAILS,
      .fields = {"a", "b"},
      .data_format = "csv",
   };
   const std::vector<Json> rows = {
      Json{{"a", "x,y"}, {"b", nullptr}},
      Json{{"a", ""}, {"b", "#c"}},
      Json{{"a", "q\""}, {"b", "1"}},
   };
   EXPECT_EQ(render(request, schema(), rows), "a,b\n\"x,y\",\n\"\",\"#c\"\n\"q\"\"\",1\n");
   LapisRequest escaped{
      .endpoint = Endpoint::DETAILS,
      .fields = {"a"},
      .data_format = "tsv-escaped",
   };
   EXPECT_EQ(render(escaped, schema(), {Json{{"a", "x\ty\nz"}}}), "a\nx\\ty\\nz\n");
   const LapisRequest no_headers{.endpoint = Endpoint::DETAILS, .fields = {"a"}};
   EXPECT_EQ(render(no_headers, schema(), {Json{{"a", 1}}}, "text/csv;headers=false"), "1\n");
}

TEST(LapisOutput, fastaHeaderTemplate) {
   const LapisRequest request{
      .endpoint = Endpoint::ALIGNED_AMINO_ACID_SEQUENCES,
      .sequence_names = {"S"},
      .fasta_header_template = "{primaryKey}|{Country}|{.gene}|{unknown}{PRIMARYKEY}",
   };
   const std::vector<Json> rows = {Json{{"primaryKey", "k1"}, {"country", nullptr}, {"S", "MFV"}}};
   EXPECT_EQ(render(request, schema(), rows), ">k1||S|k1\nMFV\n");
}

TEST(LapisOutput, jsonTablesSpliceTheInfoAfterTheData) {
   const LapisRequest request{.endpoint = Endpoint::DETAILS};
   EXPECT_EQ(
      render(request, schema(), DETAILS_ROWS),
      R"({"data":[{"primaryKey":"k1","age":5},{"primaryKey":"a,b","age":null},)"
      R"({"primaryKey":"x\ty\nz","age":7}],"info":)" +
         rhydb_app::lapis::infoJson(INFO) + "}"
   );
   const LapisRequest download{.endpoint = Endpoint::DETAILS, .download_as_file = true};
   EXPECT_EQ(render(download, schema(), {}), "[]");
}

TEST(LapisOutput, mutationsAndInsertionsAreAssembledPerRow) {
   const LapisRequest mutations{.endpoint = Endpoint::NUCLEOTIDE_MUTATIONS, .data_format = "tsv"};
   const std::vector<Json> rows = {
      Json{
         {"mutationFrom", "A"},
         {"position", 12},
         {"mutationTo", "T"},
         {"sequenceName", "main"},
         {"count", 3},
         {"coverage", 4},
         {"proportion", 0.75},
      },
   };
   EXPECT_EQ(
      render(mutations, schema(), rows),
      "mutation\tcount\tcoverage\tproportion\tsequenceName\tmutationFrom\tmutationTo\tposition\n"
      "A12T\t3\t4\t0.75\t\tA\tT\t12\n"
   );
   const LapisRequest insertions{.endpoint = Endpoint::AMINO_ACID_INSERTIONS};
   EXPECT_EQ(
      render(
         insertions,
         schema(),
         {Json{{"position", 5}, {"insertedSymbols", "KL"}, {"sequenceName", "S"}, {"count", 2}}}
      ),
      R"({"data":[{"insertion":"ins_S:5:KL","count":2,"insertedSymbols":"KL","position":5,"sequenceName":"S"}],"info":)" +
         rhydb_app::lapis::infoJson(INFO) + "}"
   );
}

TEST(LapisOutput, sequenceFormats) {
   LapisRequest request{
      .endpoint = Endpoint::UNALIGNED_NUCLEOTIDE_SEQUENCES,
      .sequence_names = {"L", "S"},
      .fasta_header_template = "{primaryKey}|{.segment}",
   };
   const std::vector<Json> rows = {
      Json{{"primaryKey", "k1"}, {"unaligned_L", "ACGT"}, {"unaligned_S", nullptr}},
      Json{{"primaryKey", "k2"}, {"unaligned_L", "GG"}, {"unaligned_S", "TT"}},
   };
   EXPECT_EQ(render(request, schema(2), rows), ">k1|L\nACGT\n>k2|L\nGG\n>k2|S\nTT\n");
   request.sequences_format = SequencesFormat::JSON;
   EXPECT_EQ(
      render(request, schema(2), rows),
      R"([{"primaryKey":"k1","L":"ACGT","S":null},{"primaryKey":"k2","L":"GG","S":"TT"}])"
   );
   request.sequences_format = SequencesFormat::NDJSON;
   EXPECT_EQ(
      render(request, schema(2), rows),
      "{\"primaryKey\":\"k1\",\"L\":\"ACGT\",\"S\":null}\n{\"primaryKey\":\"k2\",\"L\":\"GG\","
      "\"S\":\"TT\"}\n"
   );
}

TEST(LapisOutput, unsupportedDataFormatIsNotAcceptable) {
   const LapisRequest request{.endpoint = Endpoint::DETAILS, .data_format = "xml"};
   EXPECT_THROW(rhydb_app::lapis::chooseOutput(request, ""), rhydb_app::lapis::LapisNotAcceptable);
}

/// The encoded body equals what compressing the whole body at once gives, as before streaming.
TEST(LapisOutput, encodedBodiesEqualOneShotCompression) {
   const std::vector<std::pair<LapisRequest, std::string>> cases = {
      {LapisRequest{.endpoint = Endpoint::DETAILS}, ""},
      {LapisRequest{.endpoint = Endpoint::DETAILS}, "text/csv"},
      {LapisRequest{.endpoint = Endpoint::DETAILS, .data_format = "tsv"}, ""},
      {LapisRequest{.endpoint = Endpoint::DETAILS, .download_as_file = true}, ""},
      {
         LapisRequest{
            .endpoint = Endpoint::ALIGNED_NUCLEOTIDE_SEQUENCES,
            .sequence_names = {"main"},
            .fasta_header_template = "{primaryKey}",
         },
         "",
      },
   };
   std::vector<Json> rows;
   rows.reserve(2000);
   for (int i = 0; i < 2000; ++i) {
      rows.push_back(
         Json{
            {"primaryKey", "key" + std::to_string(i)},
            {"age", i},
            {"main", std::string(i % 97, 'A')},
         }
      );
   }
   for (const auto& [request, accept] : cases) {
      const auto plain = render(request, schema(), rows, accept);
      ASSERT_GT(plain.size(), 1024);
      EXPECT_EQ(render(request, schema(), rows, accept, Encoding::GZIP), gzip(plain));
      EXPECT_EQ(render(request, schema(), rows, accept, Encoding::ZSTD), zstd(plain));
   }
}

TEST(LapisOutput, largeZstdBodiesAreCompressedAsAStream) {
   const LapisRequest request{
      .endpoint = Endpoint::ALIGNED_NUCLEOTIDE_SEQUENCES,
      .sequence_names = {"main"},
      .fasta_header_template = "{primaryKey}",
   };
   std::vector<Json> rows;
   rows.reserve(300);
   for (int i = 0; i < 300; ++i) {
      rows.push_back(
         Json{{"primaryKey", std::to_string(i)}, {"main", std::string(10000, "ACGT"[i % 4])}}
      );
   }
   const auto plain = render(request, schema(), rows);
   ASSERT_GT(plain.size(), EncodingStream::ZSTD_ONE_SHOT_LIMIT);
   const auto compressed = render(request, schema(), rows, "", Encoding::ZSTD);
   EXPECT_LT(compressed.size(), plain.size() / 10);
   EXPECT_EQ(unzstd(compressed), plain);
   EXPECT_EQ(gunzip(render(request, schema(), rows, "", Encoding::GZIP)), plain);
}

namespace {

struct StreamedBody {
   std::string body;
   bool chunked = false;
   int64_t content_length = -1;
   std::vector<size_t> sent_after_row;  // bytes on the network after each row
};

/// Sends rows through the writer, encoder and network stream as the handler does, one batch per
/// row with `pause` between them, and records how much reached the network after each row.
/// `flush_interval` is used for both streams' timed flushes.
StreamedBody sendThroughNetwork(
   const LapisRequest& lapis_request,
   const std::string& accept,
   Encoding encoding,
   const std::vector<Json>& rows,
   std::chrono::microseconds pause,
   std::chrono::milliseconds flush_interval = EncodingStream::DEFAULT_FLUSH_INTERVAL
) {
   rhydb_app::test::MockResponse response;
   rhydb_app::test::MockRequest request(response);
   request.setVersion(Poco::Net::HTTPMessage::HTTP_1_1);
   const auto format = rhydb_app::lapis::chooseOutput(lapis_request, accept);
   StreamedBody result;
   {
      rhydb_app::ResponseBodyStream network{request, response, size_t{1024} * 1024, flush_interval};
      EncodingStream body{network, encoding, flush_interval};
      LapisWriter writer{lapis_request, schema(), format, body};
      for (const auto& row : rows) {
         writeRows(writer, {row});
         std::this_thread::sleep_for(pause);
         result.sent_after_row.push_back(static_cast<size_t>(response.out_stream.tellp()));
      }
      writer.finish();
      body << rhydb_app::lapis::responseSuffix(format, INFO);
      body.finish();
      network.finish();
   }
   result.body = response.out_stream.str();
   result.chunked = response.getChunkedTransferEncoding();
   result.content_length = response.getContentLength64();
   return result;
}

std::string decode(const std::string& body, Encoding encoding) {
   switch (encoding) {
      case Encoding::GZIP:
         return gunzip(body);
      case Encoding::ZSTD:
         return unzstd(body);
      case Encoding::NONE:
         return body;
   }
   return body;
}

/// One request per output format.
std::vector<std::pair<LapisRequest, std::string>> formatCases() {
   const LapisRequest sequences{
      .endpoint = Endpoint::ALIGNED_NUCLEOTIDE_SEQUENCES,
      .sequence_names = {"main"},
      .fasta_header_template = "{primaryKey}",
   };
   auto sequences_json = sequences;
   sequences_json.sequences_format = SequencesFormat::JSON;
   auto sequences_ndjson = sequences;
   sequences_ndjson.sequences_format = SequencesFormat::NDJSON;
   return {
      {LapisRequest{.endpoint = Endpoint::DETAILS}, ""},
      {LapisRequest{.endpoint = Endpoint::DETAILS, .download_as_file = true}, ""},
      {LapisRequest{.endpoint = Endpoint::DETAILS, .data_format = "csv"}, ""},
      {LapisRequest{.endpoint = Endpoint::DETAILS, .data_format = "tsv"}, ""},
      {sequences, ""},
      {sequences_json, ""},
      {sequences_ndjson, ""},
   };
}

std::vector<Json> sequenceRows(int count, size_t length) {
   std::vector<Json> rows;
   rows.reserve(count);
   for (int i = 0; i < count; ++i) {
      rows.push_back(
         Json{
            {"primaryKey", "key" + std::to_string(i)},
            {"age", i},
            {"main", std::string(length, "ACGT"[i % 4])},
         }
      );
   }
   return rows;
}

std::string label(const LapisRequest& request, const std::string& accept, Encoding encoding) {
   return rhydb_app::lapis::chooseOutput(request, accept).extension + "/" +
          std::to_string(static_cast<int>(request.sequences_format)) + "/" +
          std::to_string(static_cast<int>(encoding));
}

}  // namespace

/// With flushes due at every write, each row reaches the network as soon as it is written, in
/// every format and encoding: neither the encoder nor the response buffer holds it back.
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
TEST(LapisStreaming, everyDueFlushReachesTheNetwork) {
   const auto rows = sequenceRows(20, 300);
   for (const auto& [request, accept] : formatCases()) {
      for (const auto encoding : {Encoding::NONE, Encoding::GZIP, Encoding::ZSTD}) {
         const auto result = sendThroughNetwork(
            request,
            accept,
            encoding,
            rows,
            std::chrono::microseconds{0},
            std::chrono::milliseconds{0}
         );
         size_t previous = 0;
         for (size_t i = 0; i < result.sent_after_row.size(); ++i) {
            EXPECT_GT(result.sent_after_row[i], previous)
               << label(request, accept, encoding) << " row " << i;
            previous = result.sent_after_row[i];
         }
         EXPECT_TRUE(result.chunked);
         EXPECT_EQ(decode(result.body, encoding), render(request, schema(), rows, accept))
            << label(request, accept, encoding);
      }
   }
}

/// With the default interval, a result whose rows come at least 1 ms apart is first sent by row 50
/// and then at least every 50 rows.
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
TEST(LapisStreaming, slowResultsAreSentAtTheDefaultInterval) {
   const int row_count = 120;
   const auto rows = sequenceRows(row_count, 300);
   std::vector<std::tuple<LapisRequest, std::string, Encoding, std::future<StreamedBody>>> runs;
   for (const auto& [request, accept] : formatCases()) {
      for (const auto encoding : {Encoding::NONE, Encoding::GZIP, Encoding::ZSTD}) {
         auto run = [&rows, request, accept, encoding] {
            return sendThroughNetwork(
               request, accept, encoding, rows, std::chrono::milliseconds{1}
            );
         };
         runs.emplace_back(request, accept, encoding, std::async(std::launch::async, run));
      }
   }
   for (auto& [request, accept, encoding, future] : runs) {
      const auto result = future.get();
      const auto first =
         std::ranges::find_if(result.sent_after_row, [](size_t sent) { return sent > 0; });
      ASSERT_NE(first, result.sent_after_row.end()) << label(request, accept, encoding);
      EXPECT_LE(first - result.sent_after_row.begin(), 50) << label(request, accept, encoding);
      size_t longest_quiet = 0;
      size_t quiet = 0;
      for (auto iter = first + 1; iter != result.sent_after_row.end(); ++iter) {
         quiet = *iter > *(iter - 1) ? 0 : quiet + 1;
         longest_quiet = std::max(longest_quiet, quiet);
      }
      EXPECT_LT(longest_quiet, 50) << label(request, accept, encoding);
   }
}

/// A result that is complete before the first flush is due is sent in one piece with
/// Content-Length.
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
TEST(LapisStreaming, resultsCompleteBeforeTheFirstFlushKeepContentLength) {
   const auto rows = sequenceRows(3, 10);
   for (const auto& [request, accept] : formatCases()) {
      for (const auto encoding : {Encoding::NONE, Encoding::GZIP, Encoding::ZSTD}) {
         const auto result = sendThroughNetwork(
            request, accept, encoding, rows, std::chrono::microseconds{0}, std::chrono::hours{1}
         );
         EXPECT_FALSE(result.chunked);
         EXPECT_EQ(result.content_length, static_cast<int64_t>(result.body.size()));
         EXPECT_EQ(decode(result.body, encoding), render(request, schema(), rows, accept));
         EXPECT_TRUE(std::ranges::all_of(result.sent_after_row, [](size_t sent) {
            return sent == 0;
         }));
      }
   }
}

/// A failed network write fails the writer and leaves no capture for the result cache.
TEST(LapisStreaming, aFailedWriteFailsTheWriterAndDropsTheCapture) {
   const LapisRequest request{.endpoint = Endpoint::DETAILS, .data_format = "tsv"};
   std::ostringstream sink;
   rhydb_app::lapis::CapturingStream capture{sink, size_t{1024} * 1024};
   LapisWriter writer{request, schema(), rhydb_app::lapis::chooseOutput(request, ""), capture};
   const auto [columns, batch] = batchOf(sequenceRows(3, 10));
   ASSERT_TRUE(writer.writeBatch(batch, *columns).ok());
   sink.setstate(std::ios::badbit);
   EXPECT_TRUE(writer.writeBatch(batch, *columns).IsIOError());
   EXPECT_FALSE(capture);
   EXPECT_EQ(capture.captured(), std::nullopt);
}
