#! /bin/sh

# Author:  Boris Pek <tehnick-8@yandex.ru>
# License: GPLv2 or later
# Created: 2012-02-13
# Updated: 2026-12-24
# Version: N/A

set -e

SNAPSHOTS_DIR="$(dirname -- "$(realpath -s -- "${0}")")"
MAIN_DIR="$(realpath -s -- "${SNAPSHOTS_DIR}/..")"

PSI_URL=https://github.com/psi-im/psi.git
PLUGINS_URL=https://github.com/psi-im/plugins.git
PSIMEDIA_URL=https://github.com/psi-im/psimedia.git
RESOURCES_URL=https://github.com/psi-im/resources.git
QCA_URL=https://github.com/psi-im/qca.git
JDNS_URL=https://github.com/psi-im/jdns.git
USRSCTP_URL=https://github.com/sctplab/usrsctp.git
SNAPSHOTS_URL=https://github.com/psi-plus/psi-plus-snapshots.git
SNAPSHOTS_RAW_URL=https://raw.githubusercontent.com/psi-plus/psi-plus-snapshots

ShowHelp()
{
    echo "Usage: ${0} [push]"
    echo
    echo "  (no arguments)  update the snapshot, create a commit and a tag"
    echo "  push            push master and tags to origin"
    echo "  -h, --help      show this help"
}

for CMD in git rsync sed find getent jq cmake wget; do
    if ! command -v "${CMD}" > /dev/null 2>&1; then
        echo "Error! Required command not found: ${CMD}"
        exit 1
    fi
done

if ! git -C "${SNAPSHOTS_DIR}" rev-parse --is-inside-work-tree > /dev/null 2>&1; then
    echo "Error! ${SNAPSHOTS_DIR} is not a Git repository"
    exit 1
fi

# Test Internet connection:
if ! getent hosts github.com > /dev/null 2>&1; then
    echo "Error! Cannot resolve github.com"
    exit 1
fi

cd "${SNAPSHOTS_DIR}"

case "${1}" in
    "")
        ;;
    push)
        git push origin master
        git push --tags
        exit 0
        ;;
    -h|--help|help)
        ShowHelp
        exit 0
        ;;
    *)
        echo "Error! Unknown argument: ${1}"
        echo
        ShowHelp
        exit 1
        ;;
esac

DownloadRepo()
{
    echo "Downloading ${MAIN_DIR}/${MOD}"
    cd "${MAIN_DIR}"
    git clone --filter=blob:none "${URL}"
    echo
}

UpdateRepo()
{
    echo "Updating ${MAIN_DIR}/${MOD}"
    cd "${MAIN_DIR}/${MOD}"
    git checkout -f -q master
    git fetch --prune origin
    git reset --hard "origin/master"
    echo
}

UpdateSubmodules()
{
    cd "${MAIN_DIR}/${MOD}"
    git submodule update --init --recursive --filter=blob:none
    echo
}

UpdateOrDownloadRepo()
{
    if [ -d "${MAIN_DIR}/${MOD}" ]; then
        UpdateRepo
    else
        DownloadRepo
    fi
}

UpdateRepoAtCommit()
{
    UpdateOrDownloadRepo
    if ! git -C "${MAIN_DIR}/${MOD}" cat-file -e "${1}^{commit}" 2>/dev/null; then
        echo "Error! Commit ${1} not found in ${MAIN_DIR}/${MOD}"
        exit 1
    fi
    git -C "${MAIN_DIR}/${MOD}" checkout --detach "${1}"
}

CopyGitHubDir()
{
    # CopyGitHubDir SOURCE_DIR DEST_DIR
    # CI scripts and workflows are required by the tests of the assembled
    # tree. Psi+ specific files in .github are kept.
    if [ -d "${1}/.github" ]; then
        mkdir -p "${2}/.github"
        rsync -a --del "${1}/.github/" "${2}/.github/" \
            --exclude="/nix.yml" \
            --exclude="/psi-plus-config.nix"
    fi
}

MOD=$(basename "${SNAPSHOTS_DIR}")
if ! URL="$(git remote get-url origin 2> /dev/null)"; then
    echo "Error! Remote 'origin' not found in ${SNAPSHOTS_DIR}"
    exit 1
fi
if [ "${URL}" = "${SNAPSHOTS_URL}" ]; then
    UpdateRepo
else
    echo "Error! Unknown URL = ${URL}"
    exit 1
fi

MOD=psi
URL="${PSI_URL}"
UpdateOrDownloadRepo
UpdateSubmodules

