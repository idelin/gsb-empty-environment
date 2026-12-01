#pragma once

#include "extsort/record.hpp"

#include <functional>
#include <vector>

namespace extsort {

// Pull-based input. Return false when no more records are available.
class IRecordSource {
public:
    virtual ~IRecordSource() = default;
    virtual bool next(Record& out) = 0;
};

// Push-based output. Returning false aborts the sort early (the engine
// still cleans up every temporary block).
class IRecordSink {
public:
    virtual ~IRecordSink() = default;
    virtual bool emit(const Record& rec) = 0;
};

// Adapts any callable: bool(Record&).
class CallbackSource final : public IRecordSource {
public:
    explicit CallbackSource(std::function<bool(Record&)> fn)
        : fn_(std::move(fn)) {}
    bool next(Record& out) override { return fn_(out); }

private:
    std::function<bool(Record&)> fn_;
};

// Reads records from a contiguous in-memory collection without copying
// the whole input again.
class VectorSource final : public IRecordSource {
public:
    explicit VectorSource(const std::vector<Record>& records)
        : records_(records) {}
    bool next(Record& out) override {
        if (index_ >= records_.size()) return false;
        out = records_[index_++];
        return true;
    }

private:
    const std::vector<Record>& records_;
    std::size_t index_ = 0;
};

// Adapts any callable: bool(const Record&).
class CallbackSink final : public IRecordSink {
public:
    explicit CallbackSink(std::function<bool(const Record&)> fn)
        : fn_(std::move(fn)) {}
    bool emit(const Record& rec) override { return fn_(rec); }

private:
    std::function<bool(const Record&)> fn_;
};

// Collects emitted records into an in-memory vector. Only appropriate when
// the final result fits in memory; production callers should stream through
// a custom IRecordSink instead.
class VectorSink final : public IRecordSink {
public:
    bool emit(const Record& rec) override {
        out_.push_back(rec);
        return true;
    }
    std::vector<Record> out_;
};

} // namespace extsort
