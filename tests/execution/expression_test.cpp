// tests/execution/expression_test.cpp
#include <gtest/gtest.h>
#include "access_method/schema/column.h"
#include "access_method/schema/row.h"
#include "access_method/schema/schema.h"
#include "execution/expressions/arithmetic_expression.h"
#include "execution/expressions/column_value_expression.h"
#include "execution/expressions/comparison_expression.h"
#include "execution/expressions/constant_expression.h"
#include "execution/expressions/logic_expression.h"
#include "execution/value_compare.h"

#include <memory>
#include <string>
#include <variant>
#include <vector>

using namespace access_method;
using namespace execution;
using storage::Error;

namespace {

// id: INT32, name: VARCHAR(32), balance: DOUBLE, active: BOOLEAN, big: INT64
Schema usersSchema() {
    auto result = Schema::create({
        Column{"id",      ColumnType::INT32,   0},
        Column{"name",    ColumnType::VARCHAR, 32},
        Column{"balance", ColumnType::DOUBLE,  0},
        Column{"active",  ColumnType::BOOLEAN, 0},
        Column{"big",     ColumnType::INT64,   0},
    });
    EXPECT_TRUE(result.isOk()) << result.error().message;
    return result.take();
}

Row aliceRow() {
    return Row(std::vector<Value>{int32_t{1}, std::string{"alice"}, 100.0, true, int64_t{9000}});
}

// id: INT32, code: CHAR(8) -- the fixed-width string path, padded on serialize
// and trimmed on deserialize.
Schema codesSchema() {
    auto result = Schema::create({
        Column{"id",   ColumnType::INT32, 0},
        Column{"code", ColumnType::CHAR,  8},
    });
    EXPECT_TRUE(result.isOk()) << result.error().message;
    return result.take();
}

AbstractExpression::Ref col(const Schema& schema, const std::string& name) {
    auto result = ColumnValueExpression::create(schema, name);
    EXPECT_TRUE(result.isOk()) << result.error().message;
    return result.take();
}

AbstractExpression::Ref lit(Value value) {
    return ConstantExpression::create(std::move(value));
}

AbstractExpression::Ref cmp(ComparisonType op, AbstractExpression::Ref left,
                            AbstractExpression::Ref right) {
    auto result = ComparisonExpression::create(op, std::move(left), std::move(right));
    EXPECT_TRUE(result.isOk()) << result.error().message;
    return result.take();
}

AbstractExpression::Ref logic(LogicType op, AbstractExpression::Ref left,
                              AbstractExpression::Ref right) {
    auto result = LogicExpression::create(op, std::move(left), std::move(right));
    EXPECT_TRUE(result.isOk()) << result.error().message;
    return result.take();
}

AbstractExpression::Ref arith(ArithmeticType op, AbstractExpression::Ref left,
                              AbstractExpression::Ref right) {
    auto result = ArithmeticExpression::create(op, std::move(left), std::move(right));
    EXPECT_TRUE(result.isOk()) << result.error().message;
    return result.take();
}

// Asserts the expression evaluates cleanly to a BOOLEAN of the given value.
void expectPredicate(const AbstractExpression& expression, const Row& row, const Schema& schema,
                     bool expected) {
    auto result = expression.evaluate(row, schema);
    ASSERT_TRUE(result.isOk()) << result.error().message;
    ASSERT_TRUE(std::holds_alternative<bool>(result.value()));
    EXPECT_EQ(std::get<bool>(result.value()), expected);
}

} // namespace

// ─── ConstantExpression ──────────────────────────────────────────────────────

TEST(ConstantExpressionTest, ReturnsItsValueRegardlessOfTheRow) {
    const Schema schema = usersSchema();
    auto         expression = lit(Value{int32_t{42}});

    auto result = expression->evaluate(aliceRow(), schema);
    ASSERT_TRUE(result.isOk()) << result.error().message;
    EXPECT_EQ(std::get<int32_t>(result.value()), 42);
}

