"""Validate version and Qt-major selection against an installed QJDns SDK."""
import os
import pathlib
import sys
import subprocess
import tempfile

qt = int(sys.argv[2])
prefix = pathlib.Path(sys.argv[1]).resolve()
assert not (prefix / 'include/jdns/qjdns_datagramtransport.h').exists()
assert (prefix / 'include/jdns/qjdnsmulticast.h').is_file()
assert (prefix / "include/jdns/qjdns_tlstransport.h").is_file()

# The Qt wrapper calls C APIs introduced in the same release.
pc_path = os.pathsep.join([str(prefix / 'lib/pkgconfig'), os.getenv('PKG_CONFIG_PATH', '')])
pc_env = dict(os.environ, PKG_CONFIG_PATH=pc_path)
core_version = subprocess.check_output(['pkg-config', '--modversion', 'jdns'], env=pc_env, text=True).strip()
requires = subprocess.check_output(['pkg-config', '--print-requires', f'qjdns-qt{qt}'],
                                   env=pc_env, text=True).splitlines()
assert f'jdns >= {core_version}' in requires, requires

for version in ('2.0', '3.0', '4.0'):
    with tempfile.TemporaryDirectory() as directory:
        root = pathlib.Path(directory)
        (root / 'CMakeLists.txt').write_text(f'''
cmake_minimum_required(VERSION 3.19)
project(jdns_probe LANGUAGES CXX)
set(QT_DEFAULT_MAJOR_VERSION {qt})
find_package(Qt{qt} REQUIRED COMPONENTS Core Network)
find_package(QJDns {version} CONFIG REQUIRED)
get_target_property(actual QJDns::QJDns INTERFACE_QJDNS_QT_MAJOR_VERSION)
if(NOT actual EQUAL {qt})
message(FATAL_ERROR "wrong Qt")
endif()
add_executable(mdns_api main.cpp)
target_link_libraries(mdns_api PRIVATE QJDns::QJDns)
''')
        (root / 'main.cpp').write_text('''
#include <qjdnsmulticast.h>
#include <qjdnspush.h>
#include <jdns_push.h>
int main() {
    jdns_push_delete(jdns_push_new());
    QJDnsPush push("192.0.2.1", 853, QNetworkProxy(QNetworkProxy::NoProxy), "resolver.example");
    const auto name = QJDnsMulticast::serviceName(QStringLiteral("test.name@host"), "_presence._tcp");
    return QJDnsMulticast::instanceName(name, "_presence._tcp").isEmpty() ? 1 : 0;
}
''')
        result = subprocess.run(['cmake', '-S', str(root), '-B', str(root / 'build'),
                                 f'-DCMAKE_PREFIX_PATH={prefix}'], capture_output=True, text=True)
        assert (result.returncode == 0) == (version == '3.0'), result.stdout + result.stderr
        if result.returncode == 0:
            result = subprocess.run(['cmake', '--build', str(root / 'build'), '--parallel', '2'],
                                    capture_output=True, text=True)
            assert result.returncode == 0, result.stdout + result.stderr
            result = subprocess.run([str(root / 'build/mdns_api')], capture_output=True, text=True)
            assert result.returncode == 0, result.stdout + result.stderr
with tempfile.TemporaryDirectory() as directory:
    root = pathlib.Path(directory)
    other = 5 if qt == 6 else 6
    (root / 'CMakeLists.txt').write_text(f'''
cmake_minimum_required(VERSION 3.19)
project(jdns_wrong_qt LANGUAGES CXX)
set(QT_DEFAULT_MAJOR_VERSION {other})
# The opposite Qt major is intentionally NOT installed in this CI job.
# Check that the installed package rejects a mismatched consumer before
# resolving any Qt dependencies, rather than requiring both Qt versions.
set(_config "{(prefix / f'lib/cmake/qjdns-qt{qt}/QJDns-qt{qt}Config.cmake').as_posix()}")
if(NOT EXISTS "${{_config}}")
message(FATAL_ERROR "missing installed QJDns package configuration")
endif()
find_package(QJDns-qt{qt} 3.0 CONFIG QUIET
    PATHS "{(prefix / f'lib/cmake/qjdns-qt{qt}').as_posix()}" NO_DEFAULT_PATH)
if(QJDns-qt{qt}_FOUND OR TARGET QJDns::QJDns)
message(FATAL_ERROR "accepted a package for the wrong Qt major")
endif()
''')
    result = subprocess.run(['cmake', '-S', str(root), '-B', str(root / 'build')],
                            capture_output=True, text=True)
    assert result.returncode == 0, result.stdout + result.stderr
print(f'Qt {qt}: installed version and Qt-major rejection checks passed', flush=True)
