#pragma once

#include "transaction/transaction_manager.h"

namespace transaction {
// Scheduler extension point. No worker is started and no victim is selected in
// this version. LockManager::waits() includes granted-lock and FIFO dependencies.
class DeadlockDetector {
public:
    DeadlockDetector(LockManager& locks, TransactionManager& transactions)
        : locks_(locks), transactions_(transactions) {}
    void start();
    void stop();
    void runOnce();
private:
    LockManager& locks_;
    TransactionManager& transactions_;
};
} // namespace transaction
