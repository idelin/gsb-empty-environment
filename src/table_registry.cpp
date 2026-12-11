#include "bufr_stream/bufr.hpp"

namespace bufr {

namespace {

TableBEntry b(std::uint32_t code, std::string name, std::string unit,
              std::int32_t scale, std::int64_t reference, std::uint32_t width) {
    return TableBEntry{code, std::move(name), std::move(unit), scale, reference, width};
}

} // namespace

TableRegistry::TableRegistry() {
    add_builtin_tables();
}

void TableRegistry::add_table_b(TableBEntry entry) {
    table_b_[entry.code] = std::move(entry);
}

void TableRegistry::add_table_d(std::uint32_t code, std::vector<std::uint32_t> children) {
    table_d_[code] = std::move(children);
}

const TableBEntry* TableRegistry::find_table_b(std::uint32_t code) const noexcept {
    auto it = table_b_.find(code);
    return it == table_b_.end() ? nullptr : &it->second;
}

const std::vector<std::uint32_t>* TableRegistry::find_table_d(std::uint32_t code) const noexcept {
    auto it = table_d_.find(code);
    return it == table_d_.end() ? nullptr : &it->second;
}

void TableRegistry::add_builtin_tables() {
    add_table_b(b(1, "Table A entry", "CCITT IA5", 0, 0, 24));
    add_table_b(b(20, "Element data width", "CCITT IA5", 0, 0, 24));
    add_table_b(b(30, "Descriptor defining sequence", "CCITT IA5", 0, 0, 48));

    add_table_b(b(1001, "WMO block number", "Numeric", 0, 0, 7));
    add_table_b(b(1002, "WMO station number", "Numeric", 0, 0, 10));
    add_table_b(b(1003, "Station type", "Code table", 0, 0, 8));
    add_table_b(b(1015, "Station or site name", "CCITT IA5", 0, 0, 64));
    add_table_b(b(1035, "Originating centre", "Code table", 0, 0, 16));

    add_table_b(b(2001, "Type of station", "Code table", 0, 0, 2));
    add_table_b(b(2011, "Instrument type", "Code table", 0, 0, 8));

    add_table_b(b(4001, "Year", "Year", 0, 0, 12));
    add_table_b(b(4002, "Month", "Month", 0, 0, 4));
    add_table_b(b(4003, "Day", "Day", 0, 0, 5));
    add_table_b(b(4004, "Hour", "Hour", 0, 0, 5));
    add_table_b(b(4005, "Minute", "Minute", 0, 0, 6));
    add_table_b(b(4006, "Second", "Second", 0, 0, 6));

    add_table_b(b(5001, "Latitude (high accuracy)", "Degree", 5, -9000000, 25));
    add_table_b(b(5002, "Latitude (coarse accuracy)", "Degree", 2, -9000, 15));
    add_table_b(b(6001, "Longitude (high accuracy)", "Degree", 5, -18000000, 26));
    add_table_b(b(6002, "Longitude (coarse accuracy)", "Degree", 2, -18000, 16));
    add_table_b(b(7001, "Height of station above mean sea level", "Metre", 0, -400, 15));
    add_table_b(b(7002, "Height of barometer above mean sea level", "Metre", 0, -400, 15));

    add_table_b(b(10004, "Pressure", "Pa", -1, 0, 14));
    add_table_b(b(10005, "Pressure reduced to mean sea level", "Pa", -1, 0, 14));
    add_table_b(b(11001, "Wind direction", "Degree", 0, 0, 9));
    add_table_b(b(11012, "Wind speed at 10 m", "m/s", 1, 0, 12));
    add_table_b(b(12001, "Air temperature", "K", 1, 0, 12));
    add_table_b(b(12002, "Dew point temperature", "K", 1, 0, 12));
    add_table_b(b(12101, "Temperature", "K", 1, 0, 12));

    add_table_b(b(31000, "Short delayed descriptor replication factor", "Numeric", 0, 0, 1));
    add_table_b(b(31001, "Delayed descriptor replication factor", "Numeric", 0, 0, 8));
    add_table_b(b(31002, "Extended delayed descriptor replication factor", "Numeric", 0, 0, 16));

    add_table_d(301001, {1001, 1002});
    add_table_d(301004, {1001, 1002, 1015, 2001});
    add_table_d(301011, {4001, 4002, 4003});
    add_table_d(300010, {101000, 31001, 301001});
}

} // namespace bufr
