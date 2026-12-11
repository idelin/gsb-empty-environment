#pragma once

#include "pdbx/star/star_parser.hpp"

#include <functional>
#include <string>
#include <vector>

namespace pdbx::star {

struct LoopCell {
  std::string text;
  ValueSemantic semantic = ValueSemantic::Text;
  SourceLocation location;
};

struct LoopRowEvent {
  std::uint64_t loop_index = 0;
  std::uint64_t row_index = 0;
  std::span<const LoopCell> cells;
};

class RowCollector final : public StarEventHandler {
public:
  using RowCallback = std::function<void(const LoopRowEvent&)>;

  explicit RowCollector(RowCallback callback) : callback_(std::move(callback)) {}

  void on_loop_start(const LoopStartEvent& event) override {
    columns_ = static_cast<std::uint32_t>(event.tags.size());
    current_row_.clear();
    current_row_.reserve(event.tags.size());
  }

  void on_loop_cell(const LoopCellEvent& event) override {
    current_row_.push_back(LoopCell{
        std::string(event.value), event.semantic, event.location});
  }

  void on_loop_record(const LoopRecordEvent& event) override {
    LoopRowEvent row{event.loop_index, event.row_index, current_row_};
    if (callback_) {
      callback_(row);
    }
    current_row_.clear();
  }

  void on_loop_end(const LoopEndEvent&) override {
    current_row_.clear();
    columns_ = 0;
  }

private:
  RowCallback callback_;
  std::vector<LoopCell> current_row_;
  std::uint32_t columns_ = 0;
};

}  // namespace pdbx::star
