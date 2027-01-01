# tests/ — test evidence

* `logs/` — captured serial console logs and build facts (tracked; small text).
  These are the primary evidence for every status claim.
* `unit/` — userland unit test sources compiled and run in the FreeBSD build
  VM (e.g. `ans_desc_test.c` for `apple_ans_desc.h` with fake registers;
  no Apple hardware I/O).
* `results/` — machine-readable test results (future).

What VM logs prove and do not prove: `docs/TESTING.md`,
`docs/HARDWARE_SUPPORT.md` §5. Physical Apple Silicon tests require explicit
user approval.
