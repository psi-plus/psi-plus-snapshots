# RC: MUC discovery traffic

- [x] Separate caps observation from network discovery, preserving the existing updateCaps API.
- [x] Recognize MUC presence after parsing all children, regardless of XML order.
- [x] Preserve verified cache reuse and remove departed occupant mappings.
- [ ] Verify actual stanza counts against Prosody with unique and repeated caps hashes.
- [ ] Integrate explicit demand and visibility gating in Psi.

## RC: final OMEMO interoperability regression coverage

- [x] Existing live three-resource tests cover PEP publication, encrypted sent Carbons, MAM decryption and Carbon/MAM deduplication for both wire profiles.
- [x] Extend the existing fixture to require a decrypted received Carbon on the second device, with exact forwarding type and plaintext assertions on both recipient resources.
- [ ] Validate both profiles in CI before merging; do not change production protocol behavior unless a defect is reproduced.
- [ ] Review remaining live reconnect/device lifecycle and room-MAM coverage separately; reuse deterministic fixtures where they already cover the relevant failure.
- [x] Add live new-device discovery, reconnect with retained identity/trust and bidirectional ratchet exchange, and PEP retirement with ciphertext recipient assertions.
- [ ] CI validation of the lifecycle scenarios; no production changes.
- [x] Initial lifecycle CI 48435695920: Legacy passed; OMEMO 2 failed after tablet reconnect with a NoRecipients error on the phone. Preserve the failure and add metadata-only routing diagnostics (no ciphertext, bodies or key material) to distinguish a device-specific protocol stanza from application delivery.
- [ ] Diagnose the OMEMO 2 failure before merging.
- [x] Diagnostic run 48436750492 confirms the phone receives its own payload-free ACK to the disconnected tablet via direct delivery, not Carbon forwarding. Preserve strict application-message assertions; suppress only NoRecipients for structurally protocol-only stanzas in Client direct and Carbon dispatch. No change to the decryption API or cryptographic acceptance.
- [x] Add deterministic coverage using an actual generated OMEMO 2 ACK misrouted to its sender and as a sent Carbon; keep existing missing-recipient application-message assertion.
- [ ] Verify the production fix and full lifecycle CI before merge.

## RC: encrypted file-sharing DOM lifetime

- [x] Psi #1238 CI 48444008338 reproduces the OMEMO 2 file transfer crash in the GUI thread during EncryptionJob destruction (QtXml); Legacy transfer, both encrypted history cases and both session-only cases pass.
- [x] Isolate retained SFS URL/opaque source DOM in subtree-only owning documents, following the existing Jingle DOM lifetime policy. Preserve URL request extensions and unknown sources; do not retain whole decrypted message documents or change encryption.
- [x] Extend the existing normal/sanitized DOM lifetime test with a nested encrypted URL and unknown source parsed from a completed EncryptionJob, including ownership isolation, destruction, copying, reparse and serialization.
- [ ] Re-run Psi #1238 with this revision and establish whether the lifetime defect explains the observed SIGSEGV; keep the real HTTPS GUI test strict.
- [x] Psi #1238 CI 48501032086 passes every scenario, including OMEMO 2 HTTPS attachments and clean exit on both peers with the subtree ownership fix; all seven Psi workflows green.
- [x] Iris CI 48500950398 failed only the final new SFS roundtrip assertion, in normal and sanitizer jobs, not an ASan/UBSan report. Reparse the serialized wire XML with namespace processing before FileSharing construction because File::toMetadataXml creates inherited-namespace text tags; preserve MIME, validity, name and size assertions.
- [ ] Confirm corrected normal/sanitizer regression and merge only after approval; then update Psi to the final merged gitlink.

## Release-triggered PPA publication

- [x] Dispatch source publication only after successful release packaging/publication, with the exact version and source commit.
- [ ] Configure the restricted dispatch credential and target repository.
- [ ] Verify the central publisher before enabling release dispatch.
- [ ] Verify the first release-triggered upload and binary publication.

## Post-release installation documentation and protocol inventory

- [x] Replace obsolete qmake/Qt 4 instructions with PPA, native SDK and CMake installation/consumption guidance; verify package and target names against Debian and CMake metadata.
- [x] Inventory implemented XEPs from compiled protocol sources, public APIs, existing protocol documentation and registered regression tests; record library/application boundaries and optional features in XEP-0453 DOAP.
- [x] Check sorted unique XEP identifiers, status count, balanced XML elements and README cross-reference.
- [ ] Verify published PPA series and architectures on Launchpad and smoke-test installation of the current binary packages (Launchpad access blocked during documentation review).
- [x] Review XEP reference revisions and validate RDF/XML independently; omit unverified historical introduction versions (`xmpp:since`).

### Detailed XEP revision audit

