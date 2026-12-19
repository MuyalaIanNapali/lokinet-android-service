# Phase 7: Final clean-up

## Goal
The tree contains only what the Android library uses. The build files have no dead branches, the licences are complete, and the docs match reality.

## Prerequisites
- Phase 6 remaining work (`07-phase6-server-and-end-to-end.md` §6.9, R1–R10 and R12) closed, or each open item deferred by the owner in writing.
Phase 6 "go". Save a dated copy of the final patch set first.

## Method
Remove a group of files, build all ABIs and the host from clean, run `pair-test.sh`, then restore anything that turns out to be needed.

## Tasks
1. **Unused sources and headers.** Phase 0 already removed everything the build doesn't touch. Re-run the used-files collection (Phase 0 task 0.2 step 4) with the final build. Remove anything that is now unused, for example code made dead by Phase 1 options.
2. **CMake.**
   - Remove options and branches for platforms and features that are not built: Windows, Apple, daemon, tests, hive, GUI, installer, peerstats, bootstrap tool, systemd.
   - Keep `llarp/` sources that are diffed against the reference unchanged in content.
3. **Third-party trees.** Remove docs, tests, examples and CI files from `external/*`. Keep every licence.
4. **`THIRD-PARTY-LICENSES.md`.** List each bundled or statically linked component with its licence:
   - the Oxen components and Lokinet (GPLv3, which makes the combined library GPLv3);
   - libuv, libsodium, libzmq (MPL-2.0), unbound (BSD), OpenSSL (Apache-2.0), expat, zlib, ngtcp2, fmt, spdlog, nlohmann, uvw, libntrup.

   State the GPLv3 consequence for the app plainly.
5. **`readme.md`.** Cover:
   - status (0.9.16 mainnet, plus local patches);
   - how to build;
   - the C API including the functions added here;
   - the JNI contract (link to `android/README.md`);
   - security notes;
   - how to regenerate and apply the server patch;
   - the rule that client and server must come from the same base plus patches.
6. **Memory.** Update the project memories (Lokinet and the app `lokinet-transport-design`) with the final decisions, API names and SNApp test address.
7. **Final run from clean.** All ABIs, `check-elf.sh`, host ASan `pair-test.sh`, `e2e.sh`, the instrumented tests, and the daemon build from reference plus patches. Record the file count and library sizes.

## Verification checklist
- [x] Everything in task 7 passes (except the app's instrumented tests, which are in the app repo)
- [x] Every row in `00-findings.md` has a status

## Log
- 2026-12-19: tasks 1-6 done; see `progress.md`. Task 7, final run from clean:
  - Results: 985 tracked files; all builds clean, with no warnings in our code; `check-elf` OK on all 3 ABIs. Sizes: helper 10.68 / 9.68 / 11.14 MB, liblokinet 14.14 / 12.37 / 14.58 MB (arm64 / v7a / x86_64). The daemon rebuilt from upstream plus the patch is identical to the deployed one (0dfcf5c60676). e2e 7/7, Redmi 7/7.
  - ASan pair test 6/6 after fixing the probe's serve mode, which has to publish since R12.
  - Not run: the app's instrumented tests, which belong to the app repo.
  - The ASan use-after-free seen once after a UDP establish timeout was in the test probe (it returned from main without freeing the context). Fixed: 3 of 12 runs before, 0 of 12 after.
