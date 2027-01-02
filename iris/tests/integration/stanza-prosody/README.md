# Live stanza protocol regressions

Small end-to-end XMPP cases belong here when they need a real client stream
and server-mediated delivery (namespace inheritance, XML attributes, extension
round-trips, IQ routing). Use local unit tests for pure codecs, hash vectors
and input validation. Encryption and Jingle media lifecycle retain their
specialized fixtures.

Ordinary Linux Qt6 CI builds these clients against its existing Release Iris
library and runs the generic stanza suite on every PR/master CI. JinglePub
shares the server but is selected only for relevant changes or manual
dispatch. The separate `jinglepub-prosody.yml` workflow remains available
for standalone manual runs; it is not triggered by ordinary CI.

Add a named function to the `cases` array in `client.cpp`. Each receives
two authenticated Clients. Use public Iris APIs, unique test stanza IDs,
scoped signal connections and bounded `waitFor` deadlines. Check both the
typed result and relevant namespace URIs/attributes in the received stanza
where appropriate. Do not compare literal prefixes or serialized whitespace.
No external service, sleeps, or production accounts are required.

Build with the existing integration CMake entry point:

```sh
cmake -S tests/integration/jinglepub-prosody -B build-prosody -G Ninja
cmake --build build-prosody --target iris_stanza_prosody_client
```

With the CI Prosody configuration running locally on 127.0.0.1:5222 and
three disposable registered accounts:

```sh
./build-prosody/iris_stanza_prosody_client protocol01@localhost/alice ci-pass-protocol01 protocol02@localhost/bob ci-pass-protocol02 protocol03@localhost/sm ci-pass-protocol03
```

The third account exercises XEP-0198 through a loopback proxy. Checks cover
idle probes, shortened deadlines, quiet recovery after a refused connection,
replay of only the unacknowledged tail and failed resumption.

Initial cases: localized message bodies, origin ID, receipts, chat state and
processing hints; disco identity namespace and advertised caps hash. CI
reports each case name and fails on a timeout or a failed assertion.

The localized disco case checks existing Iris parsing against two fixed input
forms (standard xml:lang and legacy lang), then performs a live disco request
with a nonempty identity language. It reports the outgoing/incoming XML and
caps hashes. QXmlStreamReader independently checks the attribute spelling;
DISCO_LANGUAGE_STANDARD_WIRE is a diagnostic, not a conformance gate for
this infrastructure PR. Identity and hash mismatches remain test failures.
Client XML traces are stream fragments, not byte-for-byte network captures.
