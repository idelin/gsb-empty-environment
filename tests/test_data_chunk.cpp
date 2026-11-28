#include "test_util.h"

#include "vagg/data_chunk.h"

#include <iostream>
#include <string>
#include <utility>

int main() {
  try {
    vagg::DataChunk chunk;
    auto& ints = chunk.addColumn(vagg::Type::Int64);
    auto& doubles = chunk.addColumn(vagg::Type::Double);
    auto& strings = chunk.addColumn(vagg::Type::String);

    ints.appendInt64(10);
    doubles.appendDouble(1.5);
    strings.appendString("alpha");

    ints.appendNull();
    doubles.appendNull();
    strings.appendString("");

    ints.appendInt64(-7);
    doubles.appendDouble(-2.25);
    strings.appendNull();

    CHECK(chunk.rowCount() == 3);
    CHECK(chunk.columnCount() == 3);
    CHECK(ints.type() == vagg::Type::Int64);
    CHECK(strings.type() == vagg::Type::String);
    CHECK(ints.getInt64(0) == 10);
    CHECK(ints.isNull(1));
    CHECK(!ints.isNull(2));
    CHECK(ints.isValid(2));
    CHECK(ints.getInt64(2) == -7);
    CHECK(doubles.getDouble(0) == 1.5);
    CHECK(doubles.isNull(1));
    CHECK(strings.getString(0) == "alpha");
    CHECK(strings.getString(1).empty());
    CHECK(strings.isNull(2));

    ints.setNull(0, true);
    CHECK(ints.isNull(0));
    ints.setNull(0, false);
    CHECK(ints.getInt64(0) == 10);

    vagg::Vector copied(vagg::Type::String);
    for (std::size_t row = 0; row < strings.size(); ++row) {
      copied.appendFrom(strings, row);
    }
    CHECK(copied.size() == strings.size());
    CHECK(copied.getString(0) == "alpha");
    CHECK(copied.getString(1).empty());
    CHECK(copied.isNull(2));

    chunk.clearRows();
    CHECK(chunk.rowCount() == 0);
    CHECK(chunk.columnCount() == 3);
    CHECK(strings.size() == 0);
    strings.appendString("after-clear");
    CHECK(strings.getString(0) == "after-clear");

    chunk.reserve(100);
    chunk.clear();
    CHECK(chunk.columnCount() == 0);

    bool threw = false;
    try {
      (void)strings.getInt64(0);
    } catch (const std::logic_error&) {
      threw = true;
    }
    CHECK(threw);

    vagg::Vector prefilled_key(vagg::Type::Int64);
    prefilled_key.appendInt64(42);
    vagg::Vector prefilled_value(vagg::Type::Double);
    prefilled_value.appendDouble(4.5);
    vagg::DataChunk prefilled;
    prefilled.addColumn(std::move(prefilled_key));
    prefilled.addColumn(std::move(prefilled_value));
    CHECK(prefilled.rowCount() == 1);
    CHECK(prefilled.column(0).getInt64(0) == 42);
    CHECK(prefilled.column(1).getDouble(0) == 4.5);

    std::cout << "test_data_chunk passed\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "test_data_chunk failed: " << error.what() << '\n';
    return 1;
  }
}
