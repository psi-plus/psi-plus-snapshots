# Repository agent workflow

## Releases

- On explicit release authorization, set the desired embedded plugin version in `psiplugin/psiplugin.json` using `python3 .github/scripts/prepare-release-version.py --tag vX.Y.Z` in a reviewed PR. Verify current master CI and locked dependencies, then create `release/vX.Y.Z` at that exact master SHA.
- `.github/workflows/prepare-release.yml` handles branch creation, validates the metadata, creates the immutable tag on the reviewed commit, and explicitly dispatches `release.yml`. Package version detection requires the tag before building; the release is published only after all required packages pass artifact verification.
- Manual preparation (which can commit version metadata on master) and tag-based release workflows remain available. Prefer the branch path for agents. Never move an existing tag or retarget a release branch. Diagnose failures and retry the existing workflow/tag without creating another version.
- Verify the complete published asset set before reporting success.