MOD=plugins
URL="${PLUGINS_URL}"
UpdateOrDownloadRepo

MOD=psimedia
URL="${PSIMEDIA_URL}"
UpdateOrDownloadRepo

MOD=resources
URL="${RESOURCES_URL}"
UpdateOrDownloadRepo

IRIS_LOCK_FILE="${MAIN_DIR}/psi/iris/dependencies.lock.json"
IRIS_SCTP_FILE="${MAIN_DIR}/psi/iris/cmake/modules/IrisSCTP.cmake"
QCA_COMMIT=$(jq -er '.qca.commit' "${IRIS_LOCK_FILE}" 2> /dev/null || true)
QCA_TAG=$(jq -er '.qca.tag' "${IRIS_LOCK_FILE}" 2> /dev/null || true)
JDNS_COMMIT=$(jq -er '.jdns.commit' "${IRIS_LOCK_FILE}" 2> /dev/null || true)
USRSCTP_COMMIT=$(sed -n 's/^set(IRIS_USRSCTP_GIT_TAG[[:space:]]*\([0-9a-f]\{40\}\))$/\1/p' "${IRIS_SCTP_FILE}" | head -n1)
if [ -z "${QCA_COMMIT}" ]; then
    echo "Error! QCA commit not found in ${IRIS_LOCK_FILE}"
    exit 1
fi
if [ -z "${JDNS_COMMIT}" ]; then
    echo "Error! JDNS commit not found in ${IRIS_LOCK_FILE}"
    exit 1
fi
if [ -z "${USRSCTP_COMMIT}" ]; then
    echo "Error! UsrSCTP commit not found in ${IRIS_SCTP_FILE}"
    exit 1
fi

# Plugins pin their own QCA revision. A mismatch with the Iris lock means
# that plugins and Iris may require different QCA revisions.
PLUGINS_LOCK_FILE="${MAIN_DIR}/plugins/dependencies.lock.json"
if [ -f "${PLUGINS_LOCK_FILE}" ]; then
    PLUGINS_QCA_TAG=$(jq -er '.qca.tag' "${PLUGINS_LOCK_FILE}" 2> /dev/null || true)
    PLUGINS_QCA_COMMIT=$(jq -er '.qca.commit' "${PLUGINS_LOCK_FILE}" 2> /dev/null || true)
    if [ "${PLUGINS_QCA_TAG}" != "${QCA_TAG}" ] || \
       [ "${PLUGINS_QCA_COMMIT}" != "${QCA_COMMIT}" ]; then
        echo "Warning! Plugins and Iris require different QCA revisions:"
        echo "         plugins: ${PLUGINS_QCA_TAG} (${PLUGINS_QCA_COMMIT})"
        echo "         iris:    ${QCA_TAG} (${QCA_COMMIT})"
        echo
    fi
fi

MOD=qca
URL="${QCA_URL}"
UpdateRepoAtCommit "${QCA_COMMIT}"

MOD=jdns
URL="${JDNS_URL}"
UpdateRepoAtCommit "${JDNS_COMMIT}"

MOD=usrsctp
URL="${USRSCTP_URL}"
UpdateRepoAtCommit "${USRSCTP_COMMIT}"

cd "${SNAPSHOTS_DIR}"
echo "Checking for updates..."

PSI_OLD_HASH=$(cd "${SNAPSHOTS_DIR}" && git show -s --pretty='format:%B' | sed -ne 's/^\* psi: \(.*\)$/\1/p')
PLUGINS_OLD_HASH=$(cd "${SNAPSHOTS_DIR}" && git show -s --pretty='format:%B' | sed -ne 's/^\* plugins: \(.*\)$/\1/p')
PSIMEDIA_OLD_HASH=$(cd "${SNAPSHOTS_DIR}" && git show -s --pretty='format:%B' | sed -ne 's/^\* psimedia: \(.*\)$/\1/p')
RESOURCES_OLD_HASH=$(cd "${SNAPSHOTS_DIR}" && git show -s --pretty='format:%B' | sed -ne 's/^\* resources: \(.*\)$/\1/p')
QCA_OLD_HASH=$(cd "${SNAPSHOTS_DIR}" && git show -s --pretty='format:%B' | sed -ne 's/^\* qca: \(.*\)$/\1/p')
JDNS_OLD_HASH=$(cd "${SNAPSHOTS_DIR}" && git show -s --pretty='format:%B' | sed -ne 's/^\* jdns: \(.*\)$/\1/p')
USRSCTP_OLD_HASH=$(cd "${SNAPSHOTS_DIR}" && git show -s --pretty='format:%B' | sed -ne 's/^\* usrsctp: \(.*\)$/\1/p')

