#include "rhydb/query_engine/exec_node/ndjson_sink.h"

#include <gtest/gtest.h>

#include <sstream>

#include <arrow/api.h>
#include <arrow/compute/exec.h>

namespace {

using rhydb::query_engine::exec_node::NdjsonSink;

arrow::Result<std::shared_ptr<arrow::Array>> makeInt32Array() {
   arrow::Int32Builder builder;
   ARROW_RETURN_NOT_OK(builder.AppendValues({1, 2}));
   return builder.Finish();
}

arrow::Result<std::shared_ptr<arrow::Array>> makeUint8Array() {
   arrow::UInt8Builder builder;
   ARROW_RETURN_NOT_OK(builder.AppendValues({3, 4}));
   return builder.Finish();
}

}  // namespace

TEST(NdjsonSink, writesSupportedColumnsAsJsonLines) {
   const auto schema = arrow::schema({arrow::field("a", arrow::int32())});
   const auto int32_array = makeInt32Array().ValueOrDie();
   std::ostringstream output;
   NdjsonSink sink(&output, schema);

   const auto status = sink.writeBatch(arrow::compute::ExecBatch({arrow::Datum(int32_array)}, 2));

   ASSERT_TRUE(status.ok()) << status.ToString();
   EXPECT_EQ(output.str(), "{\"a\":1}\n{\"a\":2}\n");
}

TEST(NdjsonSink, returnsErrorAndWritesNothingForUnsupportedColumnType) {
   const auto schema = arrow::schema({
      arrow::field("a", arrow::int32()),
      arrow::field("b", arrow::uint8()),
   });
   const auto int32_array = makeInt32Array().ValueOrDie();
   const auto uint8_array = makeUint8Array().ValueOrDie();
   std::ostringstream output;
   NdjsonSink sink(&output, schema);

   const auto status = sink.writeBatch(
      arrow::compute::ExecBatch({arrow::Datum(int32_array), arrow::Datum(uint8_array)}, 2)
   );

   EXPECT_TRUE(status.IsNotImplemented()) << status.ToString();
   EXPECT_TRUE(output.str().empty()) << output.str();
}
