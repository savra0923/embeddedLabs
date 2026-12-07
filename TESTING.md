# Job queue verification

Run the warning-clean build and functional checks with:

```sh
make clean all test
```

The test program prints the delta chain for model cases and, for every real
worker execution, prints the job ID, submission time, requested delay, due
time, actual start time, lateness, run count, and pass/fail status. Times are
milliseconds relative to the start of the test process.

The test program checks and labels the TC-1.1 through TC-3.3 scenarios:

- Out-of-order insertion and due-time ordering (30 ms, 10 ms, then 20 ms).
- Partial expiry and accurate remaining time for a later job.
- Batch expiry, including leftover elapsed time being applied to the next timer.
- Four concurrent producers submitting 40 jobs to four workers; every job
  completes once, no job is observed running early, and both queues drain.
- A worker waiting before any job matures, and shutdown with ready, pending,
  and in-flight work.

The deterministic timing scenarios print each relative delta and the ready
jobs after each advancement. The threaded scenario prints actual per-job
timestamps so scheduling delay is visible instead of being summarized as only
"passed".

The strict `-Wall -Wextra -Werror -pthread` build and the functional suite
passed in this workspace. An AddressSanitizer/UndefinedBehaviorSanitizer build
was attempted, but the installed compiler cannot link its runtime libraries
(`libasan` and `libubsan` are missing). ThreadSanitizer could not be used for
the same toolchain limitation, so sanitizer verification remains outstanding.