TEST(ConstantExpressionTest, SupportsEveryValueAlternative) {
    const Schema schema = usersSchema();
    const Row    row    = aliceRow();

    EXPECT_EQ(lit(Value{int32_t{1}})->returnType(),        ColumnType::INT32);
    EXPECT_EQ(lit(Value{int64_t{1}})->returnType(),        ColumnType::INT64);
    EXPECT_EQ(lit(Value{1.5})->returnType(),               ColumnType::DOUBLE);
    EXPECT_EQ(lit(Value{true})->returnType(),              ColumnType::BOOLEAN);
    EXPECT_EQ(lit(Value{std::string{"x"}})->returnType(),  ColumnType::VARCHAR);

    // Value{"literal"} selects std::string only under C++20 (P0608R3); before
    // that it would have selected bool.
    auto string_literal = lit(Value{std::string{"hello"}});
    auto result         = string_literal->evaluate(row, schema);
    ASSERT_TRUE(result.isOk()) << result.error().message;
    EXPECT_EQ(std::get<std::string>(result.value()), "hello");
}

TEST(ConstantExpressionTest, IgnoresAnEmptyRow) {
    auto result = lit(Value{7.5})->evaluate(Row{}, Schema{});
    ASSERT_TRUE(result.isOk()) << result.error().message;
    EXPECT_DOUBLE_EQ(std::get<double>(result.value()), 7.5);
}

TEST(ConstantExpressionTest, AnEmptyStringConstantStillReportsANonZeroWidth) {
    // Schema::create rejects a VARCHAR column with length 0, so a projected
    // empty-string constant would otherwise produce an unbuildable schema.
    EXPECT_EQ(lit(Value{std::string{}})->returnLength(), 1u);
}

// ─── ColumnValueExpression ───────────────────────────────────────────────────

TEST(ColumnValueExpressionTest, ReadsTheColumnAtItsIndex) {
    const Schema schema = usersSchema();
    const Row    row    = aliceRow();

    EXPECT_EQ(std::get<int32_t>(col(schema, "id")->evaluate(row, schema).value()), 1);
    EXPECT_EQ(std::get<std::string>(col(schema, "name")->evaluate(row, schema).value()), "alice");
    EXPECT_DOUBLE_EQ(std::get<double>(col(schema, "balance")->evaluate(row, schema).value()),
                     100.0);
    EXPECT_TRUE(std::get<bool>(col(schema, "active")->evaluate(row, schema).value()));
    EXPECT_EQ(std::get<int64_t>(col(schema, "big")->evaluate(row, schema).value()), 9000);
}

TEST(ColumnValueExpressionTest, ReportsTheDeclaredTypeAndLengthOfItsColumn) {
    const Schema schema = usersSchema();

    auto name = col(schema, "name");
    EXPECT_EQ(name->returnType(), ColumnType::VARCHAR);
    EXPECT_EQ(name->returnLength(), 32u);

    auto id = col(schema, "id");
    EXPECT_EQ(id->returnType(), ColumnType::INT32);
    EXPECT_EQ(id->returnLength(), 0u);
}

TEST(ColumnValueExpressionTest, ResolvesTheNameToAnOrdinalAtPlanTime) {
    const Schema schema = usersSchema();
    auto         result = ColumnValueExpression::create(schema, "balance");
    ASSERT_TRUE(result.isOk()) << result.error().message;

    auto expression = result.take();
    EXPECT_EQ(static_cast<const ColumnValueExpression*>(expression.get())->columnIndex(), 2u);
}

TEST(ColumnValueExpressionTest, AnUnknownColumnNameIsRejected) {
    const Schema schema = usersSchema();
    auto         result = ColumnValueExpression::create(schema, "nonexistent");
    ASSERT_TRUE(result.isErr());
    EXPECT_EQ(result.error().code, Error::Code::ColumnNotFound);
}

TEST(ColumnValueExpressionTest, AnIndexPastTheLastColumnIsRejected) {
    const Schema schema = usersSchema();
    auto         result = ColumnValueExpression::create(schema, std::size_t{99});
    ASSERT_TRUE(result.isErr());
    EXPECT_EQ(result.error().code, Error::Code::ColumnNotFound);
}

TEST(ColumnValueExpressionTest, EvaluatingAgainstAShorterRowFails) {
    const Schema schema = usersSchema();
    // A row that doesn't match its schema means the expression was wired to the
    // wrong child; catching it here beats reading a neighbouring column's value.
    const Row short_row(std::vector<Value>{int32_t{1}, std::string{"alice"}});

    auto result = col(schema, "balance")->evaluate(short_row, schema);
    ASSERT_TRUE(result.isErr());
    EXPECT_EQ(result.error().code, Error::Code::InvalidRow);
}

