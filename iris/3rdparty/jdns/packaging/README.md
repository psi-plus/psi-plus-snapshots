# Distribution packaging

Generate the Fedora spec from the same version as the SDK:

```sh
version=$(cmake -P cmake/modules/JDnsVersion.cmake) &&
    sed "s/@JDNS_VERSION@/$version/g" packaging/fedora/jdns.spec.in > jdns.spec
```

For a candidate, pass `-DJDNS_VERSION=X.Y.Z` before `-P`. Both Qt builds
use the generated RPM version. The PPA packaging path is documented in
[debian/README.md](../debian/README.md).

The RPM spec and distribution CI are preparation for Debian and Fedora
packaging, not a claim that JDNS 3 has been accepted into their archives.

- Debian: keep the existing source-package name `libjdns` and introduce
  ABI-major-3 runtime packages. The existing Qt 6 packaging is used for
  the release-tag quilt source package check in Sid. Before archive upload, agree on Qt 5 reverse
  dependencies and whether Qt 5 packages must be kept.
- Fedora: keep the existing source-package name `jdns`, Qt 5 runtime,
  development, tools and documentation subpackages. Add Qt 6 runtime and
  development subpackages. Common Qt headers and the Qt-major dispatcher
  belong to a single shared development subpackage. Both Qt versions
  must use the same installed C core. Coordinate the new SONAME with the
  existing maintainer and rebuild reverse dependencies.
- Validate an immutable release source package with sbuild and a release
  SRPM with mock; the container builds do not replace these checks.
- Audit copyright notices and the complete license inventory. Review
  multiarch, the Debian package transition, symbols/shlibs, lintian and
  rpmlint reports before submitting.
- Verify source archive provenance; the PR RPM build uses a checkout
  snapshot for testing and is not suitable for an archive submission.

Use `debian/prepare-source` with an immutable release tag for Debian source
packages. Run `sh debian/tests/installed-consumer 6` for an installed Qt 6
package and pass 5 for Qt 5.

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
