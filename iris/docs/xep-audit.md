# XEP implementation audit

Reviewed baseline: `aba03852829870fef8654793c5ba894832ff05b6` (master).
The DOAP is a library capability inventory, not Psi's client compliance list.

## Method

- Read the official XEP revision, including wire elements, business rules and revision changes; compare with implementation and public APIs, not just namespace strings.
- `complete`: the reviewed library-side profile implements the XEP's applicable mandatory protocol behavior. An optional operation or an extra convenience API is not required for completeness. Caller-owned UI, history, contact/conversation policy, network/media backends and service-side duties are not failures of the library. The note identifies the role/profile supported.
- `partial`: name concrete missing protocol capabilities, mandatory behavior in the implemented role, or a distinct partially implemented protocol role. Optional limitations and missing convenience helpers alone do not make the reviewed profile partial. A consuming XEP that fails to use an available prerequisite as required is assessed under the consuming XEP; the prerequisite is reviewed against its own specification.
- `deprecated`: retained legacy compatibility; not simply the XSF lifecycle status. Do not invent `planned` or `wontfix` without a project decision.
- `xmpp:version` is the XEP document revision, not the namespace suffix or Iris release. `xmpp:since` is the first supporting Iris release and requires separate history evidence.
- An unversioned DOAP entry is preliminary; do not report it as a completed revision audit.
- Record evidence, actual gaps and optional improvements here. Fix implementation defects separately, with targeted tests. Existing test references do not mean tests were run during this docs review.

## Pass 1 — message extensions, file sharing, metadata

### [XEP-0184](https://xmpp.org/extensions/xep-0184.html) — 1.4.0 — complete

Receipt request/received codec and ID accessors. Receipt selection, authorization and tracking are application policy. Historical missing-ID compatibility is retained.

**Evidence / follow-up:** types.cpp: receipt accessors, toStanza/fromStanza. Both wire elements are supported. A malformed received without ID falls back to the stanza ID; callers must provide an ID for valid outgoing receipts. Tighten malformed-input behavior separately.

### [XEP-0301](https://xmpp.org/extensions/xep-0301.html) — 1.0 — complete

RTT packet codec, Unicode-aware sender, sequence recovery, receiver and timed playback. Application supplies consent, clock, routing and display. Sender uses draft-diff mode rather than optional keystroke-timing capture.

**Evidence / follow-up:** xmpp_rtt.h/.cpp, xmpp_rtt_xml.cpp, types.cpp; tests/message/rttcore.cpp, rtt.cpp and rttomemo.cpp. Sender supports insert/erase, new/reset/edit, periodic refresh and bounded send interval. Receiver supports init/cancel and wait with latency shortening; public Packet API permits constructing control and timed packets. No GUI or optional remote cursor renderer required.

### [XEP-0308](https://xmpp.org/extensions/xep-0308.html) — 1.2.1 — complete

Correction target ID codec; application chooses and validates the message being corrected using its conversation history.

**Evidence / follow-up:** types.cpp: setReplaceId, toStanza/fromStanza. The wire extension is a single target ID; sender/last-message eligibility requires history.

### [XEP-0333](https://xmpp.org/extensions/xep-0333.html) — 1.0.0 — complete

Displayed and markable fields, separate from receipts. Application tracks displayed state and chooses the referenced ID. Old received/acknowledged markers are not part of this revision.

**Evidence / follow-up:** types.cpp: markable/displayedMarkerId; tests/message/displayedmarkers.cpp, tests/jingle/displayedmarkers.cpp. Markable only serialized with stanza ID; empty displayed ID not serialized. Generic caps, stanza ID and MUC APIs expose the information needed for target selection.

### [XEP-0334](https://xmpp.org/extensions/xep-0334.html) — 1.0.0 — complete

All four processing hints can be parsed and serialized. Routing and storage enforcement belong to the receiving service/application.

**Evidence / follow-up:** types.cpp: NoPermanentStore, NoStore, NoCopy, Store in both directions. Caller selects suitable flags.

### [XEP-0393](https://xmpp.org/extensions/xep-0393.html) — 1.1.1 — partial

The unstyled opt-out element is supported. The message styling block/span grammar is not interpreted by Iris; application rendering is separate.

**Evidence / follow-up:** XEP-0393 defines actual formatting grammar, including mandatory span boundaries and block quote interpretation. The unstyled marker alone cannot implement that grammar. A host may implement styling itself; rendering is not expected of a GUI-free library. Reviewed source: `types.cpp`, `tests/message/styling.cpp`.

### [XEP-0424](https://xmpp.org/extensions/xep-0424.html) — 0.6.0 — complete

Ordinary retraction action ID, message IDs and store hint are supported. The optional human-readable reason and server-generated tombstone metadata are not exposed in the ordinary typed model; history and display belong to the caller.

**Evidence / follow-up:** XEP-0424 sections 3–5 make reason and client display optional; tombstone generation/advertisement is a server option, and retraction actions must remain archived. JT_Message uses UUID-based Client::genUniqueId for outgoing ID when absent; ordinary retract action and store are represented. No claim of the optional tombstone metadata feature. Reviewed source: `types.cpp`.

### [XEP-0426](https://xmpp.org/extensions/xep-0426.html) — 0.3.0 — complete

Code-point indexing and conversion to Qt UTF-16 offsets; grapheme splitting is allowed on receive. Application selects suitable display/selection boundaries.

**Evidence / follow-up:** types.cpp FallbackRange::toUtf16, xmpp_rtt.cpp codePoints/qString; tests/message/replies.cpp and rttcore.cpp. Half-open intervals and surrogate-pair conversion match the specification.

### [XEP-0428](https://xmpp.org/extensions/xep-0428.html) — 0.2.1 — complete

Multiple body/subject fallback ranges, whole-field and empty-element indications, namespace lookup and code-point-to-UTF-16 conversion. Application chooses which fallback to hide.

**Evidence / follow-up:** types.cpp FallbackRange, setFallbacks, bodyFallbacks, toStanza/fromStanza; tests/message/replies.cpp. Empty fallback expands to both whole fields. Follow-up: serializer emits body before subject while schema sequences subject first; add mixed-field regression test and correct ordering. This does not prevent representing the required ranges.

### [XEP-0431](https://xmpp.org/extensions/xep-0431.html) — 0.2.0 — complete

Capability-gated full-text filter in MAM page queries. Search semantics/indexing are server-defined; application consumes results.

**Evidence / follow-up:** xmpp_mamtask.h/.cpp: getBeforePage/getAfterPage fullText, archiveFeatures check, {urn:xmpp:fulltext:0}fulltext form field. XEP is Deferred but implemented; not equivalent to DOAP deprecated.

### [XEP-0444](https://xmpp.org/extensions/xep-0444.html) — 0.2.1 — complete

Reaction set codec including empty-set removal and automatic store hint. Generic disco form APIs expose restrictions; application validates emoji, selects message IDs and maintains reaction state.

**Evidence / follow-up:** types.cpp Message::Reactions, toStanza/fromStanza; generic DiscoItem/XData expose max_reactions_per_user and allowlist. Follow-up: explicit empty-set roundtrip coverage and empty-text behavior. Maintainer decision: do not add per-reaction child namespace checks; existing parent namespace validation is sufficient.

### [XEP-0446](https://xmpp.org/extensions/xep-0446.html) — 0.2.0 — complete

File metadata XML including date, multilingual description, hashes, MIME type, size, name, dimensions, duration and multiple thumbnails. Application obtains metadata and handles safe local filenames.

**Evidence / follow-up:** jingle-file.h/.cpp File::toMetadataXml and parser; tests/jingle/domlifetime.cpp. All named fields have representations. Default MIME behavior and unknown extensions deserve independent tests.

### [XEP-0447](https://xmpp.org/extensions/xep-0447.html) — 0.3.1 — complete

Multiple file-sharing payloads, dispositions, source IDs, URL/Jingle/encrypted/opaque sources and source attachments; existing OOB, SIMS, fallback and hashing APIs allow compatibility messages. Application selects transports and storage.

**Evidence / follow-up:** xmpp_file-sharing.h/.cpp, types.cpp, xmpp_reference.cpp, jingle-file.cpp, httpfileupload.cpp; tests/jingle/domlifetime.cpp and tests/message/simsfallback.cpp. Caller has enough building blocks to compose fallback/SIMS and associate attached sources.

### [XEP-0448](https://xmpp.org/extensions/xep-0448.html) — 0.2.0 — complete

Encrypted source codec, all three specified cipher profiles, random key/IV generation, ciphertext hashing and byte-array/streaming crypto. GCM requires appended tags; streaming GCM input must be seekable. QCA provider availability and final hash verification/commit are caller concerns.

**Evidence / follow-up:** xmpp_file-sharing.h/.cpp: EncryptingDevice, encrypt/decrypt/decryptToDevice, FileSharing::isValid. All three cipher IDs/key/IV lengths; original-size truncation supported. Tagged GCM is recommended wire format; tagless GCM is not supported by current helpers, an optional interoperability limitation. Caller verifies hashes and commits output only after successful finalization. CBC alone does not authenticate bytes.

### [XEP-0453](https://xmpp.org/extensions/xep-0453.html) — 0.1.2 — complete

RDF/XML DOAP project metadata published in the source repository.

**Evidence / follow-up:** iris.doap uses SupportedXep, xep, status, version and note. No invented since values. Submission to XSF software list is a separate publication step.

### [XEP-0461](https://xmpp.org/extensions/xep-0461.html) — 0.2.1 — complete

Reply ID/JID codec, stable IDs and fallback range helpers. Application selects the correct target and composes quoted fallback from history.

**Evidence / follow-up:** types.cpp Message::Reply, setReply, toStanza/fromStanza and fallback helpers; tests/message/replies.cpp. No thread/history GUI required.

## Pass 2 — stream management, discovery, registration and forms

### [XEP-0004](https://xmpp.org/extensions/xep-0004.html) — 2.13.2 — partial

Data forms and field types, validation, options and media fields are supported. Multi-item result tables lose reported field types and multiple values per cell, and cannot be serialized.

**Evidence / follow-up:** XEP-0004 result tables are valid protocol data, not an unrelated application feature: the reported/item model must represent the values received. XData ReportItem flattens cells and has no corresponding serializer. Reviewed source: `xmpp_xdata.h/.cpp`.