TEST(ColumnValueExpressionTest, ADeclaredTypeThatDisagreesWithTheRowFails) {
    const Schema schema = usersSchema();
    const Row    wrong_row(std::vector<Value>{
        std::string{"not an int"}, std::string{"alice"}, 100.0, true, int64_t{1}});

    auto result = col(schema, "id")->evaluate(wrong_row, schema);
    ASSERT_TRUE(result.isErr());
    EXPECT_EQ(result.error().code, Error::Code::TypeMismatch);
}

// ─── ComparisonExpression: every operator ────────────────────────────────────

TEST(ComparisonExpressionTest, EqualsMatchesAndMismatches) {
    const Schema schema = usersSchema();
    const Row    row    = aliceRow();

    expectPredicate(*cmp(ComparisonType::EQ, col(schema, "id"), lit(Value{int32_t{1}})), row,
                    schema, true);
    expectPredicate(*cmp(ComparisonType::EQ, col(schema, "id"), lit(Value{int32_t{2}})), row,
                    schema, false);
}

TEST(ComparisonExpressionTest, NotEqualsMatchesAndMismatches) {
    const Schema schema = usersSchema();
    const Row    row    = aliceRow();

    expectPredicate(*cmp(ComparisonType::NE, col(schema, "id"), lit(Value{int32_t{2}})), row,
                    schema, true);
    expectPredicate(*cmp(ComparisonType::NE, col(schema, "id"), lit(Value{int32_t{1}})), row,
                    schema, false);
}

TEST(ComparisonExpressionTest, LessThanIsStrict) {
    const Schema schema = usersSchema();
    const Row    row    = aliceRow();

    expectPredicate(*cmp(ComparisonType::LT, col(schema, "id"), lit(Value{int32_t{2}})), row,
                    schema, true);
    expectPredicate(*cmp(ComparisonType::LT, col(schema, "id"), lit(Value{int32_t{1}})), row,
                    schema, false);
}

TEST(ComparisonExpressionTest, LessThanOrEqualIncludesEquality) {
    const Schema schema = usersSchema();
    const Row    row    = aliceRow();

    expectPredicate(*cmp(ComparisonType::LE, col(schema, "id"), lit(Value{int32_t{1}})), row,
                    schema, true);
    expectPredicate(*cmp(ComparisonType::LE, col(schema, "id"), lit(Value{int32_t{0}})), row,
                    schema, false);
}

TEST(ComparisonExpressionTest, GreaterThanIsStrict) {
    const Schema schema = usersSchema();
    const Row    row    = aliceRow();

    expectPredicate(*cmp(ComparisonType::GT, col(schema, "id"), lit(Value{int32_t{0}})), row,
                    schema, true);
    expectPredicate(*cmp(ComparisonType::GT, col(schema, "id"), lit(Value{int32_t{1}})), row,
                    schema, false);
}

TEST(ComparisonExpressionTest, GreaterThanOrEqualIncludesEquality) {
    const Schema schema = usersSchema();
    const Row    row    = aliceRow();

    expectPredicate(*cmp(ComparisonType::GE, col(schema, "id"), lit(Value{int32_t{1}})), row,
                    schema, true);
    expectPredicate(*cmp(ComparisonType::GE, col(schema, "id"), lit(Value{int32_t{2}})), row,
                    schema, false);
}

TEST(ComparisonExpressionTest, EveryOperatorWorksOnDoubleColumns) {
    const Schema schema = usersSchema();
    const Row    row    = aliceRow(); // balance == 100.0

    expectPredicate(*cmp(ComparisonType::EQ, col(schema, "balance"), lit(Value{100.0})), row,
                    schema, true);
    expectPredicate(*cmp(ComparisonType::NE, col(schema, "balance"), lit(Value{99.5})), row,
                    schema, true);
    expectPredicate(*cmp(ComparisonType::LT, col(schema, "balance"), lit(Value{100.5})), row,
                    schema, true);
    expectPredicate(*cmp(ComparisonType::LE, col(schema, "balance"), lit(Value{100.0})), row,
                    schema, true);
    expectPredicate(*cmp(ComparisonType::GT, col(schema, "balance"), lit(Value{99.5})), row,
                    schema, true);
    expectPredicate(*cmp(ComparisonType::GE, col(schema, "balance"), lit(Value{100.0})), row,
                    schema, true);
}

