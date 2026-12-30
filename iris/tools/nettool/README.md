# nettool

To build the network diagnostics utility, add `-DIRIS_BUILD_NETTOOL=ON` to
your usual Iris CMake configuration. The full `IRIS_BUILD_TOOLS` option also
includes nettool.

From the repository root with a single-configuration generator:

```sh
cmake -S . -B build -DIRIS_BUILD_NETTOOL=ON -DIRIS_BUILD_TESTS=ON
cmake --build build --target nettool
ctest --test-dir build -R '^nettool_' --output-on-failure
build/tools/nettool/nettool rservp localhost 5222
build/tools/nettool/nettool rservd example.org _xmpp-client._tcp
```

Run without arguments to list all commands. Remote SRV lookups require
JDNS and a domain that publishes the requested service.
