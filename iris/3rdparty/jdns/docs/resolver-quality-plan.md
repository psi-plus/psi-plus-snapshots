# JDNS resolver quality plan

This plan covers the C resolver, including the datagram, native asynchronous
and multicast entry points. Keep the public structures, callback signatures,
exported API and installed target names compatible with JDNS 3.1.4.
Use a private implementation for additional clock, cache and endpoint state.

## Work and acceptance criteria

1. **Parsing and transport boundaries.** Reject unsupported wire labels
   and incomplete sections before delivery. Use the platform numeric address
   parser. Unify validation of ordinary unicast questions, IDs, classes and
   response flags. Match UDP replies against destinations actually used by
   that query. Keep legacy unicast mDNS separate. Verify that rejected input
   never adds a cache entry and that a later valid reply can still complete.
2. **Unicast caching.** Use the remaining TTL on a cache hit. Derive negative
   lifetimes from the authority SOA and distinguish NXDOMAIN from NODATA.
   Never report truncated data as complete or cache it. Respect transport
   ownership of TCP retries. Exercise cancellation, aliases and zero TTL.
3. **Time and multicast caching.** Extend the existing millisecond callback
   internally across signed and unsigned wrap. Keep expiry, refresh and
   deletion deadlines distinct. Use deterministic clocks for refresh, grace
   periods, rescue, burst updates, timer wrap and long idle periods.
4. **Discovery and publication.** Route matching records to exact and ANY
   subscribers. Re-probe without stale replay, duplicate events or dangling
   registrations. Check publication, cancellation, QU/QM, known-answer
   suppression and address-family behavior. Compare DNS names using ASCII
   case folding independently of locale.
5. **Verification.** Run the C tests with static and shared libraries in
   Debug and Release configurations. Run ASan, UBSan and leak checks in
   CI on pull requests and periodically. Exercise real Qt 5 and Qt 6 wrappers
   and cross-platform builds. Compare exported public symbols and installed
   headers with the baseline. Record any unavailable checks explicitly.
6. **Distribution.** Defer version selection and publishing until a separate
   release decision. Consider a minor version for the behavior changes.
   With explicit approval, verify master and CI, check the release artifacts
   and only then update the JDNS dependency in Iris. Keep the previous immutable
   release available for rollback.

## Implementation and validation record

PR #52 integrates #45 through #51 on `pre-3.2` for review against master.
The integrated tests include the follow-up fixes below.

| Work | Implementation | Regression checks |
| --- | --- | --- |
| 1 | #45, #47, #48 | Wire labels, declared sections, IPv4/IPv6, canonical names, wrong questions, unsent and removed endpoints, legacy mDNS |
| 2 | #48, #50 | Whole RRsets, remaining TTL, alias chains, SOA scope, negative expiry, supplementary data isolation, UDP truncation, fragmented TCP frames, timeout, cancellation and failover |
| 3 | #48, #49 | Both 32-bit tick crossings, long idle, long TTL, bounded cache, refresh, rescue and expiry |
| 4 | #48, #49, #51 | Exact and ANY subscriptions, simultaneous probes, compressed targets, re-probe, cancellations, blocked writes, QU/QM, legacy SRV, IPv4/IPv6 and multi-packet Known Answers |
| 5 | #46, #52 and per-PR CI | Static/shared CTest, Qt transport tests, sanitizers, installed API comparison and Iris integration |
| 6 | Deferred | Version, release and Iris update require separate approval |

On Linux, the combined sources were tested in Debug and Release with static
and shared libraries. Against baseline 58a1c6a, all 92 existing public C
functions remain exported with SONAME `libjdns.so.3`. The installed C headers
add a separate callback table and one function, `jdns_set_tcp_fallback`.
Existing structures and signatures are unchanged. Three test programs built
against the old SDK also passed with the new shared library. Some internal
symbols visible in ELF changed. Only declarations in installed headers are public.
The locally restricted environment allows direct loopback connections but
denies interface enumeration via netlink and LeakSanitizer under ptrace.
Use the GitHub Actions Qt 5/6, Iris and Clang sanitizer jobs for these checks.

### Integrated review

