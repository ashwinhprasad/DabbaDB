// tests/access_method/schema_test.cpp
#include <gtest/gtest.h>
#include "access_method/schema/row.h"
#include "access_method/schema/schema.h"

#include <cstddef>
#include <string>
#include <vector>

using namespace access_method;
using storage::Error;

namespace {

Schema makeSampleSchema() {
    auto result = Schema::create({
        Column{"id", ColumnType::INT32, 0},
        Column{"name", ColumnType::CHAR, 16},
        Column{"score", ColumnType::DOUBLE, 0},
        Column{"active", ColumnType::BOOLEAN, 0},
    });
    EXPECT_TRUE(result.isOk()) << result.error().message;
    return result.take();
}

} // namespace

// ─── Schema validation ────────────────────────────────────────────────────────

TEST(SchemaTest, ValidSchemaComputesOffsetsAndRowSize) {
    Schema schema = makeSampleSchema();

    ASSERT_EQ(schema.columnCount(), 4u);
    EXPECT_EQ(schema.offsetOf(0), 0u);  // id: 4 bytes
    EXPECT_EQ(schema.offsetOf(1), 4u);  // name: 16 bytes
    EXPECT_EQ(schema.offsetOf(2), 20u); // score: 8 bytes
    EXPECT_EQ(schema.offsetOf(3), 28u); // active: 1 byte
    EXPECT_EQ(schema.rowSize(), 29u);
}

TEST(SchemaTest, RejectsEmptyColumnList) {
    auto result = Schema::create({});
    ASSERT_TRUE(result.isErr());
    EXPECT_EQ(result.error().code, Error::Code::SchemaInvalid);
}

TEST(SchemaTest, RejectsDuplicateColumnNames) {
    auto result = Schema::create({
        Column{"id", ColumnType::INT32, 0},
        Column{"id", ColumnType::INT64, 0},
    });
    ASSERT_TRUE(result.isErr());
    EXPECT_EQ(result.error().code, Error::Code::SchemaInvalid);
}

TEST(SchemaTest, RejectsOversizedColumnName) {
    const std::string too_long(MAX_COLUMN_NAME_LENGTH + 1, 'x');
    auto result = Schema::create({Column{too_long, ColumnType::INT32, 0}});
    ASSERT_TRUE(result.isErr());
    EXPECT_EQ(result.error().code, Error::Code::SchemaInvalid);
}

TEST(SchemaTest, RejectsCharColumnWithZeroLength) {
    auto result = Schema::create({Column{"name", ColumnType::CHAR, 0}});
    ASSERT_TRUE(result.isErr());
    EXPECT_EQ(result.error().code, Error::Code::SchemaInvalid);
}

TEST(SchemaTest, RejectsNonCharColumnWithNonzeroLength) {
    auto result = Schema::create({Column{"id", ColumnType::INT32, 4}});
    ASSERT_TRUE(result.isErr());
    EXPECT_EQ(result.error().code, Error::Code::SchemaInvalid);
}

// ─── Row (de)serialization ────────────────────────────────────────────────────

TEST(RowTest, SerializeThenDeserializeRoundTrips) {
    Schema schema = makeSampleSchema();
    Row    row(std::vector<Value>{int32_t{42}, std::string{"alice"}, 3.5, true});

    std::vector<std::byte> buffer(schema.rowSize());
    auto                    serialize_result = row.serialize(schema, buffer.data());
    ASSERT_TRUE(serialize_result.isOk()) << serialize_result.error().message;

    auto deserialize_result = Row::deserialize(schema, buffer.data());
    ASSERT_TRUE(deserialize_result.isOk()) << deserialize_result.error().message;
    Row round_tripped = deserialize_result.take();

    EXPECT_EQ(round_tripped, row);
}

TEST(RowTest, CharValueShorterThanColumnIsZeroPaddedAndTrimmedBack) {
    Schema schema = makeSampleSchema();
    Row    row(std::vector<Value>{int32_t{1}, std::string{"bo"}, 0.0, false});

    std::vector<std::byte> buffer(schema.rowSize());
    ASSERT_TRUE(row.serialize(schema, buffer.data()).isOk());

    auto deserialized = Row::deserialize(schema, buffer.data());
    ASSERT_TRUE(deserialized.isOk());
    EXPECT_EQ(std::get<std::string>(deserialized.value().get(1)), "bo");
}