- [x] Define completeness at the Iris library boundary rather than the client UI boundary.
- [x] Pass 1: 16 XEPs with verified document revisions, code evidence and explicit limitations in `docs/xep-audit.md`; add XEP-0431 to DOAP.
- [x] Pass 2: 19 additional revision audits; correct Entity Time mapping, add XEP-0068, record concrete form/disco/SM gaps.
- [x] Pass 3: 19 additional revision audits; add XEP-0223, document PubSub/MAM/administration/legacy bookmarks and forwarding gaps.
- [x] Pass 4: 8 additional revision audits; distinguish legacy OMEMO, modern OMEMO and experimental JET mapping; add XEP-0414; document EME, prekey and opt-out gaps.
- [x] Pass 5: 19 additional revision audits; Jingle, RTP, ICE, SCTP, SXE and bytestreams; record extdisco and active recovery gaps.
- [x] Pass 6: audit all 18 remaining preliminary entries and add XEP-0070, 0082, 0100 and 0264; record CAPTCHA, BoB and other missing protocol details.
- [x] Every current DOAP XEP has a reference revision, status and implementation note; cross-check IDs against the audit document.
- [x] Pass 7: cross-check inventory omissions; add XEP-0025 and 0086; record notable unsupported XEPs without speculative planned/wontfix statuses.
- [x] Recheck all 105 reference revisions against XSF and compare exact DOAP/audit ID-version-status tuples.
- [x] Validate exact Git blob `907946949c56e80bd29240d6dff176f3e61540b8` with ElementTree and RDFLib 7.5.0: 644 triples, 105 unique XEP entries, valid statuses, versions and English notes.
- [ ] Address identified implementation gaps in separate tested changes; prioritize ordinary retraction reason/tombstones and wire validation.

## Stable 1.6: generic live stanza regressions

- [x] Share the existing live Prosody endpoint with an independent generic stanza test executable and run both in the same CI build/server.
- [x] Add message extension and localized body round-trip; add a real disco#info/caps round-trip. Leave disco identity language handling unchanged at maintainer request.
- [x] Confirm live Prosody CI and Qt baseline builds before merge (#226).
- [ ] Add focused cases to this suite for subsequent namespace/interoperability fixes without creating new server jobs.

## Stable 1.6: baseline and targeted CI

- [x] Run small message, MAM, MUC, core, caps and extdisco regressions in the main Linux build and generic stanza tests in the same Qt6 Release build.
- [x] Select additional Jingle/JinglePub/OMEMO suites by changed files; preserve independent manual runs. Restrict costly sanitizer/Arch/memory jobs to explicit dispatch and their test/build changes.
- [x] Keep release promotion comprehensive, including both live OMEMO wire profiles, JinglePub, and fresh baseline builds without duplicate Prosody library builds.
- [ ] Confirm the full CI run for this revision and the selector's offline regression tests.

- [x] Build all selected Prosody clients against the existing Qt6 library; use a fresh isolated server per OMEMO profile, sharing the runner with standalone manual workflows.

## RC: HTML serialization stability

- [x] Handle absent HTML and XML elements without serialization work.
- [x] Cover plain message and nonempty HTML serialization in the message styling test.
- [ ] Verify corrected regression on Qt 5 and Qt 6 CI, including Windows.

## Stable 1.6: ExtDisco compatibility fixes

- [x] Preserve explicit timezone offsets and interpret zone-less legacy expiry timestamps as UTC.
- [x] Accept missing port in credential responses, request credentials for cache misses, acknowledge trusted server pushes and avoid replaying previous push entries; accept standard remove and legacy delete.
- [x] Extend the existing small ExtDisco regression test with non-UTC TTL, push and cache-miss checks.
- [ ] Confirm Qt5/Qt6 CI and real server STUN/TURN discovery; keep discovery cache policy and live ICE transport behavior unchanged.

## Stable 1.6: remaining protocol correctness fixes

- [x] Stream Management: validate modulo acknowledgement counts before changing the queue, handle rejected enable and failed resume, notify acknowledged counts on resume, and exercise the queue/state machine.
- [x] BoB: validate CID/payload, preserve historical SHA-1 spelling compatibility, reject invalid IQ results and cache entries; test valid/invalid cases.
- [x] Disco/Caps: scope cached explicit node responses, reject duplicated identities/features and conflicting FORM_TYPE at XData ingestion, share normalization between XML parsing and setFields, emit standard xml:lang; test official vectors and live node queries.
- [x] SCTP: correct explicit channel namespace and boolean serialization; cover all negotiated/ordered combinations in the existing lifecycle test; no new reliability modes.
- [x] EME: recognize OMEMO 1/2 markers and nonempty extension names; no cryptographic changes.
- [x] Live Prosody comparison at baseline `6cd9060` vs fixed `5602080`: two explicit TCP resumes deliver exactly once; baseline delays resumed ACK notification, fixed branch reports immediately. Both timed out on quiet reconnect: the SM timer was connected only in the server constructor. Connect it in the client constructor and stop it on reset.
- [ ] Verify live SM over real loopback TCP with Prosody: initial ACK, lost ACK vs unhandled replay, repeated explicit reconnects, quiet timeout reconnect, destroyed server session and immediate ACK notifications; compare the same fixture with the pre-PR master revision.
- [ ] Verify all standard and selected CI jobs, including live Prosody, Qt5/Qt6 and SCTP.
- [ ] Review remaining audit limitations and issue status separately; no broad feature or architecture expansion before stable.
