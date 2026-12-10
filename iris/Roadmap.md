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
