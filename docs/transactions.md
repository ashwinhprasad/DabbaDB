# Transactions

Every statement runs in a transaction. The model is pessimistic and lock based, with
**repeatable read** isolation.

## Sessions

- A statement sent without a transaction id is an *autocommit* transaction: the server
  allocates a fresh id, runs it, commits (or rolls back on failure) and forgets it.
- `BEGIN [TRANSACTION]` opens a session and returns its id (`transaction_id` in the
  result, `transaction_state` is `active`). Send that id with each later statement.
  `COMMIT`, `END` (optionally followed by `TRANSACTION`) and `ROLLBACK` finish it.
- The id, not the connection, names the session, so the transport stays stateless. The
  REPL remembers the id for you; HTTP clients pass `transaction_id` (a decimal string)
  in the request.
- A statement that fails inside an explicit transaction rolls the whole transaction
  back (state `aborted`); its id is then invalid.
- Nested `BEGIN` is refused.
- Ids come from a process-wide counter and are never reused.

## Locks

`src/transaction/lock_manager.*` implements multigranularity locking
(`IS IX S SIX X`) over three kinds of resource: the catalog, a table and a row.

| Operation | Catalog | Table | Row |
|---|---|---|---|
| read an existing row | S | IS | S |
| insert, update, delete | S | IX | X |
| `CREATE TABLE` | X | | |

- Locks are held until the transaction ends (strict two-phase locking).
- A scan with a predicate (`WHERE` over a table) locks only the rows that *match* it, in S
  (or X for `UPDATE`/`DELETE`, so there is no S to X upgrade). Rows that do not match are
  never locked long term. Predicate reads take **no** range or predicate lock.
- A scan never acts on a value written by another uncommitted transaction. A row on which
  another transaction holds X (including an uncommitted delete) is waited for, then re-read
  and the predicate is re-evaluated. See `TableHeap::scanPage`.
- Isolation: returned rows stay locked until commit, so they are repeatable. Non-matching
  rows are not, so another transaction may change one into a match and a re-scan can return
  extra rows (a phantom, allowed by ANSI REPEATABLE READ). Insert phantoms were always
  possible. Pushdown does not reduce IO; it reduces lock work and contention.
- Requests queue first in, first out and a request never overtakes an earlier
  incompatible one. A request that already holds a lock is upgraded in place.
- A wait ends with a `LockTimeout` after `Database::Options::lock_timeout` (default
  5 s), or at once if the transaction is rolled back or the database shuts down.
- Never wait for a logical lock while holding a page latch. Under a latch only
  `tryAcquire` and the non-acquiring probes are used. Debug builds abort if a blocking
  `acquire` runs with a latch held (`storage/common/latch_tracker.h`).

### Deadlocks

Deadlock *detection* is not implemented. `DeadlockDetector` is only a scheduler
skeleton: `start()`, `stop()` and `runOnce()` are empty and `LockManager::waits()`
returns the wait-for edges it will need. Until it exists the lock timeout is what
breaks a deadlock.

## Undo and rollback

Before a row is changed the heap records the **physical before-image of that row's slot**
(offset, length and bytes; plus a flag for freshly inserted rows) in the transaction's
`UndoLog`. Rollback applies the records newest first. Slots, not pages, are restored
because other transactions may be changing neighbouring rows of the same page.

The log lives in server memory. Past `undo_memory_threshold` (default 8 MiB) it moves to
`<data_dir>/tmp/undo_<id>.txn`; the file is read backwards on rollback and is deleted on
commit, rollback, failure and at start up.

Deleted slots are protected by the deleter's row lock, and new rows do not reuse a slot
whose lock is held by someone else, so rolling back a delete can always put the row
back.

`CREATE TABLE` is transactional too: the catalog rows are undone on rollback, and the
catalog lock keeps other transactions from seeing, or racing with, an uncommitted table.

## Limits

- No write-ahead log. The buffer pool may write pages of an uncommitted transaction, and
  the undo log is not durable, so a crash in the middle of a transaction is not
  recovered. Closing the database cleanly rolls back open transactions.
- No deadlock detection (see above) and no idle-session timeout.
- `DROP TABLE` is not executable yet.

## Tests

`lock_manager_test`, `undo_log_test` and `transaction_test` (in `tests/transaction`),
plus transaction cases in the parser, server/client/REPL and web API suites.
