#pragma once

#include <map>
#include <memory>
#include <utility>
#include <vector>

#include "rhydb/common/aa_symbols.h"
#include "rhydb/common/nucleotide_symbols.h"
#include "rhydb/schema/database_schema.h"
#include "rhydb/storage/column/column_metadata.h"
#include "rhydb/storage/column/sequence_column.h"
#include "rhydb/storage/column/string_column.h"
#include "rhydb/storage/table.h"

namespace rhydb::query_engine::operators::test {

/// Metadata for an empty column of `column`'s type
inline std::shared_ptr<storage::column::ColumnMetadata> emptyColumnMetadata(
   const schema::ColumnIdentifier& column
) {
   using storage::column::SequenceColumnMetadata;
   if (column.type->getKind() == schema::DataType::STRING->getKind()) {
      return std::make_shared<storage::column::StringColumnMetadata>(column.name);
   }
   if (column.type->getKind() == Nucleotide::COLUMN_KIND) {
      return std::make_shared<SequenceColumnMetadata<Nucleotide>>(
         column.name, std::vector<Nucleotide::Symbol>{Nucleotide::Symbol::A}
      );
   }
   if (column.type->getKind() == AminoAcid::COLUMN_KIND) {
      return std::make_shared<SequenceColumnMetadata<AminoAcid>>(
         column.name, std::vector<AminoAcid::Symbol>{AminoAcid::Symbol::A}
      );
   }
   return std::make_shared<storage::column::ColumnMetadata>(column.name);
}

/// A table holding no data whose schema has `columns` and a primary key `id`, for plans that are
/// built but never executed: a node reading a table may only reference columns the table has.
inline std::shared_ptr<storage::Table> tableWithColumns(
   const std::vector<schema::ColumnIdentifier>& columns,
   schema::TableName table_name = schema::TableName::getDefault()
) {
   const schema::ColumnIdentifier primary_key{.name = "id", .type = schema::DataType::STRING};
   std::map<schema::ColumnIdentifier, std::shared_ptr<storage::column::ColumnMetadata>> metadata{
      {primary_key, emptyColumnMetadata(primary_key)},
   };
   for (const auto& column : columns) {
      metadata.emplace(column, emptyColumnMetadata(column));
   }
   auto schema = std::make_shared<schema::TableSchema>(std::move(metadata), primary_key);
   return std::make_shared<storage::Table>(std::move(table_name), std::move(schema));
}

}  // namespace rhydb::query_engine::operators::test