TEST(ComparisonExpressionTest, EveryOperatorWorksOnInt64Columns) {
    const Schema schema = usersSchema();
    const Row    row    = aliceRow(); // big == 9000

    expectPredicate(*cmp(ComparisonType::EQ, col(schema, "big"), lit(Value{int64_t{9000}})), row,
                    schema, true);
    expectPredicate(*cmp(ComparisonType::LT, col(schema, "big"), lit(Value{int64_t{9001}})), row,
                    schema, true);
    expectPredicate(*cmp(ComparisonType::GT, col(schema, "big"), lit(Value{int64_t{8999}})), row,
                    schema, true);
}

TEST(ComparisonExpressionTest, BooleanColumnsCompareWithFalseBeforeTrue) {
    const Schema schema = usersSchema();
    const Row    row    = aliceRow(); // active == true

    expectPredicate(*cmp(ComparisonType::EQ, col(schema, "active"), lit(Value{true})), row,
                    schema, true);
    expectPredicate(*cmp(ComparisonType::GT, col(schema, "active"), lit(Value{false})), row,
                    schema, true);
    expectPredicate(*cmp(ComparisonType::LT, col(schema, "active"), lit(Value{false})), row,
                    schema, false);
}

TEST(ComparisonExpressionTest, TwoNullOperandsAreRejected) {
    auto result = ComparisonExpression::create(ComparisonType::EQ, nullptr, lit(Value{int32_t{1}}));
    ASSERT_TRUE(result.isErr());
    EXPECT_EQ(result.error().code, Error::Code::PlanInvalid);
}

// ─── ComparisonExpression: numeric promotion ─────────────────────────────────

TEST(ComparisonExpressionTest, AnInt64ColumnComparesAgainstAnInt32Literal) {
    // The headline promotion case. std::variant's own operator< would answer
    // this by comparing alternative indices, which is why compareValues exists.
    const Schema schema = usersSchema();
    const Row    row    = aliceRow(); // big == 9000 (INT64)

    expectPredicate(*cmp(ComparisonType::GT, col(schema, "big"), lit(Value{int32_t{5}})), row,
                    schema, true);
    expectPredicate(*cmp(ComparisonType::LT, col(schema, "big"), lit(Value{int32_t{5}})), row,
                    schema, false);
}

TEST(ComparisonExpressionTest, ADoubleColumnComparesAgainstAnIntegerLiteral) {
    const Schema schema = usersSchema();
    const Row    row    = aliceRow(); // balance == 100.0

    expectPredicate(*cmp(ComparisonType::GT, col(schema, "balance"), lit(Value{int32_t{50}})), row,
                    schema, true);
    expectPredicate(*cmp(ComparisonType::EQ, col(schema, "balance"), lit(Value{int32_t{100}})),
                    row, schema, true);
}

TEST(ValueCompareTest, RawVariantOrderingWouldGetIntegerPromotionWrong) {
    // A guard against anyone replacing compareValues with `lhs < rhs`:
    // Value{int64_t{1}} holds alternative 1, Value{int32_t{2}} alternative 0, so
    // the variant's own operator< says the int64 is GREATER. compareValues must
    // say the opposite.
    const Value one_as_int64  = Value{int64_t{1}};
    const Value two_as_int32  = Value{int32_t{2}};

    EXPECT_FALSE(one_as_int64 < two_as_int32); // the trap
    auto result = compareValues(one_as_int64, two_as_int32);
    ASSERT_TRUE(result.isOk()) << result.error().message;
    EXPECT_EQ(result.value(), -1);             // the correct answer
}

TEST(ValueCompareTest, LargeIntegersCompareExactlyWhenBothSidesAreIntegral) {
    // Beyond 2^53 the double fallback would collapse these two into one value.
    const Value lhs = Value{int64_t{9007199254740993}}; // 2^53 + 1
    const Value rhs = Value{int64_t{9007199254740992}}; // 2^53

    auto result = compareValues(lhs, rhs);
    ASSERT_TRUE(result.isOk()) << result.error().message;
    EXPECT_EQ(result.value(), 1);
}

