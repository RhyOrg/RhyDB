#pragma once

#include <cstdint>
#include <memory>
#include <string>

#include "rhydb/common/date32.h"
#include "rhydb/common/timestamp.h"
#include "rhydb/query_engine/filter/operators/operator.h"
#include "rhydb/query_engine/scalar_expressions/scalar_expression.h"
#include "rhydb/schema/database_schema.h"

namespace rhydb::query_engine::scalar_expressions {

/// A scalar literal value, e.g. `x := 3`. Literals are scalar expressions whose
/// value is known up front; their type() reflects the literal's column type.
/// They are not filter predicates, so compile() is only meaningful for the
/// boolean literal, which compiles to a Full (true) or Empty (false) operator.

class Int32Literal : public ScalarExpression {
  public:
   int32_t value;

   explicit Int32Literal(int32_t value);

   [[nodiscard]] schema::DataTypePtr type() const override { return schema::DataType::INT32; }

   static constexpr Kind KIND = Kind::INT32_LITERAL;
   [[nodiscard]] Kind kind() const override { return KIND; }
   [[nodiscard]] size_t nodeCount() const override { return 1; }

   [[nodiscard]] std::vector<schema::ColumnIdentifier> freeIUs() const override { return {}; }

   [[nodiscard]] std::unique_ptr<ScalarExpression> clone() const override {
      return std::make_unique<Int32Literal>(value);
   }

   [[nodiscard]] arrow::Result<arrow::compute::Expression> toArrowExpression() const override;

   [[nodiscard]] std::string toString() const override;

   [[nodiscard]] std::unique_ptr<ScalarExpression> rewrite(
      const storage::Table& table,
      AmbiguityMode mode
   ) const override;

   [[nodiscard]] std::unique_ptr<filter::operators::Operator> compile(
      const storage::Table& table,
      bool with_null_rows
   ) const override;
};

class Int64Literal : public ScalarExpression {
  public:
   int64_t value;

   explicit Int64Literal(int64_t value);

   [[nodiscard]] schema::DataTypePtr type() const override { return schema::DataType::INT64; }

   static constexpr Kind KIND = Kind::INT64_LITERAL;
   [[nodiscard]] Kind kind() const override { return KIND; }
   [[nodiscard]] size_t nodeCount() const override { return 1; }

   [[nodiscard]] std::vector<schema::ColumnIdentifier> freeIUs() const override { return {}; }

   [[nodiscard]] std::unique_ptr<ScalarExpression> clone() const override {
      return std::make_unique<Int64Literal>(value);
   }

   [[nodiscard]] arrow::Result<arrow::compute::Expression> toArrowExpression() const override;

   [[nodiscard]] std::string toString() const override;

   [[nodiscard]] std::unique_ptr<ScalarExpression> rewrite(
      const storage::Table& table,
      AmbiguityMode mode
   ) const override;

   [[nodiscard]] std::unique_ptr<filter::operators::Operator> compile(
      const storage::Table& table,
      bool with_null_rows
   ) const override;
};

class FloatLiteral : public ScalarExpression {
  public:
   double value;

   explicit FloatLiteral(double value);

   [[nodiscard]] schema::DataTypePtr type() const override { return schema::DataType::FLOAT; }

   static constexpr Kind KIND = Kind::FLOAT_LITERAL;
   [[nodiscard]] Kind kind() const override { return KIND; }
   [[nodiscard]] size_t nodeCount() const override { return 1; }

   [[nodiscard]] std::vector<schema::ColumnIdentifier> freeIUs() const override { return {}; }

   [[nodiscard]] std::unique_ptr<ScalarExpression> clone() const override {
      return std::make_unique<FloatLiteral>(value);
   }

   [[nodiscard]] arrow::Result<arrow::compute::Expression> toArrowExpression() const override;

   [[nodiscard]] std::string toString() const override;

   [[nodiscard]] std::unique_ptr<ScalarExpression> rewrite(
      const storage::Table& table,
      AmbiguityMode mode
   ) const override;

   [[nodiscard]] std::unique_ptr<filter::operators::Operator> compile(
      const storage::Table& table,
      bool with_null_rows
   ) const override;
};

class StringLiteral : public ScalarExpression {
  public:
   std::string value;

   explicit StringLiteral(std::string value);

   [[nodiscard]] schema::DataTypePtr type() const override { return schema::DataType::STRING; }

   static constexpr Kind KIND = Kind::STRING_LITERAL;
   [[nodiscard]] Kind kind() const override { return KIND; }
   [[nodiscard]] size_t nodeCount() const override { return 1; }

   [[nodiscard]] std::vector<schema::ColumnIdentifier> freeIUs() const override { return {}; }

   [[nodiscard]] std::unique_ptr<ScalarExpression> clone() const override {
      return std::make_unique<StringLiteral>(value);
   }

   [[nodiscard]] arrow::Result<arrow::compute::Expression> toArrowExpression() const override;

   [[nodiscard]] std::string toString() const override;

   [[nodiscard]] std::unique_ptr<ScalarExpression> rewrite(
      const storage::Table& table,
      AmbiguityMode mode
   ) const override;

   [[nodiscard]] std::unique_ptr<filter::operators::Operator> compile(
      const storage::Table& table,
      bool with_null_rows
   ) const override;
};

class BoolLiteral : public ScalarExpression {
  public:
   bool value;

   explicit BoolLiteral(bool value);

   [[nodiscard]] schema::DataTypePtr type() const override { return schema::DataType::BOOL; }

   static constexpr Kind KIND = Kind::BOOL_LITERAL;
   [[nodiscard]] Kind kind() const override { return KIND; }
   [[nodiscard]] size_t nodeCount() const override { return 1; }

