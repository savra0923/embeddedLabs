# Student Guide: Multi-Threaded Timed Job Queue (`תור הפרשים`)

## What Is a Delta Queue (`תור הפרשים`)?

A **delta queue** (`תור הפרשים`) is a timer queue ordered by scheduled execution time in which each entry records only the time interval since the entry immediately ahead of it, rather than an absolute timestamp or cumulative delay. Advancing time only needs to update the head of the queue, while subsequent entries stay relative to the item in front of them.

## Overview & Prerequisites

Starting from `job-queue3.c`, you will extend a multi-threaded job queue so tasks can be scheduled with a delay and executed by worker threads only once their timer expires.

* **Build Environment:** Compile with `-Wall -Wextra -Werror -pthread` and fix all warnings.

* **Baseline Code:** Start from `job-queue3.c` and preserve clean memory and thread lifecycle management.

* **Deliverables:** Submit your source code and a brief test summary showing your verification cases and concurrency checks.

## What to Do

### 1. Design the Timed Queue Model

* Extend the job representation and queue structure from `job-queue3.c` so each job carries a relative delay in the delta queue (`תור הפרשים`).

* Keep timer ordering and ready-to-run job availability distinct so unmatured jobs are never handed to workers early.

### 2. Support Delayed Job Submission

* Provide a way to submit jobs with a delay so they are inserted into the delta queue without becoming immediately available to worker threads.

### 3. Advance Time & Release Mature Jobs

* Drive time forward (using a dedicated timer) so jobs whose timers have elapsed are released to workers.

* Handle multiple expirations on a single time step and leftover elapsed time cleanly.

### 4. Coordinate Worker Threads Safely

* Adapt the synchronization and worker execution flow from `job-queue3.c` so worker threads block until ready jobs exist, process each job once, and free completed jobs without data races, deadlocks, or leaks.

## Verification & Testing Checklist

* **Out-of-Order Scheduling:** Submit jobs with varying and non-ascending delays and verify they run in due-time order.

* **Batch & Partial Expiration:** Test advancing time enough to trigger multiple jobs at once while leaving later jobs with accurate remaining time.

* **Concurrency & Stress Testing:** Run multiple threads concurrently under stress tests and thread/address sanitizers to confirm race-free, leak-free execution.

## Submission Checklist 
* **Source Code:** Commit all source files to a new git branch called "deltaq".

=== END OF FILE ===