// ─── ComparisonExpression: strings ───────────────────────────────────────────

TEST(ComparisonExpressionTest, VarCharColumnsCompareLexicographically) {
    const Schema schema = usersSchema();
    const Row    row    = aliceRow(); // name == "alice"

    expectPredicate(*cmp(ComparisonType::LT, col(schema, "name"), lit(Value{std::string{"bob"}})),
                    row, schema, true);
    expectPredicate(*cmp(ComparisonType::GT, col(schema, "name"), lit(Value{std::string{"aa"}})),
                    row, schema, true);
    expectPredicate(*cmp(ComparisonType::EQ, col(schema, "name"),
                         lit(Value{std::string{"alice"}})),
                    row, schema, true);
}

TEST(ComparisonExpressionTest, CharColumnsCompareAgainstTheTrimmedValueNotThePadding) {
    // Row::deserialize truncates a CHAR value at its first NUL, so a CHAR(8)
    // holding "ab" arrives as exactly "ab". A comparison that saw the padding
    // would silently never match.
    const Schema schema = codesSchema();
    const Row    row(std::vector<Value>{int32_t{1}, std::string{"ab"}});

    expectPredicate(*cmp(ComparisonType::EQ, col(schema, "code"), lit(Value{std::string{"ab"}})),
                    row, schema, true);
    expectPredicate(*cmp(ComparisonType::EQ, col(schema, "code"),
                         lit(Value{std::string{"ab\0\0\0\0\0\0", 8}})),
                    row, schema, false);
}

TEST(ComparisonExpressionTest, AnEmptyVarCharEqualsAnEmptyStringConstant) {
    const Schema schema = usersSchema();
    const Row    row(std::vector<Value>{int32_t{1}, std::string{}, 0.0, false, int64_t{0}});

    expectPredicate(*cmp(ComparisonType::EQ, col(schema, "name"), lit(Value{std::string{}})), row,
                    schema, true);
}

// ─── LogicExpression ─────────────────────────────────────────────────────────

TEST(LogicExpressionTest, AndIsTrueOnlyWhenBothOperandsAreTrue) {
    const Schema schema = usersSchema();
    const Row    row    = aliceRow();

    expectPredicate(*logic(LogicType::AND, lit(Value{true}),  lit(Value{true})),  row, schema, true);
    expectPredicate(*logic(LogicType::AND, lit(Value{true}),  lit(Value{false})), row, schema, false);
    expectPredicate(*logic(LogicType::AND, lit(Value{false}), lit(Value{true})),  row, schema, false);
    expectPredicate(*logic(LogicType::AND, lit(Value{false}), lit(Value{false})), row, schema, false);
}

TEST(LogicExpressionTest, OrIsTrueWhenEitherOperandIsTrue) {
    const Schema schema = usersSchema();
    const Row    row    = aliceRow();

    expectPredicate(*logic(LogicType::OR, lit(Value{true}),  lit(Value{true})),  row, schema, true);
    expectPredicate(*logic(LogicType::OR, lit(Value{true}),  lit(Value{false})), row, schema, true);
    expectPredicate(*logic(LogicType::OR, lit(Value{false}), lit(Value{true})),  row, schema, true);
    expectPredicate(*logic(LogicType::OR, lit(Value{false}), lit(Value{false})), row, schema, false);
}

TEST(LogicExpressionTest, NotInvertsItsSingleOperand) {
    const Schema schema = usersSchema();
    const Row    row    = aliceRow();

    expectPredicate(*logic(LogicType::NOT, lit(Value{true}),  nullptr), row, schema, false);
    expectPredicate(*logic(LogicType::NOT, lit(Value{false}), nullptr), row, schema, true);
}

TEST(LogicExpressionTest, NotWithASecondOperandIsRejected) {
    auto result = LogicExpression::create(LogicType::NOT, lit(Value{true}), lit(Value{true}));
    ASSERT_TRUE(result.isErr());
    EXPECT_EQ(result.error().code, Error::Code::PlanInvalid);
}