### [XEP-0030](https://xmpp.org/extensions/xep-0030.html) — 2.5.0 — partial

Disco info/items requests, identities, features, extended forms and capability-node info responses are supported. No reusable disco#items responder, including the required empty result for an entity without items.

**Evidence / follow-up:** XEP-0030 requires an empty items result when no children exist; requesting items does not implement that receiving role. xmpp_tasks.cpp and client.cpp expose the info responder but no equivalent items responder. Reviewed source: `xmpp_discoinfotask.cpp`, `xmpp_tasks.cpp`, `client.cpp`.

### [XEP-0049](https://xmpp.org/extensions/xep-0049.html) — 1.2 — partial

Private XML storage exchanges for legacy bookmarks and roster group delimiters are supported; no reusable arbitrary-namespace storage retrieval and update workflow is exposed.

**Evidence / follow-up:** XEP-0049 defines storage and retrieval for arbitrary application XML. The existing protocol-specific consumers do not expose that generic storage capability; generic IQ/XML construction alone is not a Private XML implementation. Reviewed source: `xmpp_bookmarkmanager.cpp`, `xmpp_tasks.cpp`.

### [XEP-0055](https://xmpp.org/extensions/xep-0055.html) — 1.3 — complete

Legacy search field requests/submission and results, plus extended XData search forms. Caller supplies search criteria and consumes results; multi-valued XData result cells have the generic XEP-0004 limitation.

**Evidence / follow-up:** xmpp_tasks.cpp JT_Search::get/set/take, Form and SearchResult. Both legacy and extended search forms are available. The XData result representation limitation is tracked under XEP-0004.

### [XEP-0066](https://xmpp.org/extensions/xep-0066.html) — 1.6 — partial

Message jabber:x:oob URLs and descriptions are parsed and serialized. Presence OOB data is not exposed; the separate jabber:iq:oob file-transfer exchange is not implemented.

**Evidence / follow-up:** XEP-0066 sections 2–4 permit separate IQ and message/presence namespace support (and/or discovery). An IQ implementation is not required to claim jabber:x:oob; the latter explicitly supports both message and presence. Iris exposes only the message profile, and does not automatically advertise jabber:x:oob. The host can advertise only what it supports. Reviewed source: `types.cpp`, `tests/message/simsfallback.cpp`.

### [XEP-0068](https://xmpp.org/extensions/xep-0068.html) — 1.3.0 — partial

Standardized FORM_TYPE and field-name/value representation; duplicate fields and conflicting hidden FORM_TYPE values are detected. A typeless FORM_TYPE in a submit form is treated as an ordinary field instead of a context indicator.

**Evidence / follow-up:** XEP-0068 section 5 explicitly requires treating FORM_TYPE as a context indicator in submit forms even when the type attribute is omitted. The remaining issue is in XData's own standardized-form handling. Reviewed source: `xmpp_xdata.cpp`, `tests/jingle/ownresourcecaps.cpp`.

### [XEP-0077](https://xmpp.org/extensions/xep-0077.html) — 2.4 — partial

Account registration, legacy and XData submission, password change and removal are supported. Registration redirects encoded in jabber:x:oob are not exposed; optional stream-feature detection is absent.

**Evidence / follow-up:** XEP-0077 sections 10–11 require the applicable processing of namespace combinations, including presenting a redirect URL with instructions when the receiving implementation understands OOB. JT_Register::take drops the OOB URL even though Iris supports message OOB. This integration gap belongs to registration, not XEP-0066. Stream-feature advertisement is optional and is not a reason for partial. Reviewed source: `xmpp_tasks.cpp`, `protocol.cpp`.

### [XEP-0078](https://xmpp.org/extensions/xep-0078.html) — 2.5 — deprecated

Legacy non-SASL authentication retained for compatibility with historical servers; superseded by RFC 6120 SASL.

**Evidence / follow-up:** protocol.cpp legacy jabber:iq:auth flow and stream.cpp authentication. Not recommended for new integrations; no claim of modern authentication security for this obsolete extension.

### [XEP-0092](https://xmpp.org/extensions/xep-0092.html) — 1.1 — complete

Software version queries and replies with application-provided name, version and OS information.

**Evidence / follow-up:** xmpp_tasks.cpp JT_ClientVersion and JT_ServInfo; client.cpp version/name/OS getters and setters. No application UI needed.

### [XEP-0115](https://xmpp.org/extensions/xep-0115.html) — 1.6.0 — partial

