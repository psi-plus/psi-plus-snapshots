// SPDX-License-Identifier: GPL-2.0-or-later
#include <cstdlib>
#include <iostream>
#include <string>

int main(int argc, char **argv)
{
    // A real process with separate argv entries also tests paths containing spaces.
    if (argc != 3 || std::string(argv[1]) != "-query")
        return 2;
    const std::string property = argv[2];
    if (std::getenv("QCA_TEST_QMAKE_FAIL") && property == "QT_INSTALL_PREFIX") {
        std::cout << "not a valid path\n";
        std::cerr << "query failure\n";
        return 7;
    }
    std::cout << "/fixture Qt SDK/" << property << '\n';
    return 0;
}