TEST(LogicExpressionTest, AndWithoutASecondOperandIsRejected) {
    auto result = LogicExpression::create(LogicType::AND, lit(Value{true}), nullptr);
    ASSERT_TRUE(result.isErr());
    EXPECT_EQ(result.error().code, Error::Code::PlanInvalid);
}

TEST(LogicExpressionTest, ANonBooleanOperandIsRejectedAtPlanTime) {
    const Schema schema = usersSchema();
    auto         result = LogicExpression::create(LogicType::AND, col(schema, "id"),
                                                  lit(Value{true}));
    ASSERT_TRUE(result.isErr());
    EXPECT_EQ(result.error().code, Error::Code::TypeMismatch);
}

TEST(LogicExpressionTest, AndShortCircuitsAndDoesNotEvaluateTheRightOperand) {
    // Pins short-circuiting as a contract, not an accident: the right operand is
    // a comparison that would fail with TypeMismatch if it were evaluated.
    const Schema schema = usersSchema();
    auto broken = cmp(ComparisonType::GT, col(schema, "id"), lit(Value{std::string{"text"}}));

    expectPredicate(*logic(LogicType::AND, lit(Value{false}), std::move(broken)), aliceRow(),
                    schema, false);
}

TEST(LogicExpressionTest, OrShortCircuitsAndDoesNotEvaluateTheRightOperand) {
    const Schema schema = usersSchema();
    auto broken = cmp(ComparisonType::GT, col(schema, "id"), lit(Value{std::string{"text"}}));

    expectPredicate(*logic(LogicType::OR, lit(Value{true}), std::move(broken)), aliceRow(), schema,
                    true);
}

TEST(LogicExpressionTest, AnErrorInAnEvaluatedBranchStillPropagates) {
    // The flip side of short-circuiting: when the branch IS reached, its error
    // must surface rather than being read as false.
    const Schema schema = usersSchema();
    auto broken = cmp(ComparisonType::GT, col(schema, "id"), lit(Value{std::string{"text"}}));
    auto expression = logic(LogicType::AND, lit(Value{true}), std::move(broken));

    auto result = expression->evaluate(aliceRow(), schema);
    ASSERT_TRUE(result.isErr());
    EXPECT_EQ(result.error().code, Error::Code::TypeMismatch);
}

// ─── Nested expression trees ─────────────────────────────────────────────────

TEST(LogicExpressionTest, NestedAndOfTwoComparisonsEvaluatesBothBranches) {
    const Schema schema = usersSchema();
    const Row    row    = aliceRow();

    auto expression = logic(
        LogicType::AND,
        cmp(ComparisonType::GT, col(schema, "balance"), lit(Value{50.0})),
        cmp(ComparisonType::EQ, col(schema, "name"), lit(Value{std::string{"alice"}})));
    expectPredicate(*expression, row, schema, true);

    auto failing = logic(
        LogicType::AND,
        cmp(ComparisonType::GT, col(schema, "balance"), lit(Value{50.0})),
        cmp(ComparisonType::EQ, col(schema, "name"), lit(Value{std::string{"bob"}})));
    expectPredicate(*failing, row, schema, false);
}

TEST(LogicExpressionTest, NestedOrOfAndsEvaluatesTheFullTree) {
    const Schema schema = usersSchema();
    const Row    row    = aliceRow();

    auto expression = logic(
        LogicType::OR,
        logic(LogicType::AND, cmp(ComparisonType::EQ, col(schema, "id"), lit(Value{int32_t{1}})),
              cmp(ComparisonType::EQ, col(schema, "active"), lit(Value{true}))),
        cmp(ComparisonType::GT, col(schema, "balance"), lit(Value{1000.0})));
    expectPredicate(*expression, row, schema, true);
}

TEST(LogicExpressionTest, NotWrappingANestedAndInvertsTheWholeSubtree) {
    const Schema schema = usersSchema();
    const Row    row    = aliceRow();

    auto inner = logic(LogicType::AND,
                       cmp(ComparisonType::EQ, col(schema, "id"), lit(Value{int32_t{1}})),
                       cmp(ComparisonType::EQ, col(schema, "active"), lit(Value{true})));
    expectPredicate(*logic(LogicType::NOT, std::move(inner), nullptr), row, schema, false);
}