- A direct query for a CNAME target has its own lifetime. Following an
  alias may issue one extra request for that target. Cancellation of the
  parent leaves the direct client active, and vice versa.
- A complete response from another contacted UDP endpoint can win during
  a TCP retry. Cancel that stream and reject late completions. Discard
  blocked datagrams when a request is cancelled or follows an alias.
- Preserve a pending NXDOMAIN across another server's timeout. Count the
  negative TTL from receipt and discard pending denials on server removal.
- Keep Authority and Additional in the Qt wire response. Neither section
  supplies cached answers for subsequent independent lookups.
- Reject nameserver changes on multicast sessions. Stop accepting new
  requests at shutdown and allow clients to release their handles safely.
- Canonicalize escaped publication names and targets before comparison.
  Schedule announcements independently from accepted writes and rebuild
  blocked output from current subscriptions and publications.
- Recheck contested established records. Suppress duplicate publication
  success events on interface resets and discard obsolete queued successes.
- During the one-second deletion grace period, a new subscriber must not
  see a withdrawn TXT or SRV value. Track the subscription boundary so a
  rescue only reaches clients that missed the original record. This also
  prevents stale display names on an Iris link-local reconnect.

The Qt workflow builds a pinned Iris checkout using
`FETCHCONTENT_SOURCE_DIR_IRIS_JDNS` to select the JDNS source under review.
It runs `net_remotedns`, `linklocal_stream` and `linklocal_service` without
changing the dependency lock in Iris.

Package the new QJDns wrapper together with its C library. Previous client
binaries can use the new library, but the new wrapper requires the added
symbol. Select a new version before distributing either component so that
the CMake and pkg-config minimum versions distinguish it from 3.1.4.

### Observable changes and scope

- An mDNS goodbye schedules removal one second later. A matching positive
  announcement during that interval rescues the record. Consumers that
  assumed immediate removal should allow for this delay.
- A 60-second unicast record read after 30 seconds reports 30 seconds.
  NXDOMAIN without a usable SOA does not seed the cache.
- QJDns automatically retries a matching truncated unicast UDP reply over
  TCP at the same address and port. A C datagram client can register
  `jdns_tcp_callbacks_t` with `jdns_set_tcp_fallback` after initialization
  and before starting queries. The transport handles stream framing and
  reports an unframed reply via `jdns_async_complete` or a failure via
  `jdns_async_fail`. Each session allows 32 concurrent attempts with a
  five-second deadline per attempt. Without callbacks or after failure,
  the resolver can try another configured server. Native asynchronous
  transports continue to handle their own stream retries.
- The public clock still returns an int. Active timers require a sample
  at least once per full 32-bit millisecond period.
- Simultaneous probes compare sorted tentative records for the same owner,
  using expanded RDATA. The losing responder waits one second before
  retrying. Equal sets can coexist.
- A truncated mDNS query defers the multicast reply for 400–500 ms after
  the last TC fragment. Track matching local publications for up to 64
  pending lists per session and four per source. A questionless continuation
  applies to the most recent open list from that source. Independent senders
  sharing an IP address can therefore be ambiguous.

## Local verification

Use an out-of-tree build. Repeat with the opposite shared-library setting
and with both debug and optimized code. Tests must not rely on live DNS.

```sh
cmake -S . -B build-core -DBUILD_QJDNS=OFF -DBUILD_JDNS_TOOL=OFF \
    -DJDNS_BUILD_TESTS=ON -DBUILD_SHARED_LIBS=OFF -DCMAKE_BUILD_TYPE=Debug
cmake --build build-core --parallel
ctest --test-dir build-core --output-on-failure
```

Protocol references include [RFC 1035](https://www.rfc-editor.org/rfc/rfc1035),
[RFC 2181](https://www.rfc-editor.org/rfc/rfc2181),
[RFC 2308](https://www.rfc-editor.org/rfc/rfc2308),
[RFC 4343](https://www.rfc-editor.org/rfc/rfc4343),
[RFC 5452](https://www.rfc-editor.org/rfc/rfc5452),
[RFC 6762](https://www.rfc-editor.org/rfc/rfc6762),
[RFC 6891](https://www.rfc-editor.org/rfc/rfc6891) and
[RFC 7766](https://www.rfc-editor.org/rfc/rfc7766).
