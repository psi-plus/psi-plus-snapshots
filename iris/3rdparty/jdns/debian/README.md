Install the dependencies in debian/control, then run debian/build-deb from
the repository root. Binary packages are written to debs/, debug packages
to debs/symbols/. The helper builds committed sources in a temporary directory.
The helper resolves the committed archive, with a local .version for HEAD.
Set JDNS_VERSION=X.Y.Z to build a candidate before tagging.
Tagged builds use the release version. Development builds use the CMake
version with a ~git suffix before release or +git after the matching tag.
Use debian/prepare-source with an exact release tag, distribution codename,
Debian revision and output directory to create an unsigned source package.

JDNS 3 runtime libraries have distinct SONAMEs from JDNS 2. The development
package and command line utility replace the previous versions; Qt5 development
packages built against JDNS 2 are not supported alongside this development SDK.

The PPA workflow calls debian/prepare-source with the published tag.
It generates the changelog and the upstream version for the source build
without altering the orig tarball. The checked-in changelog is historical.