Capabilities advertisement, discovery, verification and shared cache; duplicate features/identities, conflicting FORM_TYPE and identity xml:lang are handled. UTF-16 sorting can differ from required UTF-8 octet ordering for supplementary characters (#238).

**Evidence / follow-up:** XEP-0115 verification string construction requires i;octet collation; Qt UTF-16 code-unit ordering is not equivalent for supplementary characters. See issue #238; xml:lang itself is not the identified defect. Reviewed source: `xmpp_discoitem.cpp`, `xmpp_caps.cpp`, `tests/jingle/ownresourcecaps.cpp`.

### [XEP-0128](https://xmpp.org/extensions/xep-0128.html) — 1.0.1 — complete

Extended disco info forms can be parsed, generated and accessed by registered FORM_TYPE. Applications provide application-specific form data.

**Evidence / follow-up:** xmpp_discoitem.cpp fromDiscoInfoResult/toDiscoInfoResult, registeredExtension, XData registrarType and form APIs. Generic form limitations tracked under XEP-0004/0068.

### [XEP-0138](https://xmpp.org/extensions/xep-0138.html) — 2.1 — deprecated

Legacy zlib stream-compression negotiation and codec retained; XEP is obsolete and not recommended for new deployments.

**Evidence / follow-up:** xmpp-core/protocol.cpp compression feature/negotiation, stream.cpp, compressionhandler.cpp and zlib compressor/decompressor. Zlib is the mandatory algorithm; optional algorithms not required. Legacy status does not mean removed.

### [XEP-0198](https://xmpp.org/extensions/xep-0198.html) — 1.6.3 — complete

SM v3 enable/ack/resume, queue, replay and resumption location; acknowledgement ranges, failed-resume h and rejected enable are handled. Optional server max tracking and inline SASL2/BIND2 are absent; checking echoed previd would be defensive validation.

**Evidence / follow-up:** XEP-0198 sections 3–6 require the server, not the client, to include the former ID in resumed; client handling uses h to replay unhandled stanzas. Tracking max is optional and inline SASL2/BIND2 applies only when those profiles are used. CoreProtocol does not verify echoed previd; this is a hardening opportunity, not an explicit receiver MUST in this revision. Reviewed source: `xmpp-core/sm.cpp`, `protocol.cpp`, `stream.cpp`, `tests/jingle/coreprotocolerrors.cpp`, `tests/integration/stanza-prosody/smreconnect.cpp`.

### [XEP-0199](https://xmpp.org/extensions/xep-0199.html) — 2.0.1 — complete

Incoming XMPP ping responder and service-discovery feature advertisement. Application-initiated ping scheduling and a dedicated outgoing request convenience task are not provided.

**Evidence / follow-up:** XEP-0199 sections 2–4 require a supporting recipient to return an IQ result (or service-unavailable when appropriate) and advertise support. JT_PongServer and Client's ping feature implement the responder role. The XEP does not require a client to initiate pings periodically or define an outgoing helper API. Reviewed source: `xmpp_tasks.cpp`, `client.cpp`.

### [XEP-0202](https://xmpp.org/extensions/xep-0202.html) — 2.0 — complete

Entity Time request and response, UTC and timezone-offset conversion.

**Evidence / follow-up:** xmpp_tasks.cpp JT_EntityTime::get/take and JT_ServInfo::take; client.cpp advertises urn:xmpp:time. Corrects erroneous prior mapping to XEP-0319 (Last User Interaction in Presence).

### [XEP-0203](https://xmpp.org/extensions/xep-0203.html) — 2.0 — complete

Modern delayed-delivery UTC timestamps in message/presence and forwarding; historical timestamp compatibility. Optional sender and human-readable reason are not preserved in the typed model.

**Evidence / follow-up:** XEP-0203 section 2 requires stamp in UTC, which the outgoing serializer emits; from and reason are optional and the recipient is not required to display or retain them. A consumer extension with additional timestamp requirements is responsible for satisfying them. Reviewed source: `types.cpp`, `xmpp_tasks.cpp`, `xmpp_forwarding.cpp`.

### [XEP-0221](https://xmpp.org/extensions/xep-0221.html) — 1.0 — complete

Media element codec, dimensions, alternate URI/MIME representations and media-type matching. BoB helper is available for cid references; decoding and presentation are caller responsibilities.

**Evidence / follow-up:** xmpp_xdata.h/.cpp MediaElement, MediaUri, field XML parser/serializer, checkSupport(); xmpp_bitsofbinary.cpp and related tasks. No GUI or generic multimedia decoder needed. Optional dimensions are stored as QSize; independent dimension presence could be improved.

### [XEP-0232](https://xmpp.org/extensions/xep-0232.html) — 0.3 — complete

Software information data form generated for discovery; remote form accessed through CapsManager and generic XData APIs.

**Evidence / follow-up:** client.cpp discoInfo construction populates software/software_version/os/os_version; xmpp_caps.cpp clientName/clientVersion/osVersion accessors. Generic XData supports other registered fields. Deferred XSF lifecycle is not a library implementation status.

### [XEP-0440](https://xmpp.org/extensions/xep-0440.html) — 1.0.0 — complete

Client reads advertised channel-binding types and intersects them with available TLS provider types; configures SASL binding or removes unusable PLUS mechanisms. QCA/provider support is required.

**Evidence / follow-up:** xmpp-core/protocol.cpp parses SASL CB feature; stream.cpp selects default or common type and passes binding bytes to QCA SASL. Without feature, uses legacy default behavior. TLS/SASL providers supply channel binding; no extra GUI needed. Server-side feature advertisement is outside client role.

### Corrected inventory mappings

- XEP-0319 (Last User Interaction in Presence) was erroneously listed as Entity Time. No typed `urn:xmpp:idle:1` support found in the inspected source/search; removed the incorrect DOAP claim. Entity Time is XEP-0202 and is now listed. Revisit idle presence during the presence/MUC audit if other evidence is found.
- XEP-0068 was absent despite existing FORM_TYPE support. Added as partial.
- XEP-0453 0.1.2 confirms the allowed status vocabulary; there is no generic `unsupported` status. Unimplemented XEPs without a maintainer decision about planned/wontfix belong in this audit rather than invented DOAP statuses.

## Pass 3 — PubSub/PEP, MUC, archives, bookmarks and profiles

Reference revisions are the published XSF documents linked below, checked 2026-12-12. Version numbers denote the reference revision used for the review; a partial status does not assert complete implementation of that revision.

### [XEP-0045](https://xmpp.org/extensions/xep-0045.html) — 1.35.6 — partial

Regular occupant workflow, discovery, join/leave, mediated invitations, history and role/affiliation metadata are supported. Room admin/owner workflows (configuration, listing/managing affiliations and roles, destruction) are not covered by reusable MUC tasks.

**Evidence / follow-up:** XEP-0045 distinguishes occupant, moderator, administrator and owner operations. Basic occupant support is not the missing part; admin and owner IQ exchanges are actual additional client roles (sections 9–11). Direct invitations belong to XEP-0249. Other protocols requiring affiliation queries must perform them in their own workflow. Reviewed source: `xmpp_tasks.cpp`, `types.cpp`.

### [XEP-0048](https://xmpp.org/extensions/xep-0048.html) — 1.2 — deprecated

Legacy Private XML conference and URL bookmarks, including password, nickname and autojoin. Historical whole-list PEP storage:bookmarks profile is not managed by BookmarksManager; native bookmarks preferred.

**Evidence / follow-up:** xmpp_bookmarkmanager.h/.cpp: fetchLegacy/saveLegacy, URL model, native fallback and compatibility. Revision 1.2 documents PEP storage, with Private XML described historically. Preserve this distinction rather than claiming every historical storage backend. The general PubSub API can publish/retrieve payloads but the legacy PEP reconciliation path is absent.

### [XEP-0054](https://xmpp.org/extensions/xep-0054.html) — 1.3.0 — complete

vcard-temp value model and get/set IQ tasks for own/contact/service vCards; legacy conversion to/from vCard4. Application decides caching, profile publication and presentation.

**Evidence / follow-up:** xmpp_vcard.h/.cpp, JT_VCard in xmpp_tasks.cpp, xmpp_vcard4.cpp and tests/message/vcard4.cpp. Broad legacy field model with structured addresses, phone, email, photos, embedded/URI data. No requirement for a GUI or a vCard storage service. This is client-side support, not exhaustive preservation of arbitrary vendor extensions.

### [XEP-0059](https://xmpp.org/extensions/xep-0059.html) — 1.0 — complete

Generic RSM client helper for count-only, first/last, forward/backward and indexed paging; result count and first/last cursor handling. Integrated with disco items and MAM.

**Evidence / follow-up:** xmpp_subsets.h/.cpp SubsetsClientManager::getCount/getFirst/getLast/getNext/getPrevious/getByIndex and makeQueryElement/updateFromElement; JT_DiscoItems and MAMTask. Remote service determines ordering and count precision. No independent server-side RSM required. Optional result metadata is handled internally; consider exposing index/cursors directly to callers as an API improvement.

### [XEP-0060](https://xmpp.org/extensions/xep-0060.html) — 1.30.0 — partial

PubSub retrieval, publishing, retracting, node creation/configuration and notifications are supported. Explicit subscriber and owner workflows (subscriptions, affiliations, authorization, node purge/deletion) are not covered; optional RSM paging and publisher metadata are additional limitations.

**Evidence / follow-up:** XEP-0060 defines subscriber, publisher and owner use cases, not merely PEP event delivery. Missing subscriber and owner workflows delimit the implemented roles. Support for XEP-0059 itself is separate; optional paging in PubSub does not determine XEP-0059 status. Reviewed source: `xmpp_pubsub.h/.cpp`.

### [XEP-0153](https://xmpp.org/extensions/xep-0153.html) — 1.1.1 — partial

vCard photo retrieval, SHA-1 and presence hash/no-avatar indication. The absent update extension and an empty update extension (hash not ready) cannot be distinguished or emitted as distinct states.

**Evidence / follow-up:** XEP-0153 section 4 requires an empty update element while the client is not ready, an empty photo when no avatar exists, and special handling when another resource lacks the extension. The status model collapses two protocol states needed for this behavior. Reviewed source: `xmpp_tasks.cpp`, `types.cpp`.

### [XEP-0163](https://xmpp.org/extensions/xep-0163.html) — 1.2.2 — complete

PEP publication, retrieval and event delivery via generic PubSubManager, discovery of PEP services, caps-based notification interests via application-provided features. No server-side PEP service claimed.

**Evidence / follow-up:** xmpp_pubsub.h/.cpp, xmpp_caps.cpp, Client::setFeatures and disco generation, server feature detection used in BookmarksManager and OMEMO. PEP uses existing PubSub operations and presence-driven implicit subscriptions; explicit PubSub subscription helpers are separately missing under XEP-0060. Application selects nodes and maintains their local state.

### [XEP-0172](https://xmpp.org/extensions/xep-0172.html) — 1.1 — complete

Iris encodes and parses nicknames in messages and presence subscription requests. PubSubManager supports reading, publishing and retracting PEP items and receiving notifications. Applications select the nickname node, advertise notification interests and manage display names and vCard synchronization.

**Evidence / follow-up:** See the message nickname codec in `types.cpp`, subscription presence handling in `xmpp_tasks.cpp`, and `PubSubManager::items`, `publish`, `retract` and `eventReceived` in `xmpp_pubsub.h`.

### [XEP-0223](https://xmpp.org/extensions/xep-0223.html) — 1.1.1 — complete

Generic publish-options, node configuration, retrieval and event handling support the persistent private storage profile; used with whitelist/persist_items for native bookmarks and displayed synchronization.

**Evidence / follow-up:** xmpp_pubsub.h/.cpp supports arbitrary publish options, configuration and items; NativeBookmark::privatePublishOptions and MessageDisplayedSync::publishOptions provide concrete profiles. Callers check publish-options support and choose private node/payload. This is an informational profile of existing operations, not a new wire protocol.

### [XEP-0249](https://xmpp.org/extensions/xep-0249.html) — 1.2 — partial

Direct invitation room JID is parsed and serialized. Optional supplied password, reason, continue and thread attributes are discarded, including the credential needed to honor an invitation to a protected room.

**Evidence / follow-up:** XEP-0249 section 2 makes these attributes optional on the wire but specifies joining the room when the invitation is accepted. Dropping a supplied password prevents this workflow for a protected room. The direct invitation codec belongs here; the mediated invitation and room join protocol belong to XEP-0045. Reviewed source: `types.cpp`.

### [XEP-0280](https://xmpp.org/extensions/xep-0280.html) — 1.0.1 — complete

Carbons v2 enable/disable, own-account envelope checks, sent/received forwarding, private marker and integration with message/encryption processing. Application chooses whether to enable and merges conversation history.

**Evidence / follow-up:** xmpp_carbons.cpp CarbonsManager, JT_MessageCarbons, isOwnCarbon and forwardedMessage; types.cpp private marker; xmpp_forwarding.cpp nested processing; tests/message/carbons.cpp. Supports the required client role; server eligibility rules remain server-owned. Reconnect policy and local duplicate suppression belong to embedding client.

### [XEP-0292](https://xmpp.org/extensions/xep-0292.html) — 0.12.2 — complete

vCard4 XML value model, serialization, legacy conversion and generic PEP publication/retrieval/event APIs. Application selects self/contact node, notification interests, access options and local storage. Explicit PubSub subscriptions are not exposed (see XEP-0060).

**Evidence / follow-up:** xmpp_vcard4.h/.cpp implements RFC6350/6351 data model, legacy conversion and XML; generic PubSubManager::items/publish and eventReceived plus Client::setFeatures permit self and contact vCard workflows and implicit notifications. Explicit subscription is an alternative, not necessary to perform required workflows. Scope is XMPP protocol use, not claim of exhaustive RFC6350 property/parameter conformance. No dedicated vCard4 manager required by this criterion.

### [XEP-0297](https://xmpp.org/extensions/xep-0297.html) — 1.0 — complete

Direct message forwarding preserves multilingual text, subjects, inert formatting, sender, ID and delay. Incoming file announcements yield bounded display metadata only. MAM and Carbons use separate transport processing. Arbitrary inner extensions are not reproduced in manual quotes.

**Evidence / follow-up:** For the jabber:client message profile, Forwarding::toXml preserves the stanza namespace and includes the available delay. Message::fromStanza uses the passive reader for a direct quote and keeps it separate from the outer body. Forwarding::fromXml handles transport envelopes. Sections 3 and 7 recommend retaining relevant children and prohibit normal dispatch of unsolicited quoted stanzas. Standalone IQ and presence are ignored. The reader retains bounded SFS, SIMS and HTTP(S) OOB metadata. Republishing a file for another recipient is a separate client feature. See tests/message/forwarding.cpp and tests/message/encryptionstream.cpp.

### [XEP-0313](https://xmpp.org/extensions/xep-0313.html) — 1.1.3 — complete

MAM v2 client archive queries, JID/date/ID bounds, RSM paging, flipped pages, include-groupchat, stable/complete metadata and full-text extension. Optional client ids-list, archive start/end metadata and query-form discovery are not exposed.

**Evidence / follow-up:** XEP-0313 sections 3–4 and 7 distinguish mandatory RSM support for both roles from optional client filter and extended metadata use. MAMTask gates extended fields/flip-page on the advertised feature and supports baseline RSM fallback. Archive hosting is a server role; MAM preferences belong to XEP-0441. Reviewed source: `xmpp_mamtask.h/.cpp`, `xmpp_mammanager.cpp`.

### [XEP-0359](https://xmpp.org/extensions/xep-0359.html) — 0.7.0 — complete

Origin IDs and multiple assigning-entity stanza IDs, per-issuer lookup, invalid/duplicate issuer handling; generic caps/disco and archive provenance expose data needed for trust decisions.

**Evidence / follow-up:** types.cpp Message::setOriginId, addStanzaId, stanzaId(by), toStanza/fromStanza; tests/message/stanzaids.cpp; MAM and MUC paths. Origin ID stays distinct from envelope ID. Application must not trust IDs merely because parsed, and must validate issuer capabilities and conversation provenance. Library can generate IDs via existing stanza utilities; history key selection is caller-owned.

### [XEP-0402](https://xmpp.org/extensions/xep-0402.html) — 1.2.0 — partial

Native bookmark XML, extensions, PEP fetch/publish/retract, push reconciliation and Private XML fallback. Native manager requires optional #compat and publish-options, excluding valid native-only servers and servers requiring explicit private-node configuration.

**Evidence / follow-up:** XEP-0402 sections 7–8 make #compat optional server-side unification and describe configuring a node first if publish-options is unavailable. BookmarksManager::nativeCandidate applies both as mandatory gates even though PubSub config exists. This is the XEP-0402 workflow's use of XEP-0060, not a deficiency in the latter's configuration support. Reviewed source: `xmpp_bookmarks.cpp`, `xmpp_bookmarkmanager.cpp`.

### [XEP-0421](https://xmpp.org/extensions/xep-0421.html) — 1.0.1 — complete

Presence/message occupant-ID codec, length bound and duplicate-element rejection. Generic room discovery and typed sender/room information permit trust validation; application maps occupants across reconnects and renames.

**Evidence / follow-up:** types.cpp Message/Status::occupantId, xmpp_tasks.cpp JT_PushPresence, tests/message/occupantids.cpp. IDs from wire remain untrusted until room support and origin are verified; the application owns history/identity mapping. No server-side ID generation required.

### [XEP-0425](https://xmpp.org/extensions/xep-0425.html) — 0.3.2 — complete

Moderation IQ request/result/error, room-issued stanza-ID validation, action and tombstone metadata including moderator JID/occupant ID/reason/time and correction target via existing Message API. Application verifies room capability, archive provenance and updates history.

**Evidence / follow-up:** xmpp_moderation.cpp ModeratedRetractionTask and types.cpp moderatedRetraction parsing, bare-room check for live actions, tombstone path and Message::replaceId. Revision 0.3.1 preserves correction references in tombstones, already available via independent XEP-0308 parser; 0.3.2 schema fix does not require new client fields. tests/message/moderation.cpp and moderationmetadata.cpp are existing coverage. Server-side tombstone creation not required.

### [XEP-0490](https://xmpp.org/extensions/xep-0490.html) — 1.1.0 — complete

PEP displayed-state payload, private node options, issuer and notification-origin validation, retrieval/publication via generic PubSub. Optional server-assisted message composition not exposed as a typed Message helper.

**Evidence / follow-up:** xmpp_mds.h/.cpp MessageDisplayedSync::payload/parseItem/publishOptions/isOwnNotification; PubSubManager::items/publish; tests/message/mds.cpp. XEP-0490 1.1.0 section 4.5 server-assisted update is optional. Existing payload can be used in a custom stanza, but no dedicated typed Message integration. Client owns monotonic cursor and MAM catch-up; no server-side persistence required.

### Additional inventory findings

- XEP-0223 is implemented as a profile of generic PubSub operations; add to DOAP rather than treating it as missing just because it has no dedicated class.
- XEP-0441 0.2.0 (MAM Preferences) is separate from XEP-0313. No typed preferences API in MAMTask; do not claim support based on MAM alone.
- Optional server-assisted XEP-0490 is an improvement, not a reason to mark baseline PEP synchronization partial.
- The current native bookmarks compatibility gate is an intentional safety policy for existing legacy data; revisit with an explicit migration design before altering production behavior.

## Pass 4 — encryption, hash functions, SCE and JET

Official XSF reference revisions were checked on 2026-12-12. For the legacy OMEMO wire profile the archived revision is linked explicitly; the current XEP revision does not describe that profile. Keep standards-track features and Iris experimental mappings separate. For a partial entry the listed revision is the reviewed target, not a claim that all its requirements are implemented.

### [XEP-0027](https://xmpp.org/extensions/xep-0027.html) — 1.4 — deprecated

Legacy OpenPGP signed presence/message and encrypted-message wire fields. Actual OpenPGP operations are delegated to an application-supplied encryption method; no native Iris OpenPGP provider. Retained for interoperability.

**Evidence / follow-up:** XEP-0027 sections 2–3; Message::xsigned/xencrypted and Status::xsigned in types.cpp, presence task handling in xmpp_tasks.cpp. The historical specification delegates OpenPGP processing to external OpenPGP software. Iris exposes the necessary wire fields, while Psi's optional GPG integration is not itself an Iris implementation of XEP-0373/0374.

### [XEP-0300](https://xmpp.org/extensions/xep-0300.html) — 1.0.0 — complete

hash and hash-used XML codec, algorithm identifiers, disco advertisement, peer algorithm selection and digest helpers for arrays, files, devices and streams. Supports SHA-1, SHA-2, SHA-3 and BLAKE2b profiles used in XMPP.

**Evidence / follow-up:** xmpp_hash.h/.cpp Hash::Hash(QDomElement), toXml, populateFeatures, fastestHash, compute, StreamHash; Qt/QCA and bundled BLAKE2 fallback. XEP-0300 version 1.0.0 separates wire format from the recommendations in XEP-0414. Input validation could be strengthened: typed constructor accepts non-hash element names with a known algo, permissive base64 and wrong digest length; these are validation defects, not missing wire representations. Avoid claiming support for every IANA algorithm.

### [XEP-0380](https://xmpp.org/extensions/xep-0380.html) — 0.4.0 — partial

EME markers for OMEMO and legacy OpenPGP and incoming encryption metadata, including OMEMO 1/2 and names for unknown methods. No baseline EME feature advertisement from Iris despite its built-in marker emitters.

**Evidence / follow-up:** XEP-0380 section 4 mandates announcing urn:xmpp:eme:0 when supported. Existing emitters and Task decoding provide basic interoperability; a common outbound helper is convenience, not a normative requirement. Client's base features do not include EME; an application can supply the feature but library emitters do not ensure it. Failure-report display is host-owned. Reviewed source: `xmpp_task.cpp`, `xmpp_forwarding.cpp`, `types.cpp`, `xmpp_omemo.cpp`, `mucmanager.cpp`, `tests/message/bobeme.cpp`.

### [XEP-0384](https://xmpp.org/extensions/xep-0384.html) — 0.9.1 — partial

OMEMO 2 (0.9.1 wire profile with signed device labels) and historical legacy 0.3.0 (eu.siacs.conversations.axolotl). OMEMO 2 supports SCE, MUC encryption with host-supplied member/admin/owner lists, PEP lifecycle, recovery, archive/carbon integration and trust/storage. Incoming opt-out notification and mandatory confirmation gate are absent; automatic signed prekey rotation is not implemented. No OMEMO 1 profile claimed.

**Evidence / follow-up:** XEP-0384 opt-out handling requires blocking outgoing messages until plaintext switch has been confirmed. No typed opt-out or gate found. MUC recipients must comprise all three affiliation lists; the OMEMO caller supplies them, and must perform XEP-0045 queries on joining. The lack of reusable MUC admin/owner queries is recorded under XEP-0045; failure to use available queries or track recipients in an OMEMO consumer belongs to XEP-0384. Do not infer cryptographic certification. Reviewed source: `docs/omemo.md`, `xmpp_omemo.h/.cpp`, `xmpp_omemostorage.h/.cpp`.

### [XEP-0391](https://xmpp.org/extensions/xep-0391.html) — 0.1.2 — complete

Generic JET content security negotiation, provider registry, AES-GCM stream wrapper, authentication/failure propagation and file offer/request with known-length ranges using fresh secrets. Requires exact plaintext length; indefinite-length streams are not supported. Transport replacement cannot reuse an existing protected stream secret.

**Evidence / follow-up:** XEP-0391 sections 3–7; jingle-jet.cpp, jingle-jet_p.h, JET stream/connection classes, jingle-ft.cpp and docs/jingle-e2e.md. Both cipher profiles are provided by the JET infrastructure; registered key-delivery providers select the supported one. Content owns its protection, selects provider asynchronously, and fails closed after protection is selected. The documented range support includes offset-to-end with known size, each new content uses fresh keys. Automatic resume policy and file scheduling are caller concerns; unsupported indefinite-length streams are documented separately. Reusing a transport secret on another encrypted stream is deliberately prohibited. Do not claim the non-standard OMEMO 2 mapping is part of this XEP.

### [XEP-0396](https://xmpp.org/extensions/xep-0396.html) — 0.2.0 — complete

Published legacy OMEMO key-transport mapping with AES-128-GCM and discovery, when the legacy profile and provider are available. Also implements an experimental Iris OMEMO 2 SCE/AES-256-GCM mapping; the latter is not standardized by XEP-0396 0.2.0.

**Evidence / follow-up:** XEP-0396 sections 2–5 specify the historical OMEMO key-only message and cipher limitation. jingle-jet-omemo.cpp JetOmemo::encryptSecret/decryptSecret and OmemoEncryption::encryptElement/decryptElement; docs/jingle-e2e.md and docs/xsf-proposals/xep-0396-jet-omemo2.md. Code distinguishes legacy 16-byte transport key and modern 32-byte key. Note the common discovery feature is advertised when either mapping is available; a modern-only runtime therefore does not necessarily implement the legacy mapping. Consider distinct discovery of the experimental mapping as standards work progresses; no assertion that the XSF has adopted the proposal.

### [XEP-0414](https://xmpp.org/extensions/xep-0414.html) — 0.4.0 — complete

Hash provides all mandatory SHA-256, SHA3-256 and BLAKE2b-512 and the recommended modern algorithms. Legacy SHA-1 is retained for historical protocols; callers select algorithms according to the consuming specification and security use case.

**Evidence / follow-up:** XEP-0414 section 5 specifies implementation recommendations for algorithms, not a required selector API. Hash::fastestHash is a speed selector; it does not claim to select secure hashes. An extension choosing an unsuitable algorithm contrary to applicable requirements must be assessed in that extension. Reviewed source: `xmpp_hash.h/.cpp`.

### [XEP-0420](https://xmpp.org/extensions/xep-0420.html) — 0.5.0 — complete

Generic SCE 1 envelope prepare/restore for message, IQ and presence; all four affixes, configurable minimum padding, XEP-0082 time syntax and acceptance of longer incoming padding. Server-visible elements retained outside and sensitive plaintext discarded during restore. Actual encryption and affix policy selected by the encryption method.

**Evidence / follow-up:** XEP-0420 0.5.0 (2026-06-23), sections 4, 7–10 and 12; xmpp_sce.h/.cpp StanzaContentEncryption::prepare/restore, Profile and isServerProcessedElement; xmpp_omemo.cpp supplies the OMEMO profile, EME and storage hints; tests/message SCE/OMEMO coverage. Current revision changes time format and padding behavior: code emits UTC ISO timestamp, verifies syntax, meets configured minimum before adding random padding and does not impose an incoming upper padding length. Built-in classifier covers table 2 entries, plus carbons private. Future registrar additions need review. The generic prepare helper leaves EME/store insertion to the method, and the OMEMO sender honors explicit no-store policy rather than unconditionally adding store; document that deliberate deviation from default SCE storage guidance. No independent encryption algorithm or GUI is required for SCE itself.

### Additional inventory findings

- XEP-0414 recommendations were moved out of XEP-0300; added separately. The distinction between fastest hash selection and verification policy matters.
- Legacy OMEMO 0.3.0, modern OMEMO 2 0.9.1 and the local OMEMO 2 JET extension must not be conflated. No OMEMO 1 claim.
- OTR, modern OpenPGP for XMPP (XEP-0373/0374), and external application encryption plugins are not implied by the generic encryption method registry or EME markers.
- This is a functional/API review, not a cryptographic security audit. Prioritize interoperability/regression tests and independently review cryptographic protocol properties before broadening implementation claims.

## Pass 5 — Jingle, media signaling, bytestreams and transports

Reference revisions checked against official XSF HTML documents on 2026-12-12. The source and current design documentation distinguish reusable signaling, network transport and backend media behavior. Missing external capture/codecs are not an Iris defect. A feature being supported locally is not proof of interoperability with every external client. Existing tests were not rerun for this audit.

### [XEP-0047](https://xmpp.org/extensions/xep-0047.html) — 2.0.1 — complete

IQ-based IBB open, bidirectional data, sequence handling, close and manager/connection API. Optional message-based data transport is not implemented.

**Evidence / follow-up:** xmpp_ibb.cpp: IBBConnection, IBBManager, JT_IBB open/data/close, sequence and block-size handling; jingle-ibb.cpp consumes the same connection API. XEP-0047 section 4 recommends IQ and makes message data optional. Incoming message mode is not implemented by the task; ensure unsupported mode is rejected rather than accepted silently. Existing Jingle IBB lifecycle tests are evidence of coverage, not a new test run.

### [XEP-0065](https://xmpp.org/extensions/xep-0065.html) — 1.8.2 — complete

Direct and proxied SOCKS5 bytestream negotiation, proxy discovery/activation tasks, TCP streams and optional UDP datagrams.

**Evidence / follow-up:** s5b.cpp S5BConnection, S5BManager, JT_S5B and proxy connector; modes Stream/Datagram, proxy activation and incoming/outgoing connections. The client can choose proxy configuration and bind addresses. Operating a third-party public proxy service is outside Iris scope. Verify external interoperability separately.

### [XEP-0166](https://xmpp.org/extensions/xep-0166.html) — 1.1.2 — complete

Jingle core session/content state machines, application/transport registry, negotiation, information messages, errors and tie-break handling. Optional security-info payload dispatch is not implemented; unsupported actions return feature-not-implemented.

**Evidence / follow-up:** XEP-0166 section 7.2.7 and the security discussion define security-info for security methods that need it, not a mandatory independent security handshake. Session::updateFromXml returns feature-not-implemented for this unsupported action. DTLS/JET have independent security signaling; a particular security method requiring security-info must be assessed in its own XEP. Reviewed source: `jingle-session.cpp`, `docs/jingle.md`.

### [XEP-0167](https://xmpp.org/extensions/xep-0167.html) — 1.2.3 — complete

RTP audio/video description and initial offer/answer, payload negotiation, direction changes, advisory description-info, session-info and packet/media-provider interfaces. DTLS-SRTP is integrated; optional SDES-SRTP and dynamic codec/track renegotiation are not implemented.

**Evidence / follow-up:** XEP-0167 section 9 explicitly makes description-info advisory; it is not a requirement for arbitrary live codec/track replacement. Section 7 offers SDES-SRTP and alternative responses to SDES offers, not mandatory support of SDES credentials. Iris uses DTLS-SRTP; transport restart/replacement restrictions belong to transport/session negotiation rather than RTP description coverage. This does not claim interoperability with SDES-only peers. No claim is made that every possible SDP/SRTP interoperability profile is supported. Reviewed source: `jingle-rtp-description.h/.cpp`, `jingle-rtp-negotiation.cpp`, `jingle-rtp.cpp`, `docs/jingle-rtp-design.md`.

### [XEP-0176](https://xmpp.org/extensions/xep-0176.html) — 1.1.1 — partial

Standard ice-udp:1 wire codec, UDP ICE, STUN/TURN, nomination and trickle updates. Full handling of peer-initiated ICE restart during an established session is not established.

**Evidence / follow-up:** XEP-0176 section 5.9 allows either peer to restart an established ICE negotiation with new generation and credentials; initiation is optional, but the peer can send that valid exchange. No complete in-place restart workflow was established. Active RTP media constraints alone are not proof of a core ICE codec defect. This is a static review finding, not a reproduced restart regression. Reviewed source: `jingle-ice-udp.h/.cpp`, `jingle-ice.cpp`, `docs/jingle-rtp-design.md`.

### [XEP-0215](https://xmpp.org/extensions/xep-0215.html) — 1.0.0 — partial

Extdisco v2 service and credential queries, cache, type filtering, trusted pushes and IQ acknowledgements. Credential replies can omit port; ordinary service descriptions without the recommended but non-mandatory port are discarded.

**Evidence / follow-up:** XEP-0215 section 2 lists port as recommended rather than required. ExternalService::fromXml rejects a valid service notification/list entry when it omits port (credentials fixed in #228). This is not a request to invent a default port or to require optional fields; keep the advertised service representable. Expiry handling is separate from XEP-0082. Reviewed source: `xmpp_externalservicediscovery.cpp`, `tests/jingle/extdiscoaddress.cpp`.

### [XEP-0234](https://xmpp.org/extensions/xep-0234.html) — 0.19.1 — complete

File-transfer:5 offer/request, multiple contents, ranged transfers, file metadata, checksum negotiation/verification, receipt and completion/abort lifecycle; registered transports include IBB and S5B. Application supplies QIODevice and storage/consent policy.

**Evidence / follow-up:** jingle-ft.cpp FileTransfer::Application, deviceRequested, range and checksum/received handling; jingle-file.h/.cpp File and Range; jingle-session.cpp content-add; docs/jingle-e2e.md known-length JET ranges. Unknown-length or encrypted stream restrictions depend on the chosen transport/security profile. Resume orchestration and local file naming are host-owned. Checksum and receipt handling is native, not delegated to UI. Existing file lifecycle tests cover local behavior.

### [XEP-0260](https://xmpp.org/extensions/xep-0260.html) — 1.0.3 — complete

Jingle S5B candidate exchange, direct/proxy connection selection, priority tie-break, candidate-used/error, proxy activation/error and TCP/UDP transport modes; replacement handled through generic Jingle lifecycle.

**Evidence / follow-up:** jingle-s5b.cpp PreparedS5bUpdate, onBothSidesFinished, makeKey, proxy activation and mode handling; jingle-session.cpp transport replacement; tests/jingle S5B negotiation/lifecycle. Client chooses network candidates and proxy policy. No public proxy server claim.

### [XEP-0261](https://xmpp.org/extensions/xep-0261.html) — 1.0 — complete

Jingle IBB sid/block-size negotiation, manager-scoped connections and incoming stream routing, multiple sessions, IQ-based data and close lifecycle.

**Evidence / follow-up:** jingle-ibb.cpp transport prepared updates, per-peer/sid connection registry, underlying xmpp_ibb.cpp and client.cpp ibb_incomingReady; existing tests/jingle/ibblifecycle.cpp. XEP-0261 reuses XEP-0047. Optional message-based data not supported (XEP-0047 note), but IQ is the baseline.

### [XEP-0284](https://xmpp.org/extensions/xep-0284.html) — 0.1.4 — partial

One-to-one shared XML editing with Jingle negotiation, snapshots, record edits, ordering/conflict resolution and permissions. Multi-user joining and host coordination are not covered.

**Evidence / follow-up:** XEP-0284 defines distinct one-to-one and multi-user procedures; its state exchange requires offers from host and inviter in a multi-user session. Iris implements the first profile but not the latter; no claim of multi-user SXE. Reviewed source: `jingle-sxe.cpp`, `docs/jingle.md`, `docs/jingle-sxe.md`.

### [XEP-0293](https://xmpp.org/extensions/xep-0293.html) — 1.0.2 — complete

Description-level and payload-level RTCP feedback and trr-int codec, parameter preservation, offer/answer subset validation including default trr-int=0. Media provider implements the negotiated feedback behavior.

**Evidence / follow-up:** jingle-rtp-description.h/.cpp Feedback and feedbackTrrInt, jingle-rtp-negotiation.cpp feedbackSubset and feedbackCompatible. Includes the responder case that removes specific feedback but retains AVPF with trr-int=0. Provider must advertise and implement supported feedback; no claim every RTP feedback mechanism is implemented by Iris. See XEP-0293 sections 3–4.

### [XEP-0294](https://xmpp.org/extensions/xep-0294.html) — 1.1.2 — complete

RTP header extension ID/URI, senders and parameters codec, RFC8285 ID ranges and offer/answer compatibility validation. Packet extension processing belongs to the registered media provider.

**Evidence / follow-up:** jingle-rtp-description.h/.cpp HeaderExtension and validHeaderExtensionId, extmapAllowMixed; jingle-rtp-negotiation.cpp headerExtensionsCompatible, compatibleSenders. The negotiated description is passed to the media endpoint. XEP-0294 sections 3–4 concern signaling; external support for individual extension URIs is not itself a library gap.

### [XEP-0320](https://xmpp.org/extensions/xep-0320.html) — 1.0.0 — complete

DTLS fingerprint and setup role negotiation, certificate fingerprint verification, authenticated DTLS association and SRTP key export/packet-provider bridge. QCA and external media backend supply TLS and SRTP primitives.

**Evidence / follow-up:** jingle-ice.cpp DTLS fingerprint negotiation and runtime gates, jingle-rtp-srtp.* and MediaSession secure association/packet interfaces in jingle-rtp.h; docs/jingle-rtp-design.md and docs/jingle-e2e.md. No plaintext fallback for packet-capable RTP, provider owns SRTP/SRTCP processing. XEP-0320 is DTLS-SRTP signaling, not a requirement to implement a second SRTP cipher in Iris. OMEMO-authenticated fingerprints are a separate local/interoperability extension. Active-call rekey/replacement limitations tracked with ICE/RTP; no external-peer certification.

### [XEP-0338](https://xmpp.org/extensions/xep-0338.html) — 1.1.1 — complete

Grouping XML and initial BUNDLE negotiation, active-session content-add/content-accept with complete proposed/accepted membership and transactional rejection/rollback. No arbitrary regrouping of already accepted content or coordinated active-call association restart.

**Evidence / follow-up:** jingle-session.cpp group snapshots, outgoing/incoming group-extension transactions, tie-break and removal reconciliation; ICE::Pad shared association machinery; docs/jingle.md describes complete membership, rejected additions and stale answer handling. XEP-0338 1.1.0 (2026-10-03) specifies active additions; 1.1.1 adds schema. Section 2.1 explicitly does not define remapping already-accepted membership. Iris supports the standardized addition exchange; arbitrary regrouping is out of scope, active recovery separate. Some older design prose still describes the now-published extension as a proposal; update that documentation after this audit.

### [XEP-0339](https://xmpp.org/extensions/xep-0339.html) — 1.0.1 — complete

Source-specific SSRC attributes, source parameters and SSRC grouping XML models; negotiated descriptions available to media backend and bundle routing.

**Evidence / follow-up:** jingle-rtp-description.h/.cpp Source, SourceGroup, source/group parser and serializer, duplicate-source validation. XEP-0339 is a signaling mapping, not a dynamic source-add protocol or RTP mixer. Backend supplies source generation and packet behavior.

### [XEP-0343](https://xmpp.org/extensions/xep-0343.html) — 0.3.1 — complete

DTLS/SCTP map and in-band WebRTC DataChannel association, reliable ordered channel creation/lifecycle. Explicit channel XML round-trips negotiated/ordered flags; optional out-of-band channel establishment and alternative reliability settings are not wired end-to-end.

**Evidence / follow-up:** XEP-0343 the negotiation and channel-signaling sections allows in-band WebRTC Data Channel Protocol negotiation, with no explicit channel element needed unless a particular use requires it. SCTP map streams and explicit negotiated/unreliable channels are optional. #229 fixed explicit-channel XML namespace; the working in-band profile is not incomplete merely because optional parameters are absent. Reviewed source: `jingle-sctp.cpp`, `tests/jingle/sctplifecycle.cpp`, `jingle-ice.cpp`.

### [XEP-0353](https://xmpp.org/extensions/xep-0353.html) — 0.8.0 — partial

JMI:0 propose/ringing/proceed/reject/retract/finish, descriptions, reasons, tie-break and migration codecs. Outgoing JMI serialization does not enforce chat/store; required proposal collision resolution is not implemented in a shared workflow.

**Evidence / follow-up:** XEP-0353 the protocol and business rules require type chat and store, define mandatory simultaneous-proposal tie-break handling and require Carbons/MAM for multi-device delivery. Message::toStanza serializes JMI independently of type/store; a host must fulfill those requirements. This is a JMI integration issue, not an incomplete XEP-0334, 0280 or 0313 implementation. Reviewed source: `xmpp_jinglemessage.cpp`, `types.cpp`.

### [XEP-0358](https://xmpp.org/extensions/xep-0358.html) — 0.4 — complete

Jingle publication and metadata codec, XMPP start URI parser/generator, publication manager/provider lifecycle and generic PubSub integration for available sessions.

**Evidence / follow-up:** jingle-pub.cpp JinglePub::fromXml/toXml/startUri/parseStartUri, PublishedSessionProvider and PublicationManager; Message publication fields in types.cpp and file sharing source types. Provider callback supplies application-owned content/session factory; generic publish/retract/items APIs and cached reconciliation support publication workflow. Host controls what to expose, access and lifetime; no need for file-serving UI.

### [XEP-0371](https://xmpp.org/extensions/xep-0371.html) — 0.3.1 — partial

ice:0 UDP and active/passive ICE-TCP, trickle handling and DTLS/SCTP integration. Simultaneous TCP open and peer-initiated established-session ICE restart remain out of scope.

**Evidence / follow-up:** `jingle-ice.cpp` handles `tcptype` for XEP-0371. The legacy XEP-0176 transport stays UDP-only. `tests/jingle/icetcp.cpp` covers direct connectivity checks, nomination, RFC 4571 framing and UDP preference. TURN over TCP still exposes a UDP relay candidate. A complete peer restart workflow has not been verified.

Direct TCP is enabled for XEP-0371 when local address exposure is permitted. Low-level callers opt in with `Ice176::Tcp`. Passive candidates use an ephemeral listening port. Active candidates advertise port 9 and connect from an ephemeral port. Direct connections require a reachable listener on at least one side.

Temporary port mappings are disabled by default. Before starting a session, use `Jingle::ICE::Manager::setPortMappingEnabled(true)` for UDP and passive TCP, or `setTcpPortMappingEnabled(true)` for TCP alone. The corresponding low-level flags are `Ice176::UdpPortMapping` and `Ice176::TcpPortMapping`. Direct TCP also requires `Ice176::Tcp`. Iris skips VPN addresses and sessions hiding local addresses. QNatPortMapper tries PCP, NAT-PMP and UPnP IGD for private IPv4 addresses on supported gateway interfaces. Lease failure leaves regular ICE candidates available. Local mappings cannot guarantee connectivity through upstream NAT.

### Additional inventory findings

- Do not list ICE-TCP merely because SOCKS5/TURN can use TCP.
- Standard XEP-0338 1.1.1 includes the active BUNDLE addition exchange developed for Iris; older design docs referring to an unpublished proposal are stale. Unbundling accepted content is not standardized by this revision.
- Explicit XEP-0343 channel signaling is separate from working DCEP negotiation. Cover the codec and transport feature propagation with focused tests.
- Extdisco push acknowledgement, origin scoping, per-push state reset and optional credential port were addressed in #228; ordinary service announcements still require an explicit port.
- JMI current wire representation is distinct from the application-level consent policy and from reusable protocol coordination; no generic proposal coordinator claimed.

## Pass 6 — legacy, auxiliary messaging, CAPTCHA, BoB and file sharing

The official XSF reference revisions linked below were checked on 2026-12-12. Distinguish optional capabilities from missing protocol behavior, and retained legacy interoperability from new implementation recommendations.

### [XEP-0020](https://xmpp.org/extensions/xep-0020.html) — 1.6 — deprecated

Legacy Feature Negotiation form/profile for stream-method selection in SI file transfers. No generic feature-negotiation manager for unrelated protocols.

**Evidence / follow-up:** filetransfer.cpp JT_FT and JT_PushFT construct/parse the feature-neg wrapper with XData stream-method options. Generic XData handles form values; no reusable independent negotiation task. Retained compatibility with XEP-0095/0096, superseded for file transfer by Jingle.

### [XEP-0022](https://xmpp.org/extensions/xep-0022.html) — 1.4 — deprecated

Historical offline/delivered/displayed/composing event flags, cancellation and event ID in Message. Application selects notifications and tracks conversation state.

**Evidence / follow-up:** types.cpp Message::addEvent, containsEvent, eventId, toStanza/fromStanza for jabber:x:event; CancelEvent clears other flags. Modern replacements XEP-0085 and XEP-0184 are separately listed.

### [XEP-0033](https://xmpp.org/extensions/xep-0033.html) — 1.2.1 — complete

Message extended addresses including to/cc/bcc, replyto/replyroom/noreply and original-from, JID/URI, node, description, delivery flag and lookup by type. Generic discovery and presence/stanza APIs support application-controlled routing.

**Evidence / follow-up:** types.cpp Address::fromXml/toXml and Message::findAddresses/setAddresses. The required address types are represented, including ofrom added in 1.2.1. The host chooses multicast service and replies; service-side distribution and BCC removal are not Iris responsibilities. Typed Address can also be inserted into a caller-owned presence via Stanza. Parser/serializer should enforce jid/uri/node mutual exclusions, but those validation refinements do not remove existing capabilities.

### [XEP-0070](https://xmpp.org/extensions/xep-0070.html) — 1.0.3 — partial

HTTP authorization confirmation value type and message codec for method, URL and transaction ID. IQ confirmation requests are not dispatched by a reusable receiver; the confirmation/denial workflow is not implemented for both stanza types.

**Evidence / follow-up:** XEP-0070 section 3 requires the client to answer using the stanza type selected by the requesting service (IQ for full JID, message for bare JID). Missing IQ confirmation handling is a concrete receiver-path gap; user consent and HTTP transaction policy are host responsibilities. Reviewed source: `types.cpp`.

### [XEP-0071](https://xmpp.org/extensions/xep-0071.html) — 1.5.4 — deprecated

XHTML-IM message model, language-specific bodies and wrapper serialization/parsing; rich text rendering and safe presentation owned by application. Retained for compatibility.

**Evidence / follow-up:** types.cpp message XHTML-IM parsing/serialization and HTML value model. XEP-0071 deprecated by XSF in 2018. No claim of complete browser/CSS support, and raw XHTML must be treated as untrusted by rendering application.

### [XEP-0082](https://xmpp.org/extensions/xep-0082.html) — 1.1.1 — complete

Qt ISO date/time handling covers seconds, UTC and explicit timezone offsets and supports millisecond fractions. Fractional seconds may be ignored under XEP-0082; extensions with stricter requirements are assessed separately.

**Evidence / follow-up:** XEP-0082 sections 3.1–3.3 define lexical profiles, not a required shared parser API. DateTime requires a timezone; fractions may be ignored unless an extension specifies otherwise. Qt date/time facilities provide the relevant representation and conversions in Iris; ExtDisco offsets and milliseconds are preserved. A consuming extension that emits or accepts inappropriate timestamp forms must be reviewed under that extension. Reviewed source: `types.cpp`, `xmpp_tasks.cpp`, `xmpp_sce.cpp`, `xmpp_externalservicediscovery.cpp`.

### [XEP-0085](https://xmpp.org/extensions/xep-0085.html) — 2.1 — complete

All five chat state wire values and Message getters/setters; disco support can be set by host. Conversation state transitions, timers, notification preference and composing detection belong to the embedding client.

**Evidence / follow-up:** types.cpp ChatState and Message::chatState/setChatState, toStanza/fromStanza for chatstates; Client::setFeatures. Spec defines an interactive conversation state machine but UI activity and conversation boundaries originate in host; the library has all wire primitives needed. No duplicate application timer implementation required.

### [XEP-0091](https://xmpp.org/extensions/xep-0091.html) — 1.4 — deprecated

Legacy jabber:x:delay timestamp parsing and serialization alongside modern XEP-0203. Sender/reason metadata is not retained losslessly.

**Evidence / follow-up:** types.cpp Message timestamp handling and TS2stamp/stamp2TS legacy helpers. The current wire representation emits legacy alongside modern delay for compatibility. XEP-0203 is preferred; shared missing optional metadata tracked in its audit.

### [XEP-0095](https://xmpp.org/extensions/xep-0095.html) — 1.2 — deprecated

Legacy Stream Initiation IQ offer/accept for file-transfer profile; generic SI profile negotiation is not exposed independently.

**Evidence / follow-up:** filetransfer.cpp JT_FT/JT_PushFT and FileTransfer manager; si id/profile and file-transfer payload. The legacy compatibility path is specific to XEP-0096; use Jingle for modern extensible session negotiation.

### [XEP-0096](https://xmpp.org/extensions/xep-0096.html) — 1.3.1 — deprecated

Legacy SI file offer/accept and range support with S5B/IBB negotiation and byte-stream transfer. Optional date/hash metadata is not fully modeled.

**Evidence / follow-up:** filetransfer.cpp FileTransfer/JT_FT/JT_PushFT offer and result parsing, size/name/range and stream-method; legacy stream backends in s5b.cpp and xmpp_ibb.cpp. Does not claim optional MD5/date metadata or generic SI beyond file transfer. XEP-0234 preferred.

### [XEP-0100](https://xmpp.org/extensions/xep-0100.html) — 1.0 — complete

Gateway discovery, legacy registration/unregistration and translated JID lookup through gateway IQ tasks; roster and presence APIs support login/logout and contact workflows. Host supplies gateway credentials and user workflow.

**Evidence / follow-up:** xmpp_features.cpp Features::hasGateway; xmpp_tasks.cpp JT_Gateway::get/set/take, JT_Register/JT_UnRegister and roster/presence tasks. The XEP is an informational client/gateway interaction profile of these generic operations, not a demand for an actual protocol-bridging gateway service in Iris. Registration-form limitations tracked under XEP-0077.

### [XEP-0104](https://xmpp.org/extensions/xep-0104.html) — 0.3.1 — partial

URL-data target URI and lossless HTTP extension XML are preserved. HTTP authentication parameters, cookies and request headers are not interpreted by reusable Iris HTTP-scheme handling.

**Evidence / follow-up:** XEP-0104 defines the HTTP-scheme metadata itself (sections 3–5), including semantics of cookies and headers. Source::rawElement is a lossless escape hatch, not an implementation of these semantics. Host HTTP/network policy is distinct; any required use of URL-data by a different protocol is assessed in that protocol. Reviewed source: `xmpp_file-sharing.cpp`.

### [XEP-0144](https://xmpp.org/extensions/xep-0144.html) — 1.1.1 — partial

Roster exchange add/delete/modify items, JID/name/groups and message codec. IQ roster exchange is not handled by a reusable receiver; outgoing mixed-action stanzas are not prevented.

**Evidence / follow-up:** XEP-0144 sections 3–5 permit IQ or message requests; section 7 explicitly forbids the sender from mixing add/delete/modify in a single stanza. Host controls consent and roster edits; both wire paths and sender rule belong here. Reviewed source: `types.cpp`.

### [XEP-0158](https://xmpp.org/extensions/xep-0158.html) — 1.0.1 — partial

Incoming CAPTCHA forms, media/BoB and IQ submission are supported. The optional challenger role has an exposed implementation but its response validation is a stub (always Unavailable).

**Evidence / follow-up:** XEP-0158 sections 3–4 distinguish challenger and challenged sender. Issuing challenges is optional; responder form processing is available. JT_CaptchaChallenger actually exists but CaptchaChallenge::validateResponse never validates the response. Do not claim that implemented role works; optional challenge types and rendering are not independent mandatory gaps. Reviewed source: `types.cpp`, `xmpp_tasks.cpp`.

### [XEP-0174](https://xmpp.org/extensions/xep-0174.html) — 2.0.1 — complete

DNS-SD discovery and advertisement, peer resolution, TCP XML streams, close/goodbye and Client integration. Explicitly opt-in unauthenticated/plaintext profile; TLS/SASL, optional avatar/capabilities metadata and multi-link aggregation are not provided.

**Evidence / follow-up:** XEP-0174 sections 3–6 and 13.1 allow an explicitly configured unauthenticated/unencrypted channel. LinkLocalService/LinkLocalStream implement the discovery, stream and closure workflow documented in docs/linklocal.md. TXT capability/avatar fields are optional or recommended, not mandatory; the host owns privacy settings, user warning and roster presentation. Do not claim authenticated identities or insecure fallback from a peer requiring TLS. Reviewed source: `docs/linklocal.md`.

### [XEP-0191](https://xmpp.org/extensions/xep-0191.html) — 1.3 — complete

Blocking list query, block/unblock selected JIDs, unblock all, server-origin push handling and acknowledgement. Application maintains local projection and UI.

**Evidence / follow-up:** xmpp_blocking.cpp BlockingTask and BlockingPushTask, origin checks and IQ-result, empty unblock list; tests/message/blocking.cpp. Generic disco determines service support. Matching and enforcement on incoming traffic are server obligations.

### [XEP-0231](https://xmpp.org/extensions/xep-0231.html) — 1.1 — partial

BoB data, known-hash CID verification, IQ retrieval/serving, cache and file-backed publication. Historical sha1 CIDs emitted and sha-1 accepted; valid non-hash CIDs and unsupported-algorithm CIDs are rejected.

**Evidence / follow-up:** XEP-0231 sections 2.4–2.5 recommend hashed CIDs but require only a valid Content-ID; they permit not caching data. Rejecting valid other CIDs is the actual interoperable input gap, not the lack of an optional sender-scoped cache. Reviewed source: `xmpp_bitsofbinary.cpp`, `xmpp_tasks.cpp`, `tests/message/bobeme.cpp`.

### [XEP-0264](https://xmpp.org/extensions/xep-0264.html) — 0.4.2 — complete

Thumbnail URI/media-type/dimension codec, Jingle file metadata and BoB retrieval/publication support. Legacy mime-type attribute accepted; optional single-dimension preservation could be improved.

**Evidence / follow-up:** xmpp_thumbs.h and types.cpp Thumbnail::Thumbnail/toXml; jingle-file.cpp integrates thumbnail metadata. The standard URI, media-type and width/height fields exist; serializer emits dimensions only when both are nonzero. Image generation/rendering is host responsibility; multiple thumbnails and optional RTP placement can use generic description extensions. No image decoder is required.

### [XEP-0363](https://xmpp.org/extensions/xep-0363.html) — 1.2.0 — complete

HTTP upload service discovery, size limit, modern and legacy slot requests, returned GET/PUT URLs, permitted upload headers and optional HTTP PUT with QIODevice. Baseline message purpose is supported; optional profile, ephemeral and permanent purpose selection is absent.

**Evidence / follow-up:** httpfileupload.cpp HttpFileUploadManager, HttpFileUpload and JT_HTTPFileUpload request/response; allowed Authorization/Cookie/Expires headers. XEP-0363 section 5 makes explicit purpose optional and defaults to message, so missing purpose options are documented without making baseline partial. Current request builder has no purpose extension. Service selection/HTTPS flags exist; host should choose an appropriate HTTPS policy; no claim of a storage service.

### [XEP-0367](https://xmpp.org/extensions/xep-0367.html) — 0.3 — complete

attach-to message ID codec and public Message accessor, with independent stanza/origin ID and discovery helpers. Application resolves target ID, history grouping and authorization.

**Evidence / follow-up:** types.cpp Message::attachToId and MESSAGE_ATTACHING_NS, xmpp_file-sharing.cpp; XEP-0367 defines the attachment relationship, not a database or UI. XEP-0447 source attachment is a separate payload and must not be conflated with message attaching.

### [XEP-0372](https://xmpp.org/extensions/xep-0372.html) — 0.5.0 — complete

Reference type (mention/data), URI, anchor and optional begin/end range model, parse/serialize and integration with Message. Host interprets targets and applies text ranges; Unicode code-point conversion can reuse existing fallback range helper.

**Evidence / follow-up:** xmpp_reference.cpp Reference::fromXml/toXml, xmpp_reference.h and types.cpp. All defined reference fields are present. Validation checks paired range bounds and order; negative values other than sentinel and malformed URI could be tightened separately. SIMS-specific omitted outer URI permitted intentionally to preserve XEP-0385 examples.

### [XEP-0385](https://xmpp.org/extensions/xep-0385.html) — 0.2.1 — complete

SIMS:1 media-sharing reference, Jingle file metadata and source URI list; Message integration, fallback indication and generic source retrieval helpers. Application selects source, downloads, verifies and renders media.

**Evidence / follow-up:** xmpp_reference.cpp Reference::fromXml/toXml and MediaSharing, jingle-file.cpp, types.cpp and tests/message/simsfallback.cpp. XEP-0385 uses references to file sources and file-transfer metadata; legacy outer data reference may omit URI. URI list models baseline source alternatives, while arbitrary source extensions may need additional typed representation. The newer SFS protocol is listed separately.

### Additional inventory findings

- Added XEP-0070 HTTP confirmation, XEP-0082 date/time profiles, XEP-0100 gateway interaction and XEP-0264 thumbnails, based on production implementation.
- HTTP Upload 1.2.0 adds optional purposes; baseline messaging upload is complete. Missing profile/ephemeral/permanent support is an extension improvement, not a baseline failure.
- CAPTCHA challenge validation is an explicit stub. #229 addressed the BoB known-hash validation and SHA-1 CID spelling defects; unsupported hash algorithms and other CID forms remain follow-up work.
- XEP-0453 section 4.2 confirms the RDF vocabulary (SupportedXep, xep/status/version/since/note); legal status tokens include complete, partial, planned, deprecated, removed and wontfix. Do not invent unsupported status.
- No implementation claim is inferred from namespace recognition or generic XML APIs alone. Generic operations count as implementation only when the necessary reusable workflow is actually possible.

## Pass 7 — final inventory cross-check

### [XEP-0025](https://xmpp.org/extensions/xep-0025.html) — 1.2 — deprecated

Historical HTTP polling transport, POST framing, session cookie, key sequence, error handling and AdvancedConnector proxy integration. Superseded by BOSH; no modern BOSH support implied.

**Evidence / follow-up:** src/irisnet/noncore/cutestuff/httppoll.cpp/.h HttpPoll and HttpProxyPost; src/xmpp/xmpp-core/connector.cpp AdvancedConnector::Proxy::setHttpPoll and transport selection. XEP-0025 1.2 is obsolete. Retain only for historical compatibility; no current server interoperation or security certification.

### [XEP-0086](https://xmpp.org/extensions/xep-0086.html) — 1.0 — deprecated

Legacy numeric stanza-error mapping to XMPP error type/condition and serialization of compatible numeric code alongside modern error fields.

**Evidence / follow-up:** src/xmpp/xmpp-core/xmpp_stanza.cpp Stanza::Error, Private::errorCodeToTypeCond, originalCode and toXml; xmpp_xmlcommon.cpp. Explicitly implements XEP-0086. Modern RFC 6120 errors remain the primary representation.

### Not implemented / not claimed

The following are noteworthy uncovered protocol families, not an exhaustive list of every XEP unrelated to Iris. No planned or wontfix status is assigned without a maintainer decision.

| Specification | Current inventory finding |
| --- | --- |
| XEP-0012 Last Activity | No `jabber:iq:last` task found. |
| XEP-0050 Ad-Hoc Commands | Feature recognition exists in `xmpp_features.cpp`; no reusable command execution/session task found. |
| XEP-0084 User Avatar | No typed avatar PEP metadata/data protocol support found; generic PubSub and XEP-0153 are separate capabilities. |
| XEP-0106 JID Escaping | No dedicated escape/unescape helper found in the JID implementation. |
| XEP-0114 Jabber Component Protocol | No component handshake/stream profile found. |
| XEP-0124 / XEP-0206 BOSH | Historical HTTP Polling (XEP-0025) is not BOSH; no BOSH stream profile claimed. |
| XEP-0156 Alternative Connection Methods | No host-meta discovery implementation found. |
| XEP-0319 Last User Interaction in Presence | No typed idle:1 presence helper found. Entity Time is XEP-0202. |
| XEP-0352 Client State Indication | No csi:0 stream-state negotiation found. |
| XEP-0373 / XEP-0374 OpenPGP for XMPP | Legacy OpenPGP wire fields and the encryption-method registry do not establish modern OpenPGP support. |
| XEP-0386 / XEP-0388 Bind 2 / SASL2 | No bind2/SASL2 negotiation claimed. |
| XEP-0441 MAM Preferences | No typed preferences task in archive API. |

These are source-search/API findings, not decisions to implement or reject the extensions. Applications can implement additional extensions through generic tasks, stanza subscriptions and PubSub, but that does not automatically establish protocol-specific library support.

### Revision and inventory consistency

Rechecked all previous 103 reference versions against published XSF HTML or the first revision in the corresponding official `xsf/xeps` XML document. No version discrepancies found. XEP-0025 and XEP-0086 were additionally checked against their published documents. All 105 DOAP entries have a unique sorted XEP identifier, a reference revision, a status, and an English implementation note. The audit headings match the DOAP identifier/version/status tuples.

## Audit result and validation

The initial functional inventory review is complete: **105 entries, 56 complete, 37 partial, 12 deprecated**.

- Reference revisions checked against official XSF documents; exact identifier/version/status tuples agree between the DOAP and this audit.
- The final DOAP blob `907946949c56e80bd29240d6dff176f3e61540b8` (54328 bytes) was reconstructed locally and its Git object hash independently matched. ElementTree and RDFLib 7.5.0 parsed the exact XML successfully: 644 RDF triples, 105 unique supported-XEP nodes, one version, status and English note per entry, valid status vocabulary.
- Historical introduction versions (`xmpp:since`) remain intentionally absent until supported by commit/tag evidence. The version property identifies the reviewed specification revision; partial does not assert complete conformance.
- This is a static source/API review, not fresh execution of existing tests, formal conformance certification or an independent cryptographic audit. Published PPA series/architectures and installation smoke testing remain unverified due to restricted network access.

## Release follow-up review (2026-12-20)

Rechecked the 37 partial entries against the released source tags `v1.6.8` (f15ef5d9) and `v1.6.9` (1c08d7e0), comparing the original inventory merge (887acacd, #225) with both tags. #228 and #229 fixed defects originally recorded in this inventory; the protocol fixes are already present in v1.6.7 (01fc5def). #233 changed the roster delimiter workflow but did not add a generic Private XML task. No other protocol changes in the release delta remove the documented missing capabilities.

- Reconciled XEP-0030, 0068, 0082, 0115, 0198, 0215, 0231, 0343 and 0380 with source and the existing regression tests. Relevant test targets: own_resource_caps_test, core_protocol_errors_test, jingle_extdiscoaddress_test, message_bobeme_test, and SCTP lifecycle. No new C++ tests run in this documentation-only pass.
- The other 28 partial entries (0004, 0045, 0049, 0060, 0066, 0070, 0077, 0104, 0144, 0153, 0158, 0166, 0167, 0174, 0176, 0199, 0203, 0249, 0284, 0297, 0313, 0353, 0371, 0384, 0393, 0402, 0414, 0424) retain the original API/implementation gaps. Checked the prior evidence and relevant source changes; this is not a new exhaustive XEP conformance audit.
- That release-delta pass retained the previous statuses pending the normative review below; it is superseded by the following status reassessment.

## Normative status review (2026-12-20)

Reassessed all 37 previously partial entries against their own published XEPs and the v1.6.9 source. The updated headings and DOAP describe the implemented library role/profile, not every optional capability of a client or server. In particular, an optional field on the wire does not excuse discarding a valid value if its semantics are necessary to complete the implemented workflow (e.g. a supplied direct-invitation password).

**Updated result: 105 entries, 67 complete, 26 partial, 12 deprecated.**

Promoted to complete: XEP-0082, XEP-0166, XEP-0167, XEP-0174, XEP-0198, XEP-0199, XEP-0203, XEP-0313, XEP-0343, XEP-0414, XEP-0424. See the individual entries for the normative rationale and remaining optional limitations. The 26 retained partial entries have scope/role-specific gaps or missing behavior on valid input; a missing convenience API alone is not a normative deficiency.

Cross-extension attribution: XEP-0077 owns registration redirect processing using OOB; XEP-0249 owns direct invitations, not XEP-0045; XEP-0353 owns use of message hints, Carbons and MAM as required by its workflow; XEP-0384 owns recipient-list acquisition/use in its encryption workflow, whereas general MUC affiliation queries belong to XEP-0045; XEP-0402 owns the choice and configuration of its PubSub bookmark backend; timestamp and hash policy required by a consuming XEP is reviewed in that XEP rather than XEP-0082 or XEP-0414.

This is a static review, not a new execution of protocol conformance or integration tests.

## Suggested implementation follow-up

Priorities are provisional and should be confirmed with focused regression tests before changing behavior.

| Batch | Candidate work |
| --- | --- |
| Protocol correctness | XEP-0068 typeless FORM_TYPE; XEP-0115 UTF-8 octet ordering (#238); XEP-0144 mixed actions and IQ receiver; XEP-0153 presence states; XEP-0215 valid portless service entries; XEP-0231 other valid CID forms; XEP-0380 feature advertisement. |
| Further protocol roles | XEP-0004 result tables; XEP-0030 items response; XEP-0045 administration/affiliation queries; XEP-0049 generic private storage; XEP-0060 subscriber/owner operations; XEP-0066 presence/IQ OOB; XEP-0070 IQ confirmation; XEP-0077 redirect handling; XEP-0158 challenger validation. |
| Consumer workflows | XEP-0104 HTTP metadata semantics; XEP-0249 password and invitation metadata; XEP-0384 incoming opt-out and confirmation gate (and separately prekey rotation); XEP-0402 native bookmark selection/configuration. |
| Jingle / other | XEP-0176/0371 peer ICE restart; XEP-0353 required chat/store and tie-break; XEP-0284 multi-user session; XEP-0393 styling grammar. |
| Optional enhancements, not partial-status blockers | XEP-0198 echoed previd validation/max tracking; XEP-0199 outgoing ping task; XEP-0203 optional metadata; XEP-0313 optional client filters/metadata; XEP-0343 negotiated/unreliable channels; XEP-0424 reason/tombstone metadata; XEP-0166 security-info extension dispatch; XEP-0167 SDES/live codec changes. |

Optional improvements, such as XEP-0363 upload purposes, remain separate from required baseline support. Do not add per-reaction namespace checks merely to broaden validation (maintainer decision for XEP-0444). The audit records evidence and limitations; implementation and regression tests belong in separate changes.

## Forwarding reassessment after #275

XEP-0297 moved from partial to complete for the client message profile. Earlier totals describe their audited revisions.
