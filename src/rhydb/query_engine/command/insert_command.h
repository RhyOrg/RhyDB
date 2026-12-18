#pragma once

#include <memory>
#include <string_view>

#include "rhydb/config/runtime_config.h"
#include "rhydb/query_engine/command/write_command.h"
#include "rhydb/query_engine/operators/query_node.h"
#include "rhydb/storage/table.h"

namespace rhydb {
class Database;
}

namespace rhydb::query_engine::command {

/// `<query>.insertInto(<table>)`: runs the wrapped source query and inserts its result rows
/// into the target table. The source query's output columns are matched to the target's columns by
/// name.
class InsertCommand : public WriteCommand {
   operators::QueryNodePtr source_query_;
   std::shared_ptr<storage::Table> target_table_;

  public:
   InsertCommand(
      operators::QueryNodePtr source_query,
      std::shared_ptr<storage::Table> target_table
   );

   [[nodiscard]] arrow::Result<std::shared_ptr<arrow::Table>> execute(
      Database& database,
      const config::QueryOptions& query_options,
      std::string_view request_id
   ) override;
};

}  // namespace rhydb::query_engine::command
