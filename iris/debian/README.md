Install the build dependencies in debian/control, including QCA3, JDNS 3,
OpenSSL 3 and libpqomemo-dev. The binary packages use the shared C ABI.
Run debian/build-deb from the repository root to build committed sources in a
temporary directory. The existing admin/debbuild.sh command delegates to this
helper; its old --stage mode is no longer supported. Use dpkg-buildpackage
-b -us -uc to build uncommitted working tree changes.

Use debian/prepare-source with an exact release tag, distribution codename,
Debian revision and output directory to prepare an unsigned source upload.
All dependencies are system packages; the build does not fetch source code.
