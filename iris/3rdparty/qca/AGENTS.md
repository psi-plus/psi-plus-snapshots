# Repository instructions

QCA is a general-purpose cryptography library. Providers implement reusable
algorithms, protocols and QCA API contracts for any compatible caller.

## Documentation and language

- All documentation committed or pushed to this repository must be in English.
  This includes READMEs, audit reports, design notes, changelogs, contribution
  instructions, and prose added to code comments or test descriptions.
- Deliberately non-English test data and localization resources are allowed;
  describe their purpose in English.
- Keep published documentation, code comments and tests independent of specific
  downstream applications or frameworks. Describe requirements through public
  APIs, algorithms, formats and protocol standards.
- Do not add downstream project names, application-specific build flags, local
  workspace paths, integration reports or deployment recipes to repository
  content. Keep such working notes outside version control.
- Preserve required copyright and license attribution and the library's actual
  upstream, source and support URLs.

## Implementation and verification

Security of sensitive data and performance of operations that need it are the
primary implementation goals. Maintain clear architecture and document provider
contracts, assumptions and limits.

- Prefer native operating-system cryptographic APIs wherever they implement the
  required contract. Do not replace working native primitives with portable code.
- Where native support is insufficient, keep portable implementations reusable
  by providers as independent, internal static-library targets. Each provider
  must explicitly select only the missing primitives or modes it needs; do not
  link a monolithic fallback library or rely on dead-code elimination. Avoid
  provider-to-provider dependencies and new mandatory runtime libraries.
- Keep secrets in protected, wiping storage throughout their lifetime, including
  temporary conversions, reallocations, cross-thread handoff and native API
  buffers. Avoid unnecessary copies, plaintext logs and persistent storage.
  Wipe sensitive material on success, failure, cancellation and destruction
  using a non-elidable mechanism. Document guarantees that depend on the OS,
  caller or remote endpoint; do not claim local memory protection controls
  remote copies or that best-effort page locking guarantees no paging.
- Preserve authentication and confidentiality across transport and storage
  boundaries; never expose unauthenticated plaintext where the API promises
  authenticated output. Fail closed on invalid inputs, native errors and
  unsupported modes.
- Prefer native acceleration, bounded allocations and incremental processing.
  Measure relevant hot paths and bulk operations when changing their
  implementation. Do not sacrifice cryptographic security or side-channel
  resistance for speed.
- Avoid avoidable heap allocations, copies, string conversions and repeated
  algorithm-name parsing, especially in hot paths, setup/reset and clone.
  Use literal names in the native API's encoding, non-owning views where
  supported, and reusable contexts instead of constructing temporary objects.
  Check adjacent code for the same inefficiencies when optimizing a path.

- Do not introduce application-specific behavior or special cases. Add a
  reusable capability or fix the relevant library/provider contract instead.
- Document partial provider support explicitly. A key type or protocol feature
  name must not be presented as proof that all related operations work.
- Verify public API behavior, unsupported operations, failure paths, secret
  lifetimes and interoperability as appropriate for a cryptographic change.
- Keep cryptographic processing bounded and linear where applicable. Avoid
  repeated whole-message copies and unnecessary retention of sensitive data.
- Do not expand a documentation cleanup into new cryptographic functionality.

## CMake and build configuration

- Use non-deprecated CMake commands and policies compatible with the repository's
  declared minimum CMake version. Do not keep an obsolete code path or set a
  policy to OLD merely to suppress a deprecation diagnostic. If compatibility
  truly requires a fallback, document the affected version and reason.
- Use `execute_process(COMMAND "${executable}" arg1 arg2 ...)` instead of
  `exec_program()`. Pass the executable and each argument separately, quote
  paths, strip trailing output whitespace when reading values, and check
  `RESULT_VARIABLE` (including failure to start). Report useful diagnostics;
  never treat failed command output as a valid configuration value.
- Detect optional SDK/API capabilities with the relevant compile/link checks
  instead of inferring them solely from the OS or compiler ID. Keep probe and
  dependency settings scoped, use imported targets where available, and never
  run target binaries during cross-compilation.
- Preserve the supported toolchains and Qt versions. Exercise changed
  configuration logic with focused tests (including paths containing spaces and
  failure cases when relevant) without adding redundant full builds.

## Releases

- After explicit release authorization, verify master CI and the locked release dependencies. Create `release/<tag>` (for example `release/v3.4.2`) at the reviewed current master SHA; do not ask the maintainer to create a tag manually when branch creation is available.
- The branch create event runs `.github/workflows/release.yml`. QCA package version detection requires a Git tag, so the workflow creates an immutable tag at the verified SHA before dispatching the package matrix. A release is published only after the complete tagged matrix and archives pass validation.
- Never move an existing tag or retarget a release branch. Diagnose failures and retry the existing workflow; manual dispatch and tag-push release entry points remain supported. Verify the published assets before reporting success.