PSI_NEW_HASH=$(cd "${MAIN_DIR}/psi" && git show -s --pretty='format:%h')
PLUGINS_NEW_HASH=$(cd "${MAIN_DIR}/plugins" && git show -s --pretty='format:%h')
PSIMEDIA_NEW_HASH=$(cd "${MAIN_DIR}/psimedia" && git show -s --pretty='format:%h')
RESOURCES_NEW_HASH=$(cd "${MAIN_DIR}/resources" && git show -s --pretty='format:%h')
QCA_NEW_HASH=$(cd "${MAIN_DIR}/qca" && git show -s --pretty='format:%h')
JDNS_NEW_HASH=$(cd "${MAIN_DIR}/jdns" && git show -s --pretty='format:%h')
USRSCTP_NEW_HASH=$(cd "${MAIN_DIR}/usrsctp" && git show -s --pretty='format:%h')

if [ "${PSI_OLD_HASH}"       = "${PSI_NEW_HASH}" ] && \
   [ "${PLUGINS_OLD_HASH}"   = "${PLUGINS_NEW_HASH}" ] && \
   [ "${PSIMEDIA_OLD_HASH}"  = "${PSIMEDIA_NEW_HASH}" ] && \
   [ "${RESOURCES_OLD_HASH}" = "${RESOURCES_NEW_HASH}" ] && \
   [ "${QCA_OLD_HASH}"       = "${QCA_NEW_HASH}" ] && \
   [ "${JDNS_OLD_HASH}"      = "${JDNS_NEW_HASH}" ] && \
   [ "${USRSCTP_OLD_HASH}"   = "${USRSCTP_NEW_HASH}" ] && \
   [ -f "${SNAPSHOTS_DIR}/iris/3rdparty/qca/CMakeLists.txt" ] && \
   [ -f "${SNAPSHOTS_DIR}/iris/3rdparty/qca/.version" ] && \
   [ -f "${SNAPSHOTS_DIR}/iris/3rdparty/jdns/CMakeLists.txt" ] && \
   [ -f "${SNAPSHOTS_DIR}/iris/3rdparty/usrsctp/CMakeLists.txt" ] && \
   [ -f "${SNAPSHOTS_DIR}/.version" ] && \
   [ -f "${SNAPSHOTS_DIR}/iris/.version" ] && \
   [ -f "${SNAPSHOTS_DIR}/SOURCE-MANIFEST.json" ]; then
    echo "Updating is not required!"
    git checkout HEAD . 2> /dev/null
    echo
    exit 0
fi

echo "Updating is required!"
echo

cd "${SNAPSHOTS_DIR}"
echo "Starting Psi+ update..."

find . -type f | \
    grep -v "^\./\.git" | \
    grep -v "^\./generate-single-repo.sh$" | \
    grep -v "^\./README$" | \
    while read var; do rm "$var"; done
find . -depth -type d -empty -exec rmdir {} \;
echo "* Directory is cleaned."

# Some paranoid checks
for FILE in generate-single-repo.sh README .gitignore; do
    if [ ! -e "${SNAPSHOTS_DIR}/${FILE}" ]; then
        wget -c "${SNAPSHOTS_RAW_URL}/master/${FILE}"
    fi
done
chmod uog+x generate-single-repo.sh

cp -f "${SNAPSHOTS_DIR}/README" "${MAIN_DIR}/README"
cp -f "${SNAPSHOTS_DIR}/.gitignore" "${MAIN_DIR}/.gitignore"
rsync -a --del "${MAIN_DIR}/psi/" "${SNAPSHOTS_DIR}/" \
    --exclude=".git*" \
    --exclude="/builddir*" \
    --exclude="/generate-single-repo.sh" \
    --exclude="/README.md" \
    --exclude="/README"
mv "${MAIN_DIR}/README" "${SNAPSHOTS_DIR}/README"
mv "${MAIN_DIR}/.gitignore" "${SNAPSHOTS_DIR}/.gitignore"
echo "* Files from Psi project are copied."

mkdir -p "${SNAPSHOTS_DIR}/iris/3rdparty/qca"
rsync -a --del "${MAIN_DIR}/qca/" "${SNAPSHOTS_DIR}/iris/3rdparty/qca/" \
    --exclude=".git*" \
    --exclude="/build*" \
    --exclude="/compile_commands.json"
