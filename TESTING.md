# Job queue verification

Run the warning-clean build and functional checks with:

```sh
make clean all test
```

The test program checks:

- Out-of-order insertion and due-time ordering (30 ms, 10 ms, then 20 ms).
- Partial expiry and accurate remaining time for a later job.
- Batch expiry, including leftover elapsed time being applied to the next timer.
- Four concurrent producers submitting 120 jobs to four workers; every job
  completes once, no job is observed running early, and both queues drain.

The strict `-Wall -Wextra -Werror -pthread` build and the functional suite
passed in this workspace. An AddressSanitizer/UndefinedBehaviorSanitizer build
was attempted, but the installed compiler cannot link its runtime libraries
(`libasan` and `libubsan` are missing). ThreadSanitizer could not be used for
the same toolchain limitation, so sanitizer verification remains outstanding.
