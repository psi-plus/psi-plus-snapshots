# Repository agent workflow

## Releases

- On explicit release authorization, prepare the version in CMakeLists.txt, review master CI and create `release/vX.Y.Z` at the exact current master SHA. The branch must match the CMake project version.
- The branch create event starts `.github/workflows/publish-release.yml`, which validates the version, builds and tests the existing SDK matrix and creates the release and tag only after all required artifacts exist. The existing master-push release commit trigger (`Release JDNS X.Y.Z`) remains supported; use one entry point, not both.
- Never move an existing tag or retarget a release branch; retry failed runs only after diagnosing them. Confirm all published SDK assets before reporting success. If a release already exists, do not start a new branch release for that version.
