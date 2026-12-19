# Phase 2: Compiler clean-up

## Goal
The code compiled into `liblokinet.so` builds without warnings on NDK clang and host GCC/clang with warnings as errors. It also runs under AddressSanitizer, UndefinedBehaviorSanitizer and ThreadSanitizer on host, with every report triaged.

## Prerequisites
Phase 1.

## Constraint
Edits in `llarp/` go into the server patch. Keep each fix on its own line, behaviour-preserving, and don't reformat.

## Tasks

### 2.1 Honest warning list
- Build one Android ABI and the host debug variant without `-j`, capturing output.
- Group warnings by flag and by file, restricted to this project's sources (`llarp/`, `crypto/`, `include/`, `tools/`).
- Save to `docs/plan/warnings-baseline.txt`.
- Temporarily remove any `-Wno-*` that hides warnings (for example `-Wno-deprecated-declarations`).

### 2.2 Fix warnings
Same rules as the 0.10 plan (`../plan-0.10-abandoned/03-phase2-compiler-cleanup.md`, task 2.2):
- **Fall-through:** an intended fall-through gets `[[fallthrough]]`; an unintended one is a bug, so fix it and add a finding.
- **Sign comparisons:** fix at the declaration.
- **Unused items:** remove them.
- **Deprecated API use:** use the replacement.
- **`<ciso646>` (H5):** remove the include and use `<version>` or nothing.

### 2.3 Warnings as errors
Turn on `WARNINGS_AS_ERRORS` (existing option) in `contrib/android-configure.sh` and `contrib/host.sh`. Confirm with `make VERBOSE=1` that third-party targets don't get `-Werror`. Silence autotools dependencies with `-w` in their `CFLAGS`.

### 2.4 Asserts
Find `assert(...)` calls with side effects, and network-reachable asserts on peer input, in the compiled files. Convert the latter to checked early returns and list them as findings.

### 2.5 Sanitizers
Run `pair-test.sh` against builds from `host.sh asan` and then `host.sh tsan`, and triage every report:
- Fix reports in `llarp/`.
- Record reports in dependencies, with a narrow suppression in `contrib/sanitizer-suppressions.txt`.
- Treat a TSan report about context state touched from the C API thread as a real finding. `lokinet_shared.cpp` locks a mutex but calls into the router from the caller's thread in places.

### 2.6 Hardening flags
Release builds have:
- `-fstack-protector-strong`
- `-D_FORTIFY_SOURCE=2`
- `-Wl,-z,relro,-z,now`
- `-Wl,-z,noexecstack`

Verify with `llvm-readelf -dW` (`BIND_NOW`) and `-lW` (`GNU_STACK RW`).

## Verification checklist
- [ ] Baseline warnings file saved
- [ ] All ABIs and host build with warnings as errors
- [ ] ASan/UBSan `pair-test.sh` clean or triaged
- [ ] TSan triaged
- [ ] Hardening flags confirmed
- [ ] Patch hunks reviewed: only warning, assert and sanitizer fixes

## Log
