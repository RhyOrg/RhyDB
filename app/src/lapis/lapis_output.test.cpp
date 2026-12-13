#include "lapis/lapis_output.h"

#include <sstream>
#include <string>
#include <vector>

#include <Poco/DeflatingStream.h>
#include <Poco/InflatingStream.h>
#include <Poco/StreamCopier.h>
#include <gtest/gtest.h>
#include <zstd.h>

using rhydb_app::lapis::Encoding;
using rhydb_app::lapis::EncodingStream;
using rhydb_app::lapis::Endpoint;
using rhydb_app::lapis::LapisRequest;
using rhydb_app::lapis::LapisSchema;
using rhydb_app::lapis::LapisWriter;
using rhydb_app::lapis::OutputFormat;
using rhydb_app::lapis::ResponseInfo;
using rhydb_app::lapis::SequencesFormat;
using Json = nlohmann::ordered_json;

namespace {

const ResponseInfo INFO{
   .data_version = "1",
   .request_id = "id",
   .request_info = "at",
   .rhydb_version = "v"
};

std::string render(
   const LapisRequest& request,
   const LapisSchema& schema,
   const std::vector<Json>& rows,
   const std::string& accept = "",
   Encoding encoding = Encoding::NONE
) {
   const auto format = rhydb_app::lapis::chooseOutput(request, accept);
   std::ostringstream out;
   EncodingStream body{out, encoding};
   LapisWriter writer{request, schema, format, body};
   for (const auto& row : rows) {
      writer.writeRow(row);
   }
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
   ZSTD_inBuffer in{input.data(), input.size(), 0};
   while (in.pos < in.size) {
      ZSTD_outBuffer out{chunk.data(), chunk.size(), 0};
      EXPECT_EQ(ZSTD_isError(ZSTD_decompressStream(context.get(), &out, &in)), 0);
      output.append(chunk.data(), out.pos);
   }
   return output;
}

LapisSchema schema(size_t segments = 1) {
   LapisSchema result;
   result.metadata = {
      {"primaryKey", rhydb_app::lapis::FieldType::STRING}, {"age", rhydb_app::lapis::FieldType::INT}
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
      .endpoint = Endpoint::DETAILS, .fields = {"a", "b"}, .data_format = "csv"
   };
   const std::vector<Json> rows = {
      Json{{"a", "x,y"}, {"b", nullptr}},
      Json{{"a", ""}, {"b", "#c"}},
      Json{{"a", "q\""}, {"b", 1}},
   };
   EXPECT_EQ(render(request, schema(), rows), "a,b\n\"x,y\",\n\"\",\"#c\"\n\"q\"\"\",1\n");
   LapisRequest escaped{
      .endpoint = Endpoint::DETAILS, .fields = {"a"}, .data_format = "tsv-escaped"
   };
   EXPECT_EQ(render(escaped, schema(), {Json{{"a", "x\ty\nz"}}}), "a\nx\\ty\\nz\n");
   const LapisRequest no_headers{.endpoint = Endpoint::DETAILS, .fields = {"a"}};
   EXPECT_EQ(render(no_headers, schema(), {Json{{"a", 1}}}, "text/csv;headers=false"), "1\n");
}

TEST(LapisOutput, fastaHeaderTemplate) {
   const Json row{{"primaryKey", "k1"}, {"country", nullptr}, {"S", "MFV"}};
   EXPECT_EQ(
      rhydb_app::lapis::fillFastaHeader("{primaryKey}|{Country}|{.gene}", row, "S"), "k1||S"
   );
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
   const std::vector<Json> rows = {Json{
      {"mutationFrom", "A"},
      {"position", 12},
      {"mutationTo", "T"},
      {"sequenceName", "main"},
      {"count", 3},
      {"coverage", 4},
      {"proportion", 0.75},
   }};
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
      {LapisRequest{
          .endpoint = Endpoint::ALIGNED_NUCLEOTIDE_SEQUENCES,
          .sequence_names = {"main"},
          .fasta_header_template = "{primaryKey}",
       },
       ""},
   };
   std::vector<Json> rows;
   for (int i = 0; i < 2000; ++i) {
      rows.push_back(
         Json{
            {"primaryKey", "key" + std::to_string(i)},
            {"age", i},
            {"main", std::string(i % 97, 'A')}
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
