# Linux GStreamer extra runtime SDK

Ubuntu 24.04 ships GStreamer 1.24.2 without webrtcdsp because its system WebRTC Audio Processing is the older 0.3 series. The independent SDK supplies only the missing AEC plugin and its WebRTC Audio Processing 1.3 / Abseil runtime closure. It does not replace system GStreamer or build the rest of the plugin set. SDK v2 also supplies libSRTP 2.8.2 built against the distro's shared OpenSSL 3, avoiding the distro libSRTP's NSS runtime module dependencies in portable packages. System packages can continue to use their distro libSRTP.

## Build and release

- Source pins: `ci/linux/gstreamer-extra.lock.json`. GStreamer commit is the peeled 1.24.2 tag; APM uses the upstream SHA-256 from the 1.3 release announcement. libSRTP is pinned to the peeled v2.8.2 tag commit.
- The Linux GStreamer extra SDK workflow runs for SDK-related PRs. Verify the archive, AEC pipeline, libSRTP upstream tests and staged SRTP driver before merging.
- After merge and explicit release approval, create `release-gstreamer-sdk/v2` at reviewed current master (or dispatch the workflow on master with publish=true). This creates the independent tag `gstreamer-sdk-linux-v2`, never modifies the PsiMedia version or latest-release pointer, and refuses to replace existing assets.
- Bump the SDK tag for any rebuilt or changed runtime; record the updated source pins and build-package versions. No SDK rebuild on normal PsiMedia releases.

## Consumption

Download the exact SDK tag and verify the release SHA256SUMS.txt (pin the archive digest in consumer locks). Extract into a private staging directory. The archive has lib/gstreamer-1.0/libgstwebrtcdsp.so, the required APM/Abseil SONAME files in lib/, licenses, manifest.json, build-packages.txt and internal SHA256SUMS. The plugin and private library RPATHs are relative to that layout. Keep system GStreamer at compatible 1.24.2 ABI. Do not overwrite system libraries or use the system's older APM 0.3 library.

For AppImage deployment, scan the staged plugin and its ELF dependencies alongside the other selected GStreamer plugins, and copy it to the bundled GStreamer plugin directory; include required private libraries and license notices. Preserve the LGPL source archive availability when redistributing the plugin. Verify both elements and an AEC pipeline with the extracted runtime, without relying on the build host's plugin registry.

For SRTP consumers, set `SRTP_ROOT` to the extracted SDK's `srtp/` directory, which contains `include/srtp2/` and `lib/libsrtp2.so*`. Deploy the exact library SONAME used by PsiMedia and verify it resolves inside the image. Do not copy another OpenSSL: link and deploy the same shared libcrypto.so.3 used by QCA and Qt. The corresponding source archive includes the exact libSRTP source. The build checks that libSRTP depends on OpenSSL rather than NSS and that the upstream SRTP validation runs against the staged shared library.

The SDK test demonstrates that AEC initializes and processes a bounded stream, not real acoustic echo attenuation or network-call interoperability.
