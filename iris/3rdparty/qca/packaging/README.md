# Distribution packaging

The Ubuntu PPA remains the published distribution channel. The RPM spec and
distribution CI are preparation for independent Debian and Fedora packages,
not a claim that either archive has accepted QCA3.

- Build against the distribution Qt 6, OpenSSL and Cyrus SASL.
- Keep QCA2 and QCA3 co-installable; do not replace or obsolete QCA2.
- Fedora: use the release-tag archive as Source0; validate the SRPM with mock,
  check rpmlint. CI installs the distribution QCA2 development and OpenSSL
  provider packages alongside QCA3; the corresponding Sid job checks the
  Debian packages. Fedora checks QCA2 pkg-config metadata; Debian compiles
  and runs a separate QCA2 consumer using its installed headers and library.
- Debian: validate a quilt source package with sbuild, lintian and autopkgtest.
  The Sid container builds an extracted non-native release source package;
  this is not yet an sbuild result. The native SDK job remains independent.
- Review the complete source licensing and copyright inventory before
  submitting. The initial RPM license expression is provisional.
- The private Botan arithmetic snapshot uses internal interfaces not exposed
  by the public Botan library and has an isolated namespace. Review its
  provenance and bundling with the distribution maintainers. The portable
  Argon2 reference code is another vendored component; the OpenSSL provider
  uses native Argon2 on OpenSSL versions with the required API. Verify the
  actual linked sources and declare any applicable bundled components.
  Fedora's `bundled(botan)` version is tracked from `dependencies.lock.json`.
- The rpmlint OpenSSL crypto-policy warning needs review: `applyConstraints()`
  in `plugins/qca-ossl/basetlscontext.cpp` constructs a subset of the cipher
  list already enabled on the SSL_CTX, rather than installing a hardcoded
  default. Verify negotiated protocol limits and cipher behavior against
  Fedora policy before claiming compliance.
- Non-native Debian and PPA packages install libraries, providers and
  architecture-dependent metadata under the host multiarch directory. Native
  release SDK packages keep the historical `/usr/lib` layout. Do not declare
  `Multi-Arch: same` until cross-architecture file identity is verified.
- The shlibs dependency floor conservatively tracks the upstream version;
  a reviewed public ABI symbols baseline is still desirable. Provider modules
  require the exactly matching runtime package.
- Review DEP-5 copyright completeness and the watch file before uploading.

For a release source package, use the existing `debian/prepare-source`
script with an immutable release tag, distribution and Debian revision.
For an installed-package check, run `sh debian/tests/installed-consumer`.

## Clean archive validation

The **Archive validation** workflow builds a Debian quilt source package using
`sbuild --chroot-mode=unshare` (unstable) and rebuilds a release-tag SRPM
using `mock -r fedora-rawhide-x86_64`. These jobs are separate from ordinary
binary package and SDK checks. Run manually when preparing a submission;
changes to the workflow itself also trigger a check on same-repository PRs.
They use disposable hosted runners with nested build environment privileges.

Download the validation artifacts for the source package checksums, release tag,
build outputs, lint reports and the Debian source file/license inventories.
The licensecheck report is a review aid, not a substitute for manually
checking copyright, license exceptions and the contents of vendored trees.
The generated source archives and successful clean builds do not themselves
constitute acceptance into the distributions. Autopkgtest and repeat-build
comparison remain separate validation steps.