TEST(RowTest, CharValueLongerThanColumnIsRejected) {
    Schema schema = makeSampleSchema();
    Row    row(std::vector<Value>{int32_t{1}, std::string(17, 'x'), 0.0, false});

    std::vector<std::byte> buffer(schema.rowSize());
    auto                    result = row.serialize(schema, buffer.data());
    ASSERT_TRUE(result.isErr());
    EXPECT_EQ(result.error().code, Error::Code::RecordTooLarge);
}

TEST(RowTest, WrongColumnCountIsRejected) {
    Schema schema = makeSampleSchema();
    Row    row(std::vector<Value>{int32_t{1}});

    std::vector<std::byte> buffer(schema.rowSize());
    auto                    result = row.serialize(schema, buffer.data());
    ASSERT_TRUE(result.isErr());
    EXPECT_EQ(result.error().code, Error::Code::InvalidRow);
}

TEST(RowTest, WrongValueTypeIsRejected) {
    Schema schema = makeSampleSchema();
    // "id" is INT32 but given a double.
    Row row(std::vector<Value>{1.0, std::string{"alice"}, 3.5, true});

    std::vector<std::byte> buffer(schema.rowSize());
    auto                    result = row.serialize(schema, buffer.data());
    ASSERT_TRUE(result.isErr());
    EXPECT_EQ(result.error().code, Error::Code::InvalidRow);
}

// ─── VARCHAR tests ────────────────────────────────────────────────────────────

TEST(SchemaTest, AcceptsVarCharColumnWithNonzeroLength) {
    auto result = Schema::create({Column{"name", ColumnType::VARCHAR, 100}});
    ASSERT_TRUE(result.isOk()) << result.error().message;
    Schema schema = result.take();
    
    EXPECT_EQ(schema.columnCount(), 1u);
    EXPECT_TRUE(schema.hasVariableLengthColumns());
    // VARCHAR(100) has max size of 102 bytes (2-byte length prefix + 100 data).
    EXPECT_EQ(schema.rowSize(), 102u);
}

TEST(SchemaTest, RejectsVarCharColumnWithZeroLength) {
    auto result = Schema::create({Column{"name", ColumnType::VARCHAR, 0}});
    ASSERT_TRUE(result.isErr());
    EXPECT_EQ(result.error().code, Error::Code::SchemaInvalid);
}

TEST(SchemaTest, MixedFixedAndVariableLengthColumns) {
    auto result = Schema::create({
        Column{"id", ColumnType::INT32, 0},
        Column{"name", ColumnType::VARCHAR, 50},
        Column{"email", ColumnType::VARCHAR, 100},
        Column{"age", ColumnType::INT32, 0},
    });
    ASSERT_TRUE(result.isOk()) << result.error().message;
    Schema schema = result.take();
    
    EXPECT_EQ(schema.columnCount(), 4u);
    EXPECT_TRUE(schema.hasVariableLengthColumns());
    // 4 (INT32) + 52 (VARCHAR(50)) + 102 (VARCHAR(100)) + 4 (INT32) = 162
    EXPECT_EQ(schema.rowSize(), 162u);
}

TEST(RowTest, VarCharSerializeThenDeserializeRoundTrips) {
    auto schema_result = Schema::create({
        Column{"id", ColumnType::INT32, 0},
        Column{"name", ColumnType::VARCHAR, 50},
        Column{"email", ColumnType::VARCHAR, 100},
    });
    ASSERT_TRUE(schema_result.isOk()) << schema_result.error().message;
    Schema schema = schema_result.take();
    
    Row row(std::vector<Value>{int32_t{42}, std::string{"alice"}, std::string{"alice@example.com"}});

    std::vector<std::byte> buffer(schema.rowSize());
    auto serialize_result = row.serialize(schema, buffer.data());
    ASSERT_TRUE(serialize_result.isOk()) << serialize_result.error().message;
    uint32_t actual_size = serialize_result.take();
    
    // Actual size should be: 4 (id) + 2 (length) + 5 (alice) + 2 (length) + 17 (alice@example.com) = 30
    EXPECT_EQ(actual_size, 30u);

    auto deserialize_result = Row::deserialize(schema, buffer.data());
    ASSERT_TRUE(deserialize_result.isOk()) << deserialize_result.error().message;
    Row round_tripped = deserialize_result.take();

    EXPECT_EQ(round_tripped, row);
}