if [ -n "${QCA_TAG}" ]; then
    printf '%s\n' "${QCA_TAG}" > "${SNAPSHOTS_DIR}/iris/3rdparty/qca/.version"
fi
echo "* QCA sources are copied to iris/3rdparty/qca."

mkdir -p "${SNAPSHOTS_DIR}/iris/3rdparty/jdns"
rsync -a --del "${MAIN_DIR}/jdns/" "${SNAPSHOTS_DIR}/iris/3rdparty/jdns/" \
    --exclude=".git*" \
    --exclude="/build*" \
    --exclude="/compile_commands.json"
echo "* JDNS sources are copied to iris/3rdparty/jdns."

mkdir -p "${SNAPSHOTS_DIR}/iris/3rdparty/usrsctp"
rsync -a --del "${MAIN_DIR}/usrsctp/" "${SNAPSHOTS_DIR}/iris/3rdparty/usrsctp/" \
    --exclude=".git*" \
    --exclude="/build*" \
    --exclude="/compile_commands.json"
echo "* UsrSCTP sources are copied to iris/3rdparty/usrsctp."

# The snapshot has no Git metadata and .gitattributes is not shipped, so the
# tracked templates are never expanded here. Versions come from .version files.
for FILE in .archive-version iris/.archive-version iris/3rdparty/qca/.archive-version; do
    rm -f "${SNAPSHOTS_DIR}/${FILE}"
done
echo "* Unexpanded .archive-version templates are removed."

IRIS_TAG=$(git -C "${MAIN_DIR}/psi/iris" describe --tags --abbrev=0 --match "v[0-9]*" 2> /dev/null || true)
case "${IRIS_TAG}" in
    v[0-9]*.[0-9]*)
        ;;
    *)
        echo "Error! Iris release tag not found in ${MAIN_DIR}/psi/iris"
        exit 1
        ;;
esac
printf '%s\n' "${IRIS_TAG}" > "${SNAPSHOTS_DIR}/iris/.version"
echo "* Iris version file is created: ${IRIS_TAG}"

FROM_STR="option(PSI_PLUS .*\$"
TO_STR="option(PSI_PLUS \"Build Psi+ client instead of Psi\" ON)"
sed -i "s|${FROM_STR}|${TO_STR}|g" CMakeLists.txt
echo "* Psi+ specific options are enabled."

if [ ! -f "${SNAPSHOTS_DIR}/mac/application-plus.icns" ]; then
    echo "Error! ${SNAPSHOTS_DIR}/mac/application-plus.icns not found"
    exit 1
fi
cp -a "${SNAPSHOTS_DIR}/mac/application-plus.icns" \
      "${SNAPSHOTS_DIR}/mac/application.icns"
echo "* Psi+ specific icons are set."

rsync -a "${MAIN_DIR}/plugins" "${SNAPSHOTS_DIR}/" \
    --exclude=".git*" \
    --exclude="/builddir*"
rsync -a --del "${MAIN_DIR}/psimedia/" "${SNAPSHOTS_DIR}/plugins/generic/psimedia/" \
    --exclude=".git*" \
    --exclude="/builddir*"
echo "* All plugins from Psi project are copied."

CopyGitHubDir "${MAIN_DIR}/psi" "${SNAPSHOTS_DIR}"
CopyGitHubDir "${MAIN_DIR}/psi/iris" "${SNAPSHOTS_DIR}/iris"
CopyGitHubDir "${MAIN_DIR}/psimedia" "${SNAPSHOTS_DIR}/plugins/generic/psimedia"
echo "* CI scripts and workflows are copied."

rsync -a "${MAIN_DIR}/resources/sound/" "${SNAPSHOTS_DIR}/sound/"
echo "* Extra sound files from Psi project are copied."

rsync -a "${MAIN_DIR}/resources/skins" "${SNAPSHOTS_DIR}/"
echo "* Extra skins from Psi project are copied."

# rm -rf *.exe
# rm -rf */*.exe
# rm -rf src/libpsi/tools/idle/win32/
find . -type f -name "*.orig" -delete
echo "* Trash is removed."

echo

# The Psi+ version is generated by the same CMake module that Psi uses, so
# tag selection and commit counting stay in sync with the upstream project.
PSI_VERSION_MODULE="${MAIN_DIR}/psi/cmake/modules/get-version.cmake"
if [ ! -f "${PSI_VERSION_MODULE}" ]; then
    echo "Error! ${PSI_VERSION_MODULE} not found"
    exit 1
