// src/execution/src/sort_executor.cpp
#include "execution/executors/sort_executor.h"

#include "execution/value_compare.h"

#include <algorithm>
#include <queue>

namespace execution {

using access_method::Value;
using storage::Error;
using storage::Result;

SortExecutor::SortExecutor(ExecutionContext* context, const SortPlanNode* plan,
                           AbstractExecutor::Ref child)
    : AbstractExecutor(context), plan_(plan), child_(std::move(child)) {}

SortExecutor::~SortExecutor() {
    cleanup();
}

void SortExecutor::cleanup() {
    output_reader_.close();
    output_.remove();
    runs_.clear(); // each TempFile deletes its file
}

Result<void> SortExecutor::init() {
    cleanup();
    batch_.clear();
    batch_pos_        = 0;
    output_exhausted_ = false;
    compare_error_.reset();
    prepared_    = false;
    done_        = false;
    initialized_ = false;

    auto child_result = child_->init();
    if (child_result.isErr()) {
        return child_result;
    }
    initialized_ = true;
    return Result<void>::ok();
}

int SortExecutor::compareKeys(const std::vector<Value>& a, const std::vector<Value>& b) {
    const std::vector<SortKey>& keys = plan_->keys();
    for (std::size_t i = 0; i < keys.size(); ++i) {
        auto ordering = compareValues(a[i], b[i]);
        if (ordering.isErr()) {
            if (!compare_error_.has_value()) {
                compare_error_ = ordering.error();
            }
            return 0;
        }
        if (ordering.value() != 0) {
            return keys[i].ascending ? ordering.value() : -ordering.value();
        }
    }
    return 0;
}

Result<void> SortExecutor::checkCompare() {
    if (compare_error_.has_value()) {
        return Result<void>::err(*compare_error_);
    }
    return Result<void>::ok();
}

Result<void> SortExecutor::makeEntry(Tuple&& tuple, Entry* entry) const {
    entry->keys.clear();
    entry->keys.reserve(plan_->keys().size());
    for (const SortKey& key : plan_->keys()) {
        auto value = key.expression->evaluate(tuple.row, plan_->outputSchema());
        if (value.isErr()) {
            return Result<void>::err(value.error());
        }
        entry->keys.push_back(value.take());
    }
    entry->tuple = std::move(tuple);
    return Result<void>::ok();
}

Result<void> SortExecutor::generateRuns() {
    const std::size_t run_size = plan_->runSize();
    bool              child_done = false;

    while (!child_done) {
        std::vector<Entry> buffer;
        buffer.reserve(std::min<std::size_t>(run_size, 1024));

        while (buffer.size() < run_size) {
            Tuple tuple;
            auto  has_tuple = child_->next(&tuple);
            if (has_tuple.isErr()) {
                return Result<void>::err(has_tuple.error());
            }
            if (!has_tuple.value()) {
                child_done = true;
                break;
            }
            Entry entry;
            auto  made = makeEntry(std::move(tuple), &entry);
            if (made.isErr()) {
                return made;
            }
            buffer.push_back(std::move(entry));
        }
        if (buffer.empty()) {
            break;
        }

        std::stable_sort(buffer.begin(), buffer.end(), [this](const Entry& a, const Entry& b) {
            return compareKeys(a.keys, b.keys) < 0;
        });
        auto sorted = checkCompare();
        if (sorted.isErr()) {
            return sorted;
        }

        auto path = context()->newTempPath("sort_run");
        if (path.isErr()) {
            return Result<void>::err(path.error());
        }
        TempFile file(path.value());
        auto     writer = RunWriter::create(file.path(), plan_->outputSchema());
        if (writer.isErr()) {
            return Result<void>::err(writer.error());
        }
        RunWriter run_writer = writer.take();
        for (const Entry& entry : buffer) {
            auto appended = run_writer.append(entry.tuple);
            if (appended.isErr()) {
                return appended;
            }
        }
        auto finished = run_writer.finish();
        if (finished.isErr()) {
            return finished;
        }
        runs_.push_back(std::move(file));
    }
    return Result<void>::ok();
}

Result<TempFile> SortExecutor::mergeGroup(std::size_t begin, std::size_t end) {
    using Out = Result<TempFile>;

    std::vector<RunReader> readers;
    readers.reserve(end - begin);
    for (std::size_t i = begin; i < end; ++i) {
        auto reader = RunReader::open(runs_[i].path(), plan_->outputSchema());
        if (reader.isErr()) {
            return Out::err(reader.error());
        }
        readers.push_back(reader.take());
    }

    struct HeapItem {
        Entry       entry;
        std::size_t run; // index into readers; the tie-break that keeps the merge stable
    };
    // priority_queue pops the "largest", so this says "a comes after b".
    auto after = [this](const HeapItem& a, const HeapItem& b) {
        const int ordering = compareKeys(a.entry.keys, b.entry.keys);
        return ordering > 0 || (ordering == 0 && a.run > b.run);
    };
    std::priority_queue<HeapItem, std::vector<HeapItem>, decltype(after)> heap(after);

    auto pullFrom = [&](std::size_t run) -> Result<void> {
        Tuple tuple;
        auto  has_tuple = readers[run].next(&tuple);
        if (has_tuple.isErr()) {
            return Result<void>::err(has_tuple.error());
        }
        if (!has_tuple.value()) {
            return Result<void>::ok();
        }
        HeapItem item{Entry{}, run};
        auto     made = makeEntry(std::move(tuple), &item.entry);
        if (made.isErr()) {
            return made;
        }
        heap.push(std::move(item));
        return checkCompare();
    };

    for (std::size_t run = 0; run < readers.size(); ++run) {
        auto pulled = pullFrom(run);
        if (pulled.isErr()) {
            return Out::err(pulled.error());
        }
    }

    auto path = context()->newTempPath("sort_run");
    if (path.isErr()) {
        return Out::err(path.error());
    }
    TempFile merged(path.value());
    auto     writer = RunWriter::create(merged.path(), plan_->outputSchema());
    if (writer.isErr()) {
        return Out::err(writer.error());
    }
    RunWriter run_writer = writer.take();

    while (!heap.empty()) {
        HeapItem item = std::move(const_cast<HeapItem&>(heap.top()));
        heap.pop();
        auto appended = run_writer.append(item.entry.tuple);
        if (appended.isErr()) {
            return Out::err(appended.error());
        }
        auto pulled = pullFrom(item.run);
        if (pulled.isErr()) {
            return Out::err(pulled.error());
        }
        auto compared = checkCompare();
        if (compared.isErr()) {
            return Out::err(compared.error());
        }
    }
    auto finished = run_writer.finish();
    if (finished.isErr()) {
        return Out::err(finished.error());
    }
    return Out::ok(std::move(merged));
}

Result<void> SortExecutor::mergeRuns() {
    const std::size_t fan_in = plan_->mergeFanIn();

    while (runs_.size() > 1) {
        std::vector<TempFile> next_runs;
        for (std::size_t begin = 0; begin < runs_.size(); begin += fan_in) {
            const std::size_t end = std::min(begin + fan_in, runs_.size());
            if (end - begin == 1) {
                next_runs.push_back(std::move(runs_[begin]));
                continue;
            }
            auto merged = mergeGroup(begin, end);
            if (merged.isErr()) {
                return Result<void>::err(merged.error());
            }
            next_runs.push_back(merged.take());
            for (std::size_t i = begin; i < end; ++i) {
                runs_[i].remove();
            }
        }
        runs_ = std::move(next_runs);
    }
    return Result<void>::ok();
}

Result<void> SortExecutor::prepareOutput() {
    auto generated = generateRuns();
    if (generated.isErr()) {
        return generated;
    }
    auto merged = mergeRuns();
    if (merged.isErr()) {
        return merged;
    }

    if (runs_.empty()) { // an empty input produces no files at all
        output_exhausted_ = true;
        return Result<void>::ok();
    }
    output_ = std::move(runs_[0]);
    runs_.clear();

    auto reader = RunReader::open(output_.path(), plan_->outputSchema());
    if (reader.isErr()) {
        return Result<void>::err(reader.error());
    }
    output_reader_ = reader.take();
    return Result<void>::ok();
}

Result<void> SortExecutor::loadBatch() {
    batch_.clear();
    batch_pos_ = 0;
    if (output_exhausted_) {
        return Result<void>::ok();
    }

    const std::size_t batch_size = plan_->runSize();
    batch_.reserve(std::min<std::size_t>(batch_size, 1024));
    while (batch_.size() < batch_size) {
        Tuple tuple;
        auto  has_tuple = output_reader_.next(&tuple);
        if (has_tuple.isErr()) {
            return Result<void>::err(has_tuple.error());
        }
        if (!has_tuple.value()) {
            output_exhausted_ = true;
            break;
        }
        batch_.push_back(std::move(tuple));
    }
    if (output_exhausted_) {
        // Everything left is in memory now; the disk copy is no longer needed.
        cleanup();
    }
    return Result<void>::ok();
}

Result<bool> SortExecutor::next(Tuple* out) {
    if (!initialized_) {
        return Result<bool>::err(
            Error::executorNotInitialized("SortExecutor::next() called before init()"));
    }
    if (done_) {
        return Result<bool>::ok(false);
    }

    if (!prepared_) {
        auto prepared = prepareOutput();
        if (prepared.isErr()) {
            cleanup();
            return Result<bool>::err(prepared.error());
        }
        prepared_ = true;
        auto loaded = loadBatch();
        if (loaded.isErr()) {
            cleanup();
            return Result<bool>::err(loaded.error());
        }
    }

    if (batch_pos_ >= batch_.size()) {
        auto loaded = loadBatch();
        if (loaded.isErr()) {
            cleanup();
            return Result<bool>::err(loaded.error());
        }
        if (batch_.empty()) {
            cleanup();
            done_ = true;
            return Result<bool>::ok(false);
        }
    }

    *out = std::move(batch_[batch_pos_++]);
    return Result<bool>::ok(true);
}

} // namespace execution