TEST(RowTest, VarCharEmptyStringRoundTrips) {
    auto schema_result = Schema::create({
        Column{"id", ColumnType::INT32, 0},
        Column{"name", ColumnType::VARCHAR, 50},
    });
    ASSERT_TRUE(schema_result.isOk()) << schema_result.error().message;
    Schema schema = schema_result.take();
    
    Row row(std::vector<Value>{int32_t{1}, std::string{""}});

    std::vector<std::byte> buffer(schema.rowSize());
    auto serialize_result = row.serialize(schema, buffer.data());
    ASSERT_TRUE(serialize_result.isOk());
    uint32_t actual_size = serialize_result.take();
    
    // Actual size: 4 (id) + 2 (length prefix) + 0 (empty string) = 6
    EXPECT_EQ(actual_size, 6u);

    auto deserialize_result = Row::deserialize(schema, buffer.data());
    ASSERT_TRUE(deserialize_result.isOk());
    EXPECT_EQ(deserialize_result.value(), row);
}

TEST(RowTest, VarCharMaxLengthStringRoundTrips) {
    auto schema_result = Schema::create({Column{"data", ColumnType::VARCHAR, 100}});
    ASSERT_TRUE(schema_result.isOk());
    Schema schema = schema_result.take();
    
    std::string max_string(100, 'x');
    Row row(std::vector<Value>{max_string});

    std::vector<std::byte> buffer(schema.rowSize());
    auto serialize_result = row.serialize(schema, buffer.data());
    ASSERT_TRUE(serialize_result.isOk());
    uint32_t actual_size = serialize_result.take();
    
    // Actual size: 2 (length) + 100 (data) = 102
    EXPECT_EQ(actual_size, 102u);

    auto deserialize_result = Row::deserialize(schema, buffer.data());
    ASSERT_TRUE(deserialize_result.isOk());
    EXPECT_EQ(std::get<std::string>(deserialize_result.value().get(0)), max_string);
}

TEST(RowTest, VarCharValueLongerThanMaxLengthIsRejected) {
    auto schema_result = Schema::create({Column{"name", ColumnType::VARCHAR, 10}});
    ASSERT_TRUE(schema_result.isOk());
    Schema schema = schema_result.take();
    
    Row row(std::vector<Value>{std::string(11, 'x')}); // 11 chars, max is 10

    std::vector<std::byte> buffer(schema.rowSize());
    auto result = row.serialize(schema, buffer.data());
    ASSERT_TRUE(result.isErr());
    EXPECT_EQ(result.error().code, Error::Code::RecordTooLarge);
}

TEST(RowTest, MultipleVarCharColumnsWithDifferentLengths) {
    auto schema_result = Schema::create({
        Column{"short", ColumnType::VARCHAR, 10},
        Column{"medium", ColumnType::VARCHAR, 50},
        Column{"long", ColumnType::VARCHAR, 200},
    });
    ASSERT_TRUE(schema_result.isOk());
    Schema schema = schema_result.take();
    
    Row row(std::vector<Value>{std::string{"abc"}, std::string{"hello world"}, std::string{"x"}});

    std::vector<std::byte> buffer(schema.rowSize());
    auto serialize_result = row.serialize(schema, buffer.data());
    ASSERT_TRUE(serialize_result.isOk());
    uint32_t actual_size = serialize_result.take();
    
    // 2+3 + 2+11 + 2+1 = 21
    EXPECT_EQ(actual_size, 21u);

    auto deserialize_result = Row::deserialize(schema, buffer.data());
    ASSERT_TRUE(deserialize_result.isOk());
    EXPECT_EQ(deserialize_result.value(), row);
}

// ─── Column lookup by name ────────────────────────────────────────────────────

TEST(SchemaTest, IndexOfFindsEveryColumnByName) {
    Schema schema = makeSampleSchema();

    ASSERT_TRUE(schema.indexOf("id").has_value());
    EXPECT_EQ(*schema.indexOf("id"), 0u);

    for (std::size_t index = 0; index < schema.columnCount(); ++index) {
        auto found = schema.indexOf(schema.columns()[index].name);
        ASSERT_TRUE(found.has_value()) << schema.columns()[index].name;
        EXPECT_EQ(*found, index);
    }
}

TEST(SchemaTest, IndexOfReturnsNulloptForAnUnknownName) {
    Schema schema = makeSampleSchema();
    EXPECT_FALSE(schema.indexOf("nonexistent").has_value());
}

TEST(SchemaTest, IndexOfReturnsNulloptForAnEmptyName) {
    // Schema::create rejects an empty column name, so no schema can ever contain
    // one; the lookup must not match anything by accident.
    Schema schema = makeSampleSchema();
    EXPECT_FALSE(schema.indexOf("").has_value());
}
