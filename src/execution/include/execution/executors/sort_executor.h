// src/execution/include/execution/executors/sort_executor.h
#pragma once

#include "execution/executors/abstract_executor.h"
#include "execution/plans/sort_plan_node.h"
#include "execution/run_file.h"

#include <cstddef>
#include <optional>
#include <vector>

namespace execution {

// External merge sort, and the first PIPELINE-BREAKING executor: it cannot emit
// its first tuple until it has consumed its whole child.
//
// init() only rewinds the child and resets state. The sort itself runs lazily, on
// the first next():
//
//   1. RUN GENERATION. Pull up to plan->runSize() tuples from the child, sort them
//      in memory (stable), and write them to a temp file as one sorted "run".
//      Repeat until the child is exhausted.
//   2. K-WAY MERGE. While more than one run remains, merge groups of
//      plan->mergeFanIn() runs into one, with a min-heap over the run heads. Input
//      runs are deleted as soon as they are merged, so disk use stays at about one
//      copy of the data. Ties go to the earlier run, which keeps the whole sort
//      stable.
//   3. OUTPUT BUFFER. The single surviving run file is the sorted output, held on
//      disk. The first runSize() tuples are loaded into memory and served; each
//      later next() serves from memory, and when the batch runs out the next batch
//      is read from the file.
//
// CLEANUP. Every temp file is owned by a TempFile, which deletes it on
// destruction, and cleanup() is idempotent. The files are removed:
//   - as soon as the output file has been read to its end (before the last tuples
//     are even returned),
//   - when next() returns false,
//   - when next() fails,
//   - on init() (rewind), and
//   - in the destructor, for a parent that stops pulling early.
//
// The sort is stable. The output RID is the child's RID, passed through.
//
// A sort key is evaluated once per tuple when the tuple is loaded for a sort or a
// merge, never per comparison. Merge passes re-evaluate it from the tuple read
// back from disk, since run files store tuples only.
class SortExecutor final : public AbstractExecutor {
public:
    SortExecutor(ExecutionContext* context, const SortPlanNode* plan, AbstractExecutor::Ref child);
    ~SortExecutor() override;

    storage::Result<void> init() override;

    // The first call does all the sorting and so can be slow and can fail with any
    // child error, a key-evaluation error, a TypeMismatch from comparing keys, or an
    // I/O error on the temp files.
    storage::Result<bool> next(Tuple* out) override;

    const access_method::Schema& outputSchema() const override {
        return plan_->outputSchema();
    }

private:
    struct Entry {
        Tuple                           tuple;
        std::vector<access_method::Value> keys;
    };

    storage::Result<void> prepareOutput();
    storage::Result<void> generateRuns();
    storage::Result<void> mergeRuns();
    storage::Result<TempFile> mergeGroup(std::size_t begin, std::size_t end);
    storage::Result<void> loadBatch();

    storage::Result<void> makeEntry(Tuple&& tuple, Entry* entry) const;

    // Three-way comparison of two key vectors honouring each key's direction.
    // A comparison error cannot be returned from a std::sort comparator, so the
    // first one is parked in compare_error_ (and the pair is treated as equal);
    // checkCompare() surfaces it.
    int                   compareKeys(const std::vector<access_method::Value>& a,
                                      const std::vector<access_method::Value>& b);
    storage::Result<void> checkCompare();

    // Closes readers and deletes every temp file. Idempotent.
    void cleanup();

    const SortPlanNode*   plan_;
    AbstractExecutor::Ref child_;

    std::vector<TempFile>       runs_;   // sorted runs awaiting a merge
    TempFile                    output_; // the final sorted run
    RunReader                   output_reader_;
    bool                        output_exhausted_ = false; // output_ read to its end

    std::vector<Tuple> batch_;
    std::size_t        batch_pos_ = 0;

    std::optional<storage::Error> compare_error_;

    bool prepared_    = false;
    bool done_        = false;
    bool initialized_ = false;
};

} // namespace execution
