#include "transaction/deadlock_detector.h"

namespace transaction {
void DeadlockDetector::start() { /* TODO: schedule periodic runOnce(). */ }
void DeadlockDetector::stop() { /* TODO: signal and join the scheduler. */ }
void DeadlockDetector::runOnce() {
    // TODO: snapshot waits(), detect cycles, select a victim and request abort.
}
} // namespace transaction
