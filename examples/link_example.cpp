#include "pdbx/star/row_collector.hpp"
#include "pdbx/star/star_parser.hpp"

#include <cstdint>
#include <iostream>
#include <string_view>

using namespace pdbx::star;

int main() {
  std::uint64_t row_count = 0;
  RowCollector collector([&](const LoopRowEvent& row) {
    ++row_count;
    std::cout << "row " << row.row_index << ':';
    for (const LoopCell& cell : row.cells) {
      std::cout << ' ' << cell.text;
    }
    std::cout << '\n';
  });

  Parser parser(&collector);
  constexpr std::string_view sample =
      "data_demo\n"
      "LOOP_\n"
      "_a\n"
      "_b\n"
      "1 2\n"
      "3 4\n";
  parser.feed(sample);
  parser.finish();

  std::cout << "rows=" << row_count
            << " diagnostics=" << parser.counters().diagnostics << '\n';
  return parser.counters().diagnostics == 0 ? 0 : 1;
}