fi
cmake -DPROJECT_SOURCE_DIR="${MAIN_DIR}/psi" \
      -DPSI_SNAPSHOT_VERSION_OUTPUT="${SNAPSHOTS_DIR}/.version" \
      -P "${PSI_VERSION_MODULE}"
if [ ! -s "${SNAPSHOTS_DIR}/.version" ]; then
    echo "Error! Version file is not generated"
    exit 1
fi
NEW_VER=$(sed -n '1s/[[:space:]].*$//p' "${SNAPSHOTS_DIR}/.version")
if [ -z "${NEW_VER}" ]; then
    echo "Error! Cannot determine the snapshot version"
    exit 1
fi
echo "* Version file is created:"
cat "${SNAPSHOTS_DIR}/.version"

MANIFEST_KEYS=".
3rdparty/http-parser
3rdparty/qhttp
3rdparty/qite
3rdparty/qsourcehighlite
iris
iris/3rdparty/jdns
iris/3rdparty/qca
iris/3rdparty/usrsctp
plugins
plugins/generic/psimedia
resources"

ManifestRepo()
{
    case "${1}" in
        ".")                         echo "${MAIN_DIR}/psi" ;;
        "iris")                      echo "${MAIN_DIR}/psi/iris" ;;
        "3rdparty/"*)                echo "${MAIN_DIR}/psi/${1}" ;;
        "iris/3rdparty/qca")         echo "${MAIN_DIR}/qca" ;;
        "iris/3rdparty/jdns")        echo "${MAIN_DIR}/jdns" ;;
        "iris/3rdparty/usrsctp")     echo "${MAIN_DIR}/usrsctp" ;;
        "plugins")                   echo "${MAIN_DIR}/plugins" ;;
        "plugins/generic/psimedia")  echo "${MAIN_DIR}/psimedia" ;;
        "resources")                 echo "${MAIN_DIR}/resources" ;;
        *)                           return 1 ;;
    esac
}

MANIFEST_BODY=""
while read -r KEY; do
    if [ -n "${KEY}" ]; then
        REPO="$(ManifestRepo "${KEY}")" || {
            echo "Error! Unknown manifest entry: ${KEY}"
            exit 1
        }
        REV="$(git -C "${REPO}" rev-parse HEAD)" || {
            echo "Error! Cannot get revision of ${REPO}"
            exit 1
        }
        MANIFEST_BODY="${MANIFEST_BODY}    \"${KEY}\": \"${REV}\",
"
    fi
done <<EOF
${MANIFEST_KEYS}
EOF

{
    printf '{\n'
    printf '  "version": "%s",\n' "${NEW_VER}"
    printf '  "revisions": {\n'
    printf '%s' "${MANIFEST_BODY}" | sed '$ s/,$//'
    printf '  }\n'
    printf '}\n'
} > "${SNAPSHOTS_DIR}/SOURCE-MANIFEST.json"
echo "* SOURCE-MANIFEST.json is created."

# Update repo and run an analysis
git add -A .

TEST_ALL=$(LC_ALL=C git status | grep ":   " |
             grep -v " generate-single-repo.sh" | \
             grep -v " README" | \
             grep -v " \.version$" | \
             grep -v " iris/\.version$" | \
             grep -v " SOURCE-MANIFEST\.json$" | \
             wc -l)

if [ "${TEST_ALL}" = "0" ]; then
    echo "Updating is not required!"
    git reset -q
    git checkout -f HEAD .
    git clean -fdq
    echo
    exit 0
fi

OLD_VER=$(cd "${SNAPSHOTS_DIR}" && git tag -l | sort -V | tail -n1)

echo "OLD_VER = ${OLD_VER}"
echo "NEW_VER = ${NEW_VER}"
echo

COMMENT="Current version of Psi+ is ${NEW_VER}

It is based on:
* psi: ${PSI_NEW_HASH}
* plugins: ${PLUGINS_NEW_HASH}
* psimedia: ${PSIMEDIA_NEW_HASH}
* resources: ${RESOURCES_NEW_HASH}
* qca: ${QCA_NEW_HASH}
* jdns: ${JDNS_NEW_HASH}
* usrsctp: ${USRSCTP_NEW_HASH}
"
echo "${COMMENT}"

git commit -m "${COMMENT}" > /dev/null

if [ "${NEW_VER}" != "${OLD_VER}" ]; then
    if git rev-parse -q --verify "refs/tags/${NEW_VER}" > /dev/null 2>&1; then
        echo "Git tag \"${NEW_VER}\" already exists."
    else
        git tag "${NEW_VER}"
        echo "Git tag \"${NEW_VER}\" is created."
    fi
fi

echo