TEST(LogicExpressionTest, ADeeplyNestedTreeEvaluatesCorrectly) {
    // Guards against a recursion bug that only shows past depth two.
    const Schema schema = usersSchema();
    const Row    row    = aliceRow();

    AbstractExpression::Ref expression =
        cmp(ComparisonType::EQ, col(schema, "id"), lit(Value{int32_t{1}}));
    for (int depth = 0; depth < 5; ++depth) {
        expression = logic(LogicType::AND, std::move(expression), lit(Value{true}));
    }
    expectPredicate(*expression, row, schema, true);
}

// ─── ArithmeticExpression ────────────────────────────────────────────────────

TEST(ArithmeticExpressionTest, IntegerAdditionSubtractionMultiplicationAndDivision) {
    const Schema schema = usersSchema();
    const Row    row    = aliceRow(); // id == 1

    auto expect_int32 = [&](ArithmeticType op, int32_t rhs, int32_t expected) {
        auto expression = arith(op, col(schema, "id"), lit(Value{int32_t{rhs}}));
        auto result     = expression->evaluate(row, schema);
        ASSERT_TRUE(result.isOk()) << result.error().message;
        EXPECT_EQ(std::get<int32_t>(result.value()), expected);
    };

    expect_int32(ArithmeticType::ADD, 4,  5);
    expect_int32(ArithmeticType::SUB, 4, -3);
    expect_int32(ArithmeticType::MUL, 4,  4);
    expect_int32(ArithmeticType::DIV, 1,  1);
}

TEST(ArithmeticExpressionTest, TheResultTypeIsTheWiderOfTheTwoOperands) {
    const Schema schema = usersSchema();

    EXPECT_EQ(arith(ArithmeticType::ADD, col(schema, "id"), lit(Value{int32_t{1}}))->returnType(),
              ColumnType::INT32);
    EXPECT_EQ(arith(ArithmeticType::ADD, col(schema, "id"), lit(Value{int64_t{1}}))->returnType(),
              ColumnType::INT64);
    EXPECT_EQ(arith(ArithmeticType::ADD, col(schema, "id"), lit(Value{1.0}))->returnType(),
              ColumnType::DOUBLE);
    EXPECT_EQ(arith(ArithmeticType::ADD, col(schema, "big"), lit(Value{1.0}))->returnType(),
              ColumnType::DOUBLE);
}

TEST(ArithmeticExpressionTest, MixingAnIntegerColumnWithADoubleProducesADouble) {
    const Schema schema = usersSchema();
    const Row    row    = aliceRow(); // id == 1

    auto result = arith(ArithmeticType::MUL, col(schema, "id"), lit(Value{2.5}))
                      ->evaluate(row, schema);
    ASSERT_TRUE(result.isOk()) << result.error().message;
    EXPECT_DOUBLE_EQ(std::get<double>(result.value()), 2.5);
}

TEST(ArithmeticExpressionTest, DoubleArithmeticOnADoubleColumn) {
    const Schema schema = usersSchema();
    const Row    row    = aliceRow(); // balance == 100.0

    auto result = arith(ArithmeticType::MUL, col(schema, "balance"), lit(Value{1.1}))
                      ->evaluate(row, schema);
    ASSERT_TRUE(result.isOk()) << result.error().message;
    EXPECT_DOUBLE_EQ(std::get<double>(result.value()), 110.0);
}

TEST(ArithmeticExpressionTest, IntegerDivisionByZeroFails) {
    const Schema schema = usersSchema();

    auto result = arith(ArithmeticType::DIV, col(schema, "id"), lit(Value{int32_t{0}}))
                      ->evaluate(aliceRow(), schema);
    ASSERT_TRUE(result.isErr());
    EXPECT_EQ(result.error().code, Error::Code::InvalidRow);
}

TEST(ArithmeticExpressionTest, ANonNumericOperandIsRejectedAtPlanTime) {
    const Schema schema = usersSchema();

    auto result = ArithmeticExpression::create(ArithmeticType::ADD, col(schema, "name"),
                                               lit(Value{int32_t{1}}));
    ASSERT_TRUE(result.isErr());
    EXPECT_EQ(result.error().code, Error::Code::TypeMismatch);
}

