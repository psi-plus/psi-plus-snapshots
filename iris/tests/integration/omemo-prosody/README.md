# OMEMO integration against real Prosody

The CI test uses a fresh loopback-only Prosody instance per wire profile
(OMEMO 2 or legacy). Three independent Iris Clients use separate memory
key/trust stores, two resources of Alice and one of Bob. Production
encryption, PEP publication, Carbons and MAM tasks are used without
synthetic stanza injection.

Assertions: both profiles publish successfully on the real server,
two own devices have distinct IDs, a sent Carbon is encrypted for the
other device, Bob receives the original plaintext, MAM replay of that
Carbon returns DuplicateMessage, and a second message sent with Carbons
disabled can be decoded from MAM. A reply addressed to Alice's desktop
must be received directly there and as a decrypted received Carbon on
her phone, with exact forwarding types checked in both directions.
PEP request counts are emitted by
operation phase, initially diagnostic rather than a fixed budget.

The driver waits for operation completion signals with deadlines.
No sleeps are used to establish protocol ordering. The shell readiness
probe waits only for the test server's TCP listener. This is test-only
code; the synchronous-looking driver does not change production API
or event-loop behavior.

The same run adds a third Alice device to the established conversation,
checks its actual ciphertext recipient ID and received Carbon, recreates
its client with retained key/trust stores, exchanges messages in both
directions, retires the offline device via PEP and checks that subsequent
ciphertexts exclude it while both remaining devices receive the message.

Further coverage: members-only MUC with room MAM,
PEP request budget assertions, and real-server publication error cases.
Deterministic fixtures continue to cover deliberately reordered and
malformed stanzas.

The server configuration intentionally permits unencrypted authentication
on loopback and uses disposable credentials. Never deploy it elsewhere.

The OMEMO 2 run also connects two Alice resources restricted to Legacy
and OMEMO 2 respectively, alongside the existing dual-profile clients.
Automatic direct text sends use one stanza and one ID. The test checks
both encrypted blocks and their exact device sets, then verifies the
plaintext after direct delivery, sent and received Carbons, and a note
sent to Alice's own Legacy resource. Explicit profile requests keep
using a single format.