   [[nodiscard]] std::vector<schema::ColumnIdentifier> freeIUs() const override { return {}; }

   [[nodiscard]] std::unique_ptr<ScalarExpression> clone() const override {
      return std::make_unique<BoolLiteral>(value);
   }

   [[nodiscard]] arrow::Result<arrow::compute::Expression> toArrowExpression() const override;

   [[nodiscard]] std::string toString() const override;

   [[nodiscard]] std::unique_ptr<ScalarExpression> rewrite(
      const storage::Table& table,
      AmbiguityMode mode
   ) const override;

   [[nodiscard]] std::unique_ptr<filter::operators::Operator> compile(
      const storage::Table& table,
      bool with_null_rows
   ) const override;
};

class DateLiteral : public ScalarExpression {
  public:
   common::Date32 value;

   explicit DateLiteral(common::Date32 value);

   [[nodiscard]] schema::DataTypePtr type() const override { return schema::DataType::DATE32; }

   static constexpr Kind KIND = Kind::DATE_LITERAL;
   [[nodiscard]] Kind kind() const override { return KIND; }
   [[nodiscard]] size_t nodeCount() const override { return 1; }

   [[nodiscard]] std::vector<schema::ColumnIdentifier> freeIUs() const override { return {}; }

   [[nodiscard]] std::unique_ptr<ScalarExpression> clone() const override {
      return std::make_unique<DateLiteral>(value);
   }

   [[nodiscard]] arrow::Result<arrow::compute::Expression> toArrowExpression() const override;

   [[nodiscard]] std::string toString() const override;

   [[nodiscard]] std::unique_ptr<ScalarExpression> rewrite(
      const storage::Table& table,
      AmbiguityMode mode
   ) const override;

   [[nodiscard]] std::unique_ptr<filter::operators::Operator> compile(
      const storage::Table& table,
      bool with_null_rows
   ) const override;
};

/// A point in time, e.g. `'2026-12-16T09:03:15Z'::timestamp`
class TimestampLiteral : public ScalarExpression {
  public:
   common::Timestamp value;

   explicit TimestampLiteral(common::Timestamp value);

   [[nodiscard]] schema::DataTypePtr type() const override { return schema::DataType::TIMESTAMP; }

   static constexpr Kind KIND = Kind::TIMESTAMP_LITERAL;
   [[nodiscard]] Kind kind() const override { return KIND; }
   [[nodiscard]] size_t nodeCount() const override { return 1; }

   [[nodiscard]] std::unique_ptr<ScalarExpression> clone() const override {
      return std::make_unique<TimestampLiteral>(value);
   }

   [[nodiscard]] arrow::Result<arrow::compute::Expression> toArrowExpression() const override;

   [[nodiscard]] std::string toString() const override;

   [[nodiscard]] std::unique_ptr<ScalarExpression> rewrite(
      const storage::Table& table,
      AmbiguityMode mode
   ) const override;

   [[nodiscard]] std::unique_ptr<filter::operators::Operator> compile(
      const storage::Table& table,
      bool with_null_rows
   ) const override;
};

/// A byte string, e.g. `'ACGT'::binary`
class BinaryLiteral : public ScalarExpression {
  public:
   std::string value;

   explicit BinaryLiteral(std::string value);

   [[nodiscard]] schema::DataTypePtr type() const override { return schema::DataType::BINARY; }

   static constexpr Kind KIND = Kind::BINARY_LITERAL;
   [[nodiscard]] Kind kind() const override { return KIND; }
   [[nodiscard]] size_t nodeCount() const override { return 1; }

   [[nodiscard]] std::vector<schema::ColumnIdentifier> freeIUs() const override { return {}; }

   [[nodiscard]] std::unique_ptr<ScalarExpression> clone() const override {
      return std::make_unique<BinaryLiteral>(value);
   }

   [[nodiscard]] arrow::Result<arrow::compute::Expression> toArrowExpression() const override;

   /// The value base64 encoded, as binary values are output
   [[nodiscard]] std::string toString() const override;

   [[nodiscard]] std::unique_ptr<ScalarExpression> rewrite(
      const storage::Table& table,
      AmbiguityMode mode
   ) const override;

   [[nodiscard]] std::unique_ptr<filter::operators::Operator> compile(
      const storage::Table& table,
      bool with_null_rows
   ) const override;
};

/// The SaneQL `null` literal. It has no type of its own, so it is given the type of the value it
/// stands for, e.g. the column it is assigned to.
class NullLiteral : public ScalarExpression {
  public:
   schema::DataTypePtr value_type;

   explicit NullLiteral(schema::DataTypePtr value_type);

   [[nodiscard]] schema::DataTypePtr type() const override { return value_type; }

   static constexpr Kind KIND = Kind::NULL_LITERAL;
   [[nodiscard]] Kind kind() const override { return KIND; }
   [[nodiscard]] size_t nodeCount() const override { return 1; }

   [[nodiscard]] std::vector<schema::ColumnIdentifier> freeIUs() const override { return {}; }

   [[nodiscard]] std::unique_ptr<ScalarExpression> clone() const override {
      return std::make_unique<NullLiteral>(value_type);
   }

   [[nodiscard]] arrow::Result<arrow::compute::Expression> toArrowExpression() const override;

   [[nodiscard]] std::string toString() const override;

   [[nodiscard]] std::unique_ptr<ScalarExpression> rewrite(
      const storage::Table& table,
      AmbiguityMode mode
   ) const override;

   [[nodiscard]] std::unique_ptr<filter::operators::Operator> compile(
      const storage::Table& table,
      bool with_null_rows
   ) const override;
};

}  // namespace rhydb::query_engine::scalar_expressions
