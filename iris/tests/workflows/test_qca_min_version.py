"""Check QCA version selection and installed SDK compatibility.

Run with python3 -m unittest discover -s tests/workflows -v.
No network or system package installation is used.
"""

import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]


@unittest.skipUnless(shutil.which('cmake'), 'CMake is required')
class QcaMinimumVersion(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory(prefix='iris-qca-min-')
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        self.build = self.root / 'build'
        module = self.root / 'cmake/modules/IrisQCA.cmake'
        module.parent.mkdir(parents=True)
        shutil.copyfile(ROOT / 'cmake/modules/IrisQCA.cmake', module)
        shutil.copyfile(ROOT / 'cmake/modules/JsonGet.cmake', module.parent / 'JsonGet.cmake')
        (self.root / 'dependencies.lock.json').write_text(json.dumps(
            {'qca': {'tag': 'v3.1.2', 'commit': 'a' * 40, 'minimum_version': '3.0.10',
                     'minimum_version_windows': '3.1.2'}}))
        (self.root / 'CMakeLists.txt').write_text('''cmake_minimum_required(VERSION 3.19)
project(qca_minimum LANGUAGES NONE)
set(QT_DEFAULT_MAJOR_VERSION 6)
set(IRIS_BUNDLED_QCA OFF)
set(IRIS_SYSTEM_QCA 3 CACHE STRING "QCA generation")
# Simulate Windows policy without needing a Windows SDK on Linux CI.
if(IRIS_TEST_PLATFORM_WIN32)
    set(WIN32 TRUE)
endif()
if(PRELOAD_QCA)
    find_package(Qca3-qt6 CONFIG REQUIRED)
endif()
include(cmake/modules/IrisQCA.cmake)
if(GENERATE_SDK)
    set(IRIS_LIB_VERSION_STRING 1.1.2)
    set(IRIS_LIB_VERSION_MAJOR 1)
    set(IRIS_LIB_VERSION_MINOR 1)
    set(IRIS_LIB_VERSION_PATCH 2)
    include(CMakePackageConfigHelpers)
    configure_package_config_file(IrisConfig.cmake.in "${CMAKE_BINARY_DIR}/sdk/IrisConfig.cmake"
                                  INSTALL_DESTINATION lib/cmake/Iris)
    file(WRITE "${CMAKE_BINARY_DIR}/sdk/IrisTargets.cmake"
         "add_library(Iris::Iris INTERFACE IMPORTED)\n")
endif()
''')
        shutil.copyfile(ROOT / 'IrisConfig.cmake.in', self.root / 'IrisConfig.cmake.in')
        self.package = self.root / 'prefix/lib/cmake/Qca3-qt6'
        self.package.mkdir(parents=True)
        (self.package / 'Qca3-qt6Config.cmake').write_text(
            'if(NOT TARGET Qca3::Qca)\n'
            '    add_library(Qca3::Qca INTERFACE IMPORTED)\n'
            'endif()\n')

    def configure(self, version, success=True, *options):
        (self.package / 'Qca3-qt6ConfigVersion.cmake').write_text(f'''
set(PACKAGE_VERSION "{version}")
if(PACKAGE_VERSION VERSION_LESS PACKAGE_FIND_VERSION)
    set(PACKAGE_VERSION_COMPATIBLE FALSE)
else()
    set(PACKAGE_VERSION_COMPATIBLE TRUE)
endif()
''')
        result = subprocess.run(['cmake', '-S', str(self.root), '-B', str(self.build),
                                 '-DCMAKE_PREFIX_PATH=' + str(self.root / 'prefix'),
                                 '-DCMAKE_FIND_ROOT_PATH=' + str(self.root),
                                 '-DCMAKE_FIND_ROOT_PATH_MODE_PACKAGE=ONLY', *options],
                                capture_output=True, text=True, timeout=30)
        if success:
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            expected = '3.1.2' if '-DIRIS_TEST_PLATFORM_WIN32=ON' in options else '3.0.10'
            self.assertEqual((self.build / 'iris-qca-min-version.txt').read_text().strip(), expected)
        else:
            self.assertNotEqual(result.returncode, 0)
            minimum = '3.1.2' if '-DIRIS_TEST_PLATFORM_WIN32=ON' in options else '3.0.10'
            self.assertIn('>= ' + minimum, result.stdout + result.stderr)

    def test_qca_306_rejected(self):
        self.configure('3.0.6', False)

    def test_qca_309_rejected(self):
        self.configure('3.0.9', False)

    def test_qca_3010_accepted(self):
        self.configure('3.0.10')

    def test_newer_qca_accepted(self):
        self.configure('3.0.11')

    def test_windows_311_rejected(self):
        self.configure('3.1.1', False, '-DIRIS_TEST_PLATFORM_WIN32=ON')

    def test_windows_312_accepted(self):
        self.configure('3.1.2', True, '-DIRIS_TEST_PLATFORM_WIN32=ON')

    def test_linux_3010_still_accepted(self):
        self.configure('3.0.10', True)

    def test_preloaded_old_target_rejected(self):
        self.configure('3.0.9', False, '-DPRELOAD_QCA=ON')

    def check_sdk(self, version, preload=False, windows=False):
        options = ['-DGENERATE_SDK=ON']
        if windows:
            options.append('-DIRIS_TEST_PLATFORM_WIN32=ON')
        self.configure('3.1.2' if windows else '3.0.10', True, *options)
        # Change the consumer's installed QCA after building the Iris SDK.
        (self.package / 'Qca3-qt6ConfigVersion.cmake').write_text(f"""
set(PACKAGE_VERSION "{version}")
if(PACKAGE_VERSION VERSION_LESS PACKAGE_FIND_VERSION)
    set(PACKAGE_VERSION_COMPATIBLE FALSE)
else()
    set(PACKAGE_VERSION_COMPATIBLE TRUE)
endif()
""")
        qt = self.root / 'prefix/lib/cmake/Qt6'
        qt.mkdir()
        (qt / 'Qt6Config.cmake').write_text('set(Qt6_FOUND TRUE)\n')
        (qt / 'Qt6ConfigVersion.cmake').write_text(
            'set(PACKAGE_VERSION 6.4.0)\nset(PACKAGE_VERSION_COMPATIBLE TRUE)\n')
        consumer = self.root / 'consumer'
        consumer.mkdir()
        (consumer / 'CMakeLists.txt').write_text(
            'cmake_minimum_required(VERSION 3.11)\nproject(consumer LANGUAGES NONE)\n'
            + ('find_package(Qca3-qt6 CONFIG REQUIRED)\n' if preload else '')
            + 'find_package(Iris CONFIG REQUIRED)\n')
        result = subprocess.run(['cmake', '-S', str(consumer), '-B', str(self.root / 'consumer-build'),
                                 '-DIris_DIR=' + str(self.build / 'sdk'),
                                 '-DCMAKE_PREFIX_PATH=' + str(self.root / 'prefix'),
                                 '-DCMAKE_FIND_ROOT_PATH=' + str(self.root),
                                 '-DCMAKE_FIND_ROOT_PATH_MODE_PACKAGE=ONLY'],
                                capture_output=True, text=True, timeout=30)
        minimum = '3.1.2' if windows else '3.0.10'
        if tuple(map(int, version.split('.'))) < tuple(map(int, minimum.split('.'))):
            self.assertNotEqual(result.returncode, 0)
            self.assertIn(minimum, result.stdout + result.stderr)
        else:
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_sdk_rejects_old_qca(self):
        self.check_sdk('3.0.9')

    def test_sdk_rejects_preloaded_old_qca(self):
        self.check_sdk('3.0.9', preload=True)

    def test_sdk_accepts_newer_qca(self):
        self.check_sdk('3.0.11')

    def test_windows_sdk_rejects_311(self):
        self.check_sdk('3.1.1', windows=True)

    def test_windows_sdk_accepts_312(self):
        self.check_sdk('3.1.2', windows=True)



if __name__ == '__main__':
    unittest.main()
