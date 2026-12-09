# QCA 3 changelog

## 3.5.0 (unreleased)

### Security and reliability

- Use the operating system CSPRNG for the default random provider, with checked
  `Random::tryNextBytes`, `tryNextByte`, `tryRandomArray`, `tryRandomChar` and
  `tryRandomInt` APIs. Entropy failures return an error rather than a weak
  fallback. Legacy array APIs return empty output on failure; legacy scalar
  APIs return zero, which is ambiguous and must not be used for new
  security-sensitive code.
- Handle unavailable provider contexts and native operation failures across
  hashes, MACs, ciphers, KDFs, key generation, certificates, TLS/DTLS, SASL
  and secure messages. Preserve existing failure indicators and asynchronous
  completion contracts.
- Check OpenSSL digest, MAC and KDF results, including PBKDF1 and HKDF.
- Generate modern certificate and CSR signatures, check signing results,
  verify CSRs before issuance, and generate positive random serial numbers.
  SHA-1 subject key identifiers retain their standard meaning.
- Correct IPv4, IPv6 and XMPP certificate alternative-name processing.
- Clarify AEAD tag and nonce validation, sticky failure and streaming
  authentication semantics. Streaming GCM output may be provisional until
  final authentication; callers must not consume it as authenticated data.
- Fix SoftStore initialization and lifetime defects and log-device removal
  during callback dispatch.

### Providers and performance

- Extend Android native cryptography with additional hashing, MAC, KDF and
  cipher support; probe actual platform capabilities.
- Reuse Botan RNG and hash state, support MAC state cloning without retaining
  message history, reduce setup/final allocations, and avoid intermediate
  algorithm-name strings.
- Prefer Botan 3 for the optional Botan plugin. Botan 2 is end-of-life and
  deprecated; it remains a transition fallback. C++20 is required only for
  the Botan 3 plugin, not the QCA core.
- Improve OpenSSL, LibreSSL and opt-in BoringSSL compatibility, including
  TLS/DTLS negotiation and certificate handling.

### Build and deployment

- Extend Linux sanitizer, BSD, Haiku, Android and native Windows coverage,
  with dedicated LibreSSL, BoringSSL and Botan 3 checks.
- Improve Debian packaging, dependency-lock handling, and CMake consumers
  upgrading to another library with the same SONAME.
- Add a reproducible same-runner ABI and performance comparison against
  QCA 3.4.1.

### Compatibility

The QCA ABI major remains 3. Applications should continue to probe provider
capabilities and use the checked failure interfaces. General X.509
`otherName` support and removal of legacy Botan 2 compatibility are deferred
to future releases.