TEST(ArithmeticExpressionTest, NestsInsideAComparison) {
    const Schema schema = usersSchema();
    const Row    row    = aliceRow(); // balance == 100.0

    auto expression = cmp(ComparisonType::GT,
                          arith(ArithmeticType::MUL, col(schema, "balance"), lit(Value{2.0})),
                          lit(Value{150.0}));
    expectPredicate(*expression, row, schema, true);
}

// ─── Type mismatch ───────────────────────────────────────────────────────────

TEST(ComparisonExpressionTest, ComparingAnInt32ColumnToAStringConstantFails) {
    const Schema schema = usersSchema();

    auto result = cmp(ComparisonType::EQ, col(schema, "id"), lit(Value{std::string{"five"}}))
                      ->evaluate(aliceRow(), schema);
    ASSERT_TRUE(result.isErr());
    EXPECT_EQ(result.error().code, Error::Code::TypeMismatch);
}

TEST(ComparisonExpressionTest, ComparingAVarCharColumnToABooleanConstantFails) {
    const Schema schema = usersSchema();

    auto result = cmp(ComparisonType::EQ, col(schema, "name"), lit(Value{true}))
                      ->evaluate(aliceRow(), schema);
    ASSERT_TRUE(result.isErr());
    EXPECT_EQ(result.error().code, Error::Code::TypeMismatch);
}

TEST(ComparisonExpressionTest, ComparingABooleanColumnToAnIntegerConstantFails) {
    // Bools are their own category: `active = 1` is not silently true.
    const Schema schema = usersSchema();

    auto result = cmp(ComparisonType::EQ, col(schema, "active"), lit(Value{int32_t{1}}))
                      ->evaluate(aliceRow(), schema);
    ASSERT_TRUE(result.isErr());
    EXPECT_EQ(result.error().code, Error::Code::TypeMismatch);
}

TEST(ComparisonExpressionTest, TheTypeMismatchMessageNamesBothTypes) {
    const Schema schema = usersSchema();

    auto result = cmp(ComparisonType::EQ, col(schema, "id"), lit(Value{std::string{"five"}}))
                      ->evaluate(aliceRow(), schema);
    ASSERT_TRUE(result.isErr());
    EXPECT_NE(result.error().message.find("INT32"),  std::string::npos)
        << result.error().message;
    EXPECT_NE(result.error().message.find("STRING"), std::string::npos)
        << result.error().message;
}

// ─── coerceTo ────────────────────────────────────────────────────────────────

TEST(ValueCompareTest, CoerceToWidensAndNarrowsWithinTheNumericCategory) {
    auto to_double = coerceTo(Value{int32_t{7}}, ColumnType::DOUBLE);
    ASSERT_TRUE(to_double.isOk()) << to_double.error().message;
    EXPECT_DOUBLE_EQ(std::get<double>(to_double.value()), 7.0);

    auto to_int64 = coerceTo(Value{int32_t{7}}, ColumnType::INT64);
    ASSERT_TRUE(to_int64.isOk()) << to_int64.error().message;
    EXPECT_EQ(std::get<int64_t>(to_int64.value()), 7);

    auto to_int32 = coerceTo(Value{int64_t{7}}, ColumnType::INT32);
    ASSERT_TRUE(to_int32.isOk()) << to_int32.error().message;
    EXPECT_EQ(std::get<int32_t>(to_int32.value()), 7);
}

TEST(ValueCompareTest, CoerceToLeavesStringsAndBooleansAlone) {
    auto to_char = coerceTo(Value{std::string{"ab"}}, ColumnType::CHAR);
    ASSERT_TRUE(to_char.isOk()) << to_char.error().message;
    EXPECT_EQ(std::get<std::string>(to_char.value()), "ab");

    auto to_bool = coerceTo(Value{true}, ColumnType::BOOLEAN);
    ASSERT_TRUE(to_bool.isOk()) << to_bool.error().message;
    EXPECT_TRUE(std::get<bool>(to_bool.value()));
}

TEST(ValueCompareTest, CoerceToRejectsACrossCategoryConversion) {
    auto result = coerceTo(Value{std::string{"ab"}}, ColumnType::INT32);
    ASSERT_TRUE(result.isErr());
    EXPECT_EQ(result.error().code, Error::Code::TypeMismatch);
}
