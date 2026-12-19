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
- [ ] Everything in task 7 passes
- [ ] Every row in `00-findings.md` has a status

## Log
