# Repository agent workflow

These rules apply to automated/AI-assisted changes in this repository.

- Treat `master` as release-quality. Do not merge into `master` without an explicit instruction to merge.
- Branches under `ai/**` are development branches. It is fine to use multiple small, reviewable commits while iterating.
- On `ai/**`, intermediate commits may skip targeted development CI when CI evidence is not useful yet, but do not use GitHub's standard `[skip ci]` / `[ci skip]` markers. Those strings can survive into a squash commit and suppress the required CI run on `master`. Use only repository-specific skip conditions/markers that cannot disable GitHub Actions globally.
- On ordinary (non-`ai/**`) branches, prefer preparing the complete logical change first and committing it once, unless there is a specific reason to split the history.
- Do not make a series of temporary commits on an ordinary branch merely to squash them afterwards.
- When squash-merging a development PR, write an explicit final squash commit title and body that summarize the PR as one coherent change. Prefer the PR title and a concise PR-style summary of the resulting behavior, tests, and important compatibility notes. Do not let GitHub concatenate the intermediate commit messages into the squash commit body.
- Before merging, ensure the final squash commit message does not accidentally contain CI control tokens such as `[skip ci]` or `[ci skip]`.
- For XMPP protocol work, check the current XEP/RFC text before encoding protocol assumptions. Keep parsing/signaling policy separated from UI/application policy.
- Prefer extending the existing architecture over creating a parallel signaling/media stack.
- Preserve build compatibility with the supported Qt baseline: Qt 5 and Qt 6.4. Guard APIs introduced in newer Qt releases with `QT_VERSION` checks and keep the older code path buildable.
- For CI/debug workflows that repeatedly rebuild the same C/C++ targets while iterating, use the reusable `hendrikmuhs/ccache-action` instead of hand-rolled `actions/cache` restore/save steps, and key the cache so it is reusable across nearby commits.

## Test selection

- Ordinary PR/master CI must run the standard local protocol regressions and generic Prosody stanza cases. Reuse the normal Iris build for both local and live Prosody tests; do not add separate library builds for these suites. Keep independent manual entry points.
- Select extra Jingle, JinglePub and OMEMO suites by affected source/test paths, not branch names. Update and test `admin/select-ci-tests.py` when adding or moving subsystem dependencies or specialized tests.
- Expensive Jingle sanitizer/Arch variants and FT memory profiling are opt-in, except changes to their own tests/build inputs. Manual dispatch runs the entire selected workflow. Release promotion explicitly runs its required comprehensive suites on the exact master SHA.

## Releases

- After explicit release authorization, verify the reviewed current master SHA and its CI/dependencies, then create `release/v1.X.Y` at that exact SHA. Use the branch creation API instead of asking the maintainer to create a tag manually.
- `.github/workflows/promote-release-branch.yml` starts on branch creation, explicitly reruns release-critical suites, checks all required results, and creates the tag only after validation. It then dispatches `release.yml`, which packages the immutable tagged source and verifies all required artifacts before publishing.
- The tag is needed for the existing packaging/version pipeline, so it precedes the final SDK matrix, not the CI gate. If packaging fails, fix the packaging workflow and dispatch the existing tag from master (or rerun the release workflow). Never move a published tag or retarget a release branch. Manual dispatch and tag-push release entry points remain available.
- Check the actual GitHub release, source SHA and complete asset set before reporting success.
