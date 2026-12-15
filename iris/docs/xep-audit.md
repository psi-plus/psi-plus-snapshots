# XEP implementation audit

Reviewed baseline: `aba03852829870fef8654793c5ba894832ff05b6` (master).
The DOAP is a library capability inventory, not Psi's client compliance list.

## Method

- Read the official XEP revision, including wire elements, business rules and revision changes; compare with implementation and public APIs, not just namespace strings.
- `complete`: all necessary library-side codecs, protocol behavior and reusable helpers are present. Caller-owned UI, history, contact/conversation policy, network/media backends and service-side duties are not failures of the library.
- `partial`: name missing protocol capabilities or reusable helpers. Optional limitations do not automatically make an implementation partial.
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

Supports the unstyled opt-out element. No reusable parser for message styling blocks/spans in Iris; rendering belongs to the application.

**Evidence / follow-up:** types.cpp stylingDisabled; tests/message/styling.cpp. The marker alone does not implement the text syntax. A headless parser/tokenizer could provide reusable styling semantics without rendering.

### [XEP-0424](https://xmpp.org/extensions/xep-0424.html) — 0.6.0 — partial

Retraction action ID and store hint supported. Missing typed ordinary retraction reason and non-moderated tombstone fields (ID, timestamp and reason). History updates and age policy belong to the application.

**Evidence / follow-up:** types.cpp setRetraction/toStanza/fromStanza and moderatedRetraction path. Revision 0.6.0 (2026-11-12) includes reason handling; ordinary action only stores ID. Optional tombstone generation is a service responsibility, but consuming archived tombstones is relevant for Iris clients. Add typed ordinary metadata and roundtrip tests.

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

All form and field types, field validation, options and media fields are supported. Multi-item results are read-only; reported field types and multiple values in result cells are lost, and reported/item serialization is missing.

**Evidence / follow-up:** xmpp_xdata.h/.cpp: XData::Field supports the ten field types, required/optional values and basic validation. ReportField only retains label/name; ReportItem is QMap<QString, QString>; fromXml uses one subTagText value per cell. toXml emits fields but not reported/item. Add a lossless result-table model and output support. Presentation and workflow remain caller-owned.

### [XEP-0030](https://xmpp.org/extensions/xep-0030.html) — 2.5.0 — partial

Disco info/items requests, item publication, identities, features, extended forms and capability-node info responses. Explicit node requests cannot reuse a different cached node. No reusable responder for disco#items (including an empty result).

**Evidence / follow-up:** xmpp_discoinfotask.cpp, xmpp_tasks.cpp and client.cpp; live Prosody disco-caps case checks a missing node with a populated cache. The application owns the contents of its advertised nodes.

### [XEP-0049](https://xmpp.org/extensions/xep-0049.html) — 1.2 — partial

Private XML storage used for legacy bookmarks and roster group delimiters. Missing public generic get/set task for arbitrary application XML namespaces.

**Evidence / follow-up:** xmpp_bookmarkmanager.cpp private XML task is internal; xmpp_tasks.cpp roster delimiter methods hard-code their payload. Generic Task permits manual IQ construction but does not provide a reusable private storage abstraction. Extract a generic task rather than duplicating these two implementations.

### [XEP-0055](https://xmpp.org/extensions/xep-0055.html) — 1.3 — complete

Legacy search field requests/submission and results, plus extended XData search forms. Caller supplies search criteria and consumes results; multi-valued XData result cells have the generic XEP-0004 limitation.

**Evidence / follow-up:** xmpp_tasks.cpp JT_Search::get/set/take, Form and SearchResult. Both legacy and extended search forms are available. The XData result representation limitation is tracked under XEP-0004.

### [XEP-0066](https://xmpp.org/extensions/xep-0066.html) — 1.6 — partial

Message OOB URLs and descriptions supported; no typed jabber:iq:oob request/response task.

**Evidence / follow-up:** types.cpp Message::urlList and message serialization; tests/message/simsfallback.cpp. The separate IQ interaction has not been implemented in the Iris reusable API. File retrieval and user consent are application policy.

### [XEP-0068](https://xmpp.org/extensions/xep-0068.html) — 1.3.0 — partial

Standardized FORM_TYPE and field-name/value representation. Missing validation of repeated or malformed FORM_TYPE fields before interpreting a form.

**Evidence / follow-up:** xmpp_xdata.cpp setFields/fromXml/toXml, registrarType(), findField(). Parser retains the first value of a hidden FORM_TYPE but does not reject duplicate FORM_TYPE fields or multiple conflicting values. Caller selects the actual registered form schema. This is a library validation gap, not a missing registry of every application field.

### [XEP-0077](https://xmpp.org/extensions/xep-0077.html) — 2.4 — partial

Account registration, legacy and XData form submission, password change, removal and registered flag. No typed registration stream-feature detection or out-of-band registration redirect parsing.

**Evidence / follow-up:** xmpp_tasks.cpp JT_Register/JT_UnRegister support standard operations, legacy key, XData and embedded BoB. JT_Register::take has no jabber:x:oob branch; stream feature parsing in protocol.cpp has no registration feature branch. Generic raw feature/XML handling is not a dedicated registration helper.

### [XEP-0078](https://xmpp.org/extensions/xep-0078.html) — 2.5 — deprecated

Legacy non-SASL authentication retained for compatibility with historical servers; superseded by RFC 6120 SASL.

**Evidence / follow-up:** protocol.cpp legacy jabber:iq:auth flow and stream.cpp authentication. Not recommended for new integrations; no claim of modern authentication security for this obsolete extension.

### [XEP-0092](https://xmpp.org/extensions/xep-0092.html) — 1.1 — complete

Software version queries and replies with application-provided name, version and OS information.

**Evidence / follow-up:** xmpp_tasks.cpp JT_ClientVersion and JT_ServInfo; client.cpp version/name/OS getters and setters. No application UI needed.

### [XEP-0115](https://xmpp.org/extensions/xep-0115.html) — 1.6.0 — partial

Capabilities advertisement, discovery, verification and shared cache implemented. Duplicate wire features, duplicate identities and conflicting FORM_TYPE values are rejected; outgoing identity language uses xml:lang with legacy read compatibility.

**Evidence / follow-up:** xmpp_discoitem.cpp and xmpp_caps.cpp; tests/jingle/ownresourcecaps.cpp includes official simple and extended vectors, invalid forms and duplicate cases. Live stanza-prosody checks language and node handling. Review remaining collation/form edge cases before claiming full verification coverage.

### [XEP-0128](https://xmpp.org/extensions/xep-0128.html) — 1.0.1 — complete

Extended disco info forms can be parsed, generated and accessed by registered FORM_TYPE. Applications provide application-specific form data.

**Evidence / follow-up:** xmpp_discoitem.cpp fromDiscoInfoResult/toDiscoInfoResult, registeredExtension, XData registrarType and form APIs. Generic form limitations tracked under XEP-0004/0068.

### [XEP-0138](https://xmpp.org/extensions/xep-0138.html) — 2.1 — deprecated

Legacy zlib stream-compression negotiation and codec retained; XEP is obsolete and not recommended for new deployments.

**Evidence / follow-up:** xmpp-core/protocol.cpp compression feature/negotiation, stream.cpp, compressionhandler.cpp and zlib compressor/decompressor. Zlib is the mandatory algorithm; optional algorithms not required. Legacy status does not mean removed.

### [XEP-0198](https://xmpp.org/extensions/xep-0198.html) — 1.6.3 — partial

SM v3 enable/ack/resume, queue, replay and resumption location implemented. Acknowledgements are range-checked modulo 2^32 before queue mutation; rejected enable continues without SM and failed resume accounts for optional h. SASL2/BIND2 inline SM and resumption lifetime policy remain outside the current implementation.

**Evidence / follow-up:** xmpp-core/sm.cpp, protocol.cpp and stream.cpp; deterministic queue and protocol negotiation tests in tests/jingle/coreprotocolerrors.cpp. Preserve host reconnect policy; live resume and resumption lifetime still need validation. Inline SM depends on SASL2/BIND2.

### [XEP-0199](https://xmpp.org/extensions/xep-0199.html) — 2.0.1 — partial

Incoming ping responder and advertised support. No reusable outgoing XMPP ping task found; whitespace keepalive and SM acknowledgements are not XEP-0199 pings.

**Evidence / follow-up:** xmpp_tasks.cpp JT_PongServer::take and client.cpp feature advertisement. Repository search for urn:xmpp:ping returned these two production references only. Application can construct an IQ manually; add a reusable request task with result/error handling. Peer selection and ping schedule remain caller-owned.

### [XEP-0202](https://xmpp.org/extensions/xep-0202.html) — 2.0 — complete

Entity Time request and response, UTC and timezone-offset conversion.

**Evidence / follow-up:** xmpp_tasks.cpp JT_EntityTime::get/take and JT_ServInfo::take; client.cpp advertises urn:xmpp:time. Corrects erroneous prior mapping to XEP-0319 (Last User Interaction in Presence).

### [XEP-0203](https://xmpp.org/extensions/xep-0203.html) — 2.0 — partial

Modern delay timestamps in message/presence and forwarding; legacy timestamp compatibility. No complete typed delayed-delivery metadata preserving optional sender and reason.

**Evidence / follow-up:** types.cpp Message timestamp serializer emits stamp only and legacy delay, xmpp_tasks.cpp presence timestamps, xmpp_forwarding.cpp forwarded timestamps. Caller owns display and trust policy; an independent metadata object could preserve from and reason where present. Timestamp use itself is implemented.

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

Room discovery, join/leave, password/history requests, nickname/status changes, presence reconciliation, mediated invitations and declines, role/affiliation/status metadata and encrypted echo handling. Missing generic room administration/owner IQ tasks (configuration, role/affiliation management and destruction), and direct-invitation fields tracked under XEP-0249.

**Evidence / follow-up:** Client::groupChat* and MucManager lifecycle; JT_Presence and JT_PushPresence in xmpp_tasks.cpp; Message/MUCInvite/MUCDecline/MUCItem/MUCDestroy in types.cpp; generic disco and XData APIs. No muc#admin or muc#owner IQ task in inspected Iris client facade/tasks. Application chooses room settings, permissions and presentation; the missing request/response codecs are reusable protocol functionality, not UI. Audit revision 1.35.6; do not confuse service obligations with client requirements.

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

Item retrieval, publish with options, retract, node creation/configuration and notifications. Missing reusable subscribe/unsubscribe, subscription/affiliation listing and management, node deletion/purge and authorization workflows, generic RSM item paging and typed publisher metadata.

**Evidence / follow-up:** xmpp_pubsub.h/.cpp lists PubSubItemsTask, PublishTask, RetractTask, CreateTask, ConfigureTask, NodeConfigTask. PubSubItem retains ID and payload only; PubSubEvent preserves raw event XML, including subscription/configuration/collection forms. Generic disco supports discovering nodes. Do not require server-side PubSub implementation. Distinguish optional service features from client-side APIs that are not available. Add operations when consumers need them, sharing the existing Task and XData infrastructure.

### [XEP-0153](https://xmpp.org/extensions/xep-0153.html) — 1.1.1 — partial

vCard photo retrieval and SHA-1 hash helpers, presence hash/no-avatar indication. Cannot distinguish an absent update extension from the empty update extension (hash unknown/not ready); no explicit reset-only presence API.

**Evidence / follow-up:** JT_Presence::pres and JT_PushPresence in xmpp_tasks.cpp, Status::photoHash in types.cpp, JT_VCard and Hash. Outgoing optional hash produces an update with photo; nullopt omits the extension. Incoming empty x without photo and absent x both leave the optional unset. XEP distinguishes these states for multi-resource synchronization. Caller owns cache and image restrictions; adding a tri-state announcement model would cover the missing wire state.

### [XEP-0163](https://xmpp.org/extensions/xep-0163.html) — 1.2.2 — complete

PEP publication, retrieval and event delivery via generic PubSubManager, discovery of PEP services, caps-based notification interests via application-provided features. No server-side PEP service claimed.

**Evidence / follow-up:** xmpp_pubsub.h/.cpp, xmpp_caps.cpp, Client::setFeatures and disco generation, server feature detection used in BookmarksManager and OMEMO. PEP uses existing PubSub operations and presence-driven implicit subscriptions; explicit PubSub subscription helpers are separately missing under XEP-0060. Application selects nodes and maintains their local state.

### [XEP-0172](https://xmpp.org/extensions/xep-0172.html) — 1.1 — complete

Nickname fields in messages and presence subscription requests; application owns nickname choice and presentation.

**Evidence / follow-up:** Message nick codec in types.cpp; JT_Presence::sub and subscription presence parser in xmpp_tasks.cpp. Generic PubSub supports historical PEP use if desired; no dedicated UI or nickname registry required.

### [XEP-0223](https://xmpp.org/extensions/xep-0223.html) — 1.1.1 — complete

Generic publish-options, node configuration, retrieval and event handling support the persistent private storage profile; used with whitelist/persist_items for native bookmarks and displayed synchronization.

**Evidence / follow-up:** xmpp_pubsub.h/.cpp supports arbitrary publish options, configuration and items; NativeBookmark::privatePublishOptions and MessageDisplayedSync::publishOptions provide concrete profiles. Callers check publish-options support and choose private node/payload. This is an informational profile of existing operations, not a new wire protocol.

### [XEP-0249](https://xmpp.org/extensions/xep-0249.html) — 1.2 — partial

Direct invitation room JID is parsed and serialized. Optional password, reason, continue and thread attributes have no direct invitation model and are lost.

**Evidence / follow-up:** types.cpp Message::invite stores only the jid attribute of jabber:x:conference in both directions. Mediated MUCInvite/mucPassword are separate representations and do not cover these direct invitation attributes. Add a typed direct invitation model; acceptance/decline and joining remain caller policy.

### [XEP-0280](https://xmpp.org/extensions/xep-0280.html) — 1.0.1 — complete

Carbons v2 enable/disable, own-account envelope checks, sent/received forwarding, private marker and integration with message/encryption processing. Application chooses whether to enable and merges conversation history.

**Evidence / follow-up:** xmpp_carbons.cpp CarbonsManager, JT_MessageCarbons, isOwnCarbon and forwardedMessage; types.cpp private marker; xmpp_forwarding.cpp nested processing; tests/message/carbons.cpp. Supports the required client role; server eligibility rules remain server-owned. Reconnect policy and local duplicate suppression belong to embedding client.

### [XEP-0292](https://xmpp.org/extensions/xep-0292.html) — 0.12.2 — complete

vCard4 XML value model, serialization, legacy conversion and generic PEP publication/retrieval/event APIs. Application selects self/contact node, notification interests, access options and local storage. Explicit PubSub subscriptions are not exposed (see XEP-0060).

**Evidence / follow-up:** xmpp_vcard4.h/.cpp implements RFC6350/6351 data model, legacy conversion and XML; generic PubSubManager::items/publish and eventReceived plus Client::setFeatures permit self and contact vCard workflows and implicit notifications. Explicit subscription is an alternative, not necessary to perform required workflows. Scope is XMPP protocol use, not claim of exhaustive RFC6350 property/parameter conformance. No dedicated vCard4 manager required by this criterion.

### [XEP-0297](https://xmpp.org/extensions/xep-0297.html) — 1.0 — partial

Forwarding codec and dispatch for messages with timestamps; no typed forwarding of IQ or presence stanzas.

**Evidence / follow-up:** xmpp_forwarding.h/.cpp Forwarding stores Message and QDateTime, fromXml only handles message/delay, toXml uses Message::toStanza. XEP schema allows all three stanza kinds. Generic Stanza is available but no generic forwarded-stanza representation; delay sender/reason limitations tracked under XEP-0203.

### [XEP-0313](https://xmpp.org/extensions/xep-0313.html) — 1.1.3 — partial

MAM v2 archive queries, date/JID/ID bounds, RSM paging, flipped pages, include-groupchat, stable/complete metadata and full-text extension. Missing explicit ids-list queries and archive start/end metadata task; archive query-form discovery not exposed.

**Evidence / follow-up:** xmpp_mamtask.h/.cpp MAMTask::get/getAtIndex/getBeforePage/getAfterPage, archive feature gating, resultReceived, stable/complete handling, xmpp_mammanager.cpp. before-id/after-id and RSM cursor filters are not equivalent to ids selection. XEP-0313 section 7 includes ids and metadata in extended support. Preferences belong to XEP-0441, not this revision; no deficiency assigned here for preferences. Storage, merging and local history remain application concerns.

### [XEP-0359](https://xmpp.org/extensions/xep-0359.html) — 0.7.0 — complete

Origin IDs and multiple assigning-entity stanza IDs, per-issuer lookup, invalid/duplicate issuer handling; generic caps/disco and archive provenance expose data needed for trust decisions.

**Evidence / follow-up:** types.cpp Message::setOriginId, addStanzaId, stanzaId(by), toStanza/fromStanza; tests/message/stanzaids.cpp; MAM and MUC paths. Origin ID stays distinct from envelope ID. Application must not trust IDs merely because parsed, and must validate issuer capabilities and conversation provenance. Library can generate IDs via existing stanza utilities; history key selection is caller-owned.

### [XEP-0402](https://xmpp.org/extensions/xep-0402.html) — 1.2.0 — partial

Native item codec, opaque extensions, PEP fetch/publish/retract, push reconciliation and Private XML fallback. Native manager requires #compat and publish-options, excluding native-only servers and servers requiring explicit private node configuration; no compat-pep backend selection.

**Evidence / follow-up:** xmpp_bookmarks.cpp NativeBookmark codec/options; xmpp_bookmarkmanager.cpp nativeCandidate() requires server hasPEP, account #compat and publish-options. XEP-0402 sections 5.3/6 make #compat an optional server unification feature, not a prerequisite to native bookmarks. Section 8 permits configuring the node before use when publish-options is absent. Generic PubSub config APIs already exist. Preserve deliberate legacy migration safety; document current restricted manager and consider explicit native-only policy rather than blindly changing fallback. Autojoin/UI are not gaps.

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

EME markers for OMEMO and legacy OpenPGP and incoming encryption metadata. Generic Task helper recognizes OMEMO 1/2 and preserves optional nonempty names for unknown methods. No common outbound codec or default EME feature advertisement.

**Evidence / follow-up:** xmpp_task.cpp, xmpp_forwarding.cpp, types.cpp, xmpp_omemo.cpp and mucmanager.cpp. tests/message/bobeme.cpp checks method labels. No cryptographic behavior changed.

### [XEP-0384](https://xmpp.org/extensions/xep-0384.html) — 0.9.1 — partial

OMEMO 2 (0.9.1 wire profile with signed device labels) and historical legacy 0.3.0 (eu.siacs.conversations.axolotl) for 1:1 chats and key transport. OMEMO 2 supports SCE and MUC encryption, PEP lifecycle, recovery, archive/carbon integration and trust/storage APIs. Missing typed opt-out signaling/notification and automatic signed prekey rotation. MUC member/admin/owner lists must be supplied by the host; Iris lacks the reusable affiliation query tasks (XEP-0045). No OMEMO 1 profile claimed.

**Evidence / follow-up:** Published XEP-0384 0.9.1, dated 2026-04-06, and archived 0.3.0, dated 2018-07-31 (https://xmpp.org/extensions/attic/xep-0384-0.3.0.html). See docs/omemo.md, xmpp_omemo.h/.cpp, xmpp_omemostorage.h/.cpp, encryption trust/session framework, MucManager, tests/message OMEMO and Jingle integration. Modern code signs/verifies labels (0.9.0), uses positive device/key IDs and separate device/bundle PEP nodes, supports prekey replenishment, key exchange acknowledgements and heartbeat, manual recovery and trust decisions via host. Section 4.2 recommends periodic signed-prekey rotation and delayed retirement: ensureSignedPreKey returns immediately while the latest key exists; no age-based rotation found. Section 5.7 opt-out is an encrypted SCE extension; generic SCE can carry it but no typed codec/event or dedicated transition helper found. The host must own consent and plaintext policy, not Iris UI. Section 5.8 requires affiliation lists including offline members; the encryption engine accepts real recipient JIDs rather than inferring from online presence, which is appropriate, but generic affiliation-list tasks are missing in the library. Legacy profile uses the original namespace, per-device bundle node, historical payload and key-only packets; separate modern and legacy sessions, shared identity/trust infrastructure. No legacy MUC or OMEMO 1 namespace support is claimed. Optional IRIS_ENABLE_OMEMO requires libomemo-c/QCA; provider availability is not an implementation gap. Legacy 0.3.0 is recorded in the note rather than duplicating a single XEP URI in the inventory. This static review is not an independent crypto or interoperability certification.

### [XEP-0391](https://xmpp.org/extensions/xep-0391.html) — 0.1.2 — complete

Generic JET content security negotiation, provider registry, AES-GCM stream wrapper, authentication/failure propagation and file offer/request with known-length ranges using fresh secrets. Requires exact plaintext length; indefinite-length streams are not supported. Transport replacement cannot reuse an existing protected stream secret.

**Evidence / follow-up:** XEP-0391 sections 3–7; jingle-jet.cpp, jingle-jet_p.h, JET stream/connection classes, jingle-ft.cpp and docs/jingle-e2e.md. Both cipher profiles are provided by the JET infrastructure; registered key-delivery providers select the supported one. Content owns its protection, selects provider asynchronously, and fails closed after protection is selected. The documented range support includes offset-to-end with known size, each new content uses fresh keys. Automatic resume policy and file scheduling are caller concerns; unsupported indefinite-length streams are documented separately. Reusing a transport secret on another encrypted stream is deliberately prohibited. Do not claim the non-standard OMEMO 2 mapping is part of this XEP.

### [XEP-0396](https://xmpp.org/extensions/xep-0396.html) — 0.2.0 — complete

Published legacy OMEMO key-transport mapping with AES-128-GCM and discovery, when the legacy profile and provider are available. Also implements an experimental Iris OMEMO 2 SCE/AES-256-GCM mapping; the latter is not standardized by XEP-0396 0.2.0.

**Evidence / follow-up:** XEP-0396 sections 2–5 specify the historical OMEMO key-only message and cipher limitation. jingle-jet-omemo.cpp JetOmemo::encryptSecret/decryptSecret and OmemoEncryption::encryptElement/decryptElement; docs/jingle-e2e.md and docs/xsf-proposals/xep-0396-jet-omemo2.md. Code distinguishes legacy 16-byte transport key and modern 32-byte key. Note the common discovery feature is advertised when either mapping is available; a modern-only runtime therefore does not necessarily implement the legacy mapping. Consider distinct discovery of the experimental mapping as standards work progresses; no assertion that the XSF has adopted the proposal.

### [XEP-0414](https://xmpp.org/extensions/xep-0414.html) — 0.4.0 — partial

All mandatory SHA-256, SHA3-256 and BLAKE2b-512 algorithms and all recommended optional modern algorithms are available via Hash. Legacy SHA-1 remains for compatibility; generic fastestHash prioritizes speed and can select SHA-1 before modern SHA-2/SHA-3 algorithms. No distinct security-preferred hash selector.

**Evidence / follow-up:** XEP-0414 section 5 and use-case guidance on selecting hashes for verification. xmpp_hash.h/.cpp implements all required algorithms and advertises supported names; Hash::fastestHash follows hashTypes order and is not a security ranking. Existing XEPs requiring SHA-1 retain their historical behavior. A security-preferred selection helper would make the recommendation reusable without changing performance-specific selection. The informational XEP is relevant to Iris and was absent from the initial inventory.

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

### [XEP-0166](https://xmpp.org/extensions/xep-0166.html) — 1.1.2 — partial

Generic Jingle session and content state machines, application/transport registry, session/content/transport negotiation, error and tie-break handling. Generic security-info action dispatch is not implemented.

**Evidence / follow-up:** jingle-session.cpp handles SessionInitiate/Accept/Terminate/Info, ContentAdd/Accept/Modify/Reject/Remove, DescriptionInfo and TransportInfo/Replace/Accept/Reject, with staged updates, per-content identity and tie-break transactions. The Action::SecurityInfo branch breaks without dispatch; docs/jingle.md also notes populateOutgoing hook is not invoked by core. XEP-0166 defines security-info as an extensibility action; current DTLS/JET profiles carry their security signaling elsewhere, so their support does not prove generic security-info support. Host chooses recipient, consent and providers.

### [XEP-0167](https://xmpp.org/extensions/xep-0167.html) — 1.2.3 — partial

RTP audio/video descriptions, initial offer/answer, payload negotiation, direction changes, advisory description-info, session-info notifications and packet/media-provider interfaces. No complete dynamic codec/track renegotiation or generic SDES-SRTP negotiation; active RTP transport replacement is restricted.

**Evidence / follow-up:** jingle-rtp-description.h/.cpp, jingle-rtp-negotiation.cpp, jingle-rtp.cpp, jingle-rtp-info.*, jingle-rtp-directions.*, docs/jingle-rtp-design.md. Pad handles ringing/active/hold/unhold/mute/unmute; incoming direction updates use negotiated senders. Backend supplies codec/device and RTP/SRTP behavior, including RFC4733 DTMF if supported; that alone does not make Iris partial. However, description-info is advisory and cannot fully renegotiate codecs; the current secure packet path requires authenticated RTP mux and does not expose a general SDES crypto offer/answer API. XEP-0167 sections 7–9. RTP replacement is explicitly disabled from Connecting onward. Separate missing signaling from backend capabilities.

### [XEP-0176](https://xmpp.org/extensions/xep-0176.html) — 1.1.1 — partial

Standard ice-udp:1 wire codec and shared ICE agent for UDP candidates, STUN/TURN connectivity, nomination and transport-info updates. Full active-session ICE restart/recovery is not established; active RTP replacement is restricted.

**Evidence / follow-up:** jingle-ice-udp.h/.cpp UdpTransportCodec, conversion to internal ice:0, jingle-ice.cpp and existing ICE agent. Candidate and remote-candidate fields, credentials, generation and transport-info are represented. XEP-0176 section 5.9 describes restart with new generation and credentials. docs/jingle-rtp-design.md explicitly restricts active RTP transport replacement and group restart; no complete independent in-place ICE restart workflow was established in inspected code. Avoid equating a new transport generation with in-place restart. Raw UDP fallback is a separate XEP-0177 and not required for baseline support.

### [XEP-0215](https://xmpp.org/extensions/xep-0215.html) — 1.0.0 — partial

Extdisco v2 service and credential queries, type filtering, service cache and push parsing. Trusted server pushes are independently processed and acknowledged, credential replies may omit port and expiry keeps timezone/precision.

**Evidence / follow-up:** xmpp_externalservicediscovery.cpp and tests/jingle/extdiscoaddress.cpp, #228. Existing normal service port and cache policy preserved; live STUN/TURN discovery still needs external validation.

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

One-to-one shared XML editing with Jingle host negotiation, document snapshots, record edits, ordering/conflict resolution and permissions. Multi-party session joining/host coordination is not implemented.

**Evidence / follow-up:** jingle-sxe.cpp SXE::Transport and Application, Document API, state-offer and document-begin/end snapshot handling; docs/jingle.md and docs/jingle-sxe.md describe the one-to-one limit. XEP-0284 defines multi-endpoint collaboration; generalized session membership/host coordination is missing at the library boundary. SVG whiteboard rendering belongs to the host; the SVG Jingle description and OMEMO transport protection are extension profiles, not claims of standard XEP-0284 features.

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

### [XEP-0343](https://xmpp.org/extensions/xep-0343.html) — 0.3.1 — partial

DTLS/SCTP mapping and in-band WebRTC DataChannel association, reliable ordered channel creation and lifecycle. Explicit channel serialization now uses the same namespace as parsing; sctpmap streams and requested reliability configuration remain incomplete.

**Evidence / follow-up:** jingle-sctp.cpp MapElement and ChannelElement; tests/jingle/sctplifecycle.cpp adds namespace/field roundtrip. jingle-ice.cpp addDataChannel still uses reliable ordered deferred channels; optional explicit negotiated/unreliable behavior is separate.

### [XEP-0353](https://xmpp.org/extensions/xep-0353.html) — 0.8.0 — partial

JMI:0 propose/ringing/proceed/reject/retract/finish codec, typed application description callbacks, reason, tie-break and migration extensions. Missing reusable JMI proposal lifecycle/tie-break coordinator and outgoing message helper enforcing chat/store and response routing.

**Evidence / follow-up:** xmpp_jinglemessage.cpp and types.cpp Message::jingleMessageInitiation, app-manager proposal parser/serializer. All current action elements are represented. XEP-0353 version 0.8.0 (2026-02-19) changes response/finish routing to full JID; Message supports all necessary addressing, and caller must choose recipient. Current Message serializer only appends element; caller must set chat and store explicitly. Generic Message and Carbons/MAM are sufficient for manual composition, but simultaneous proposal resolution and multi-resource lifecycle are reusable protocol state currently left entirely to host. Consent and UI remain host-owned. No claim of a separate automatic manager.

### [XEP-0358](https://xmpp.org/extensions/xep-0358.html) — 0.4 — complete

Jingle publication and metadata codec, XMPP start URI parser/generator, publication manager/provider lifecycle and generic PubSub integration for available sessions.

**Evidence / follow-up:** jingle-pub.cpp JinglePub::fromXml/toXml/startUri/parseStartUri, PublishedSessionProvider and PublicationManager; Message publication fields in types.cpp and file sharing source types. Provider callback supplies application-owned content/session factory; generic publish/retract/items APIs and cached reconciliation support publication workflow. Host controls what to expose, access and lifetime; no need for file-serving UI.

### [XEP-0371](https://xmpp.org/extensions/xep-0371.html) — 0.3.1 — partial

ice:0 transport and UDP candidate negotiation, trickle ICE, DTLS/SCTP integration. ICE-TCP candidate type signaling and connection establishment are not implemented; active-session restart/recovery restrictions remain.

**Evidence / follow-up:** jingle-ice.cpp candidate parser/serializer has explicit TODO tcptype; candidateToElement never emits tcptype. XEP-0371 expands ICE-UDP with TCP candidates and tcptype active/passive/so (section 5.3). UDP-oriented ICE implementation and standard ice-udp adapter do not establish end-to-end ICE-TCP support. Trickle ICE and UDP path are present. Keep ICE-TCP separate from TURN over TCP/TLS, which is a different relay transport property.

### Additional inventory findings

- Do not list ICE-TCP merely because SOCKS5/TURN can use TCP.
- Standard XEP-0338 1.1.1 includes the active BUNDLE addition exchange developed for Iris; older design docs referring to an unpublished proposal are stale. Unbundling accepted content is not standardized by this revision.
- Explicit XEP-0343 channel signaling is separate from working DCEP negotiation. Cover the codec and transport feature propagation with focused tests.
- The extdisco push acknowledgement, origin scoping, per-push state reset and optional credential port are concrete follow-up issues.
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

HTTP authorization confirmation value type and Message request codec (method, URL, transaction ID). No typed IQ confirmation request/response workflow or shared success/denial task.

**Evidence / follow-up:** types.cpp HttpAuthRequest::fromXml/toXml and Message::httpAuthRequest; denyError helper. XEP-0070 section 4.5/4.6 includes both IQ and message flows; generic Task can construct IQ manually, but no dedicated IQ lifecycle was found. Caller obtains user consent and compares the request with the originating HTTP transaction. HTTP server and UI are outside Iris.

### [XEP-0071](https://xmpp.org/extensions/xep-0071.html) — 1.5.4 — deprecated

XHTML-IM message model, language-specific bodies and wrapper serialization/parsing; rich text rendering and safe presentation owned by application. Retained for compatibility.

**Evidence / follow-up:** types.cpp message XHTML-IM parsing/serialization and HTML value model. XEP-0071 deprecated by XSF in 2018. No claim of complete browser/CSS support, and raw XHTML must be treated as untrusted by rendering application.

### [XEP-0082](https://xmpp.org/extensions/xep-0082.html) — 1.1.1 — partial

Date/time representations are available through Qt and protocol-specific ISO timestamp handling, including UTC, timezone offsets and fractional seconds. No shared strict XMPP timestamp parser across extensions; some paths discard timezone/precision.

**Evidence / follow-up:** types.cpp delayed delivery, xmpp_tasks.cpp Entity Time, xmpp_sce.cpp time affix, xmpp_externalservicediscovery.cpp expires parsing. Qt ISO helpers cover most syntax; extdisco currently truncates expires to 19 characters (see XEP-0215). A shared XEP-0082 helper could consistently enforce timezone requirements while retaining compatibility with older extensions. Do not claim strict conformance of every timestamp field.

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

URL-data target URI and lossless optional HTTP request XML preservation for SFS. No typed auth/auth-param, cookie or header model or reusable conversion into an HTTP request.

**Evidence / follow-up:** xmpp_file-sharing.cpp Source::fromXml/toXml and rawElement: copies the subtree into an owning document. Caller can inspect raw XML, but no reusable typed handling of optional request metadata or safe request policy. HTTP client, credential consent and network policy remain host responsibilities.

### [XEP-0144](https://xmpp.org/extensions/xep-0144.html) — 1.1.1 — partial

Roster exchange add/delete/modify items, JID/name/groups and Message codec. No reusable IQ roster exchange task/receiver; mixed-action stanza rules not enforced.

**Evidence / follow-up:** types.cpp RosterExchangeItem::fromXml/toXml and Message::rosterExchangeItems. XEP-0144 section 5 defines both IQ and message transports; current typed handling is message-only. Section 6 disallows mixed actions within one stanza. App decides whether to trust/approve suggested roster changes and applies roster operations; the missing IQ flow is a library protocol gap.

### [XEP-0158](https://xmpp.org/extensions/xep-0158.html) — 1.0.1 — partial

Incoming CAPTCHA forms, media/BoB support and IQ submission task. Challenge issuer task exists but response validation is unimplemented: CaptchaChallenge::validateResponse always returns Unavailable.

**Evidence / follow-up:** types.cpp CaptchaChallenge::validateResponse sets state Fail and returns Unavailable (TODO); xmpp_tasks.cpp JT_CaptchaChallenger and JT_CaptchaSender, XData/BoB support. The challenger currently calls setSuccess after sending either a success or error response; do not infer that a challenge was actually passed. Client-side form response works; custom challenge generation/validation and optional hashcash challenge handling are not provided as reusable functionality. Rendering and human response collection remain host-owned.

### [XEP-0174](https://xmpp.org/extensions/xep-0174.html) — 2.0.1 — partial

JDNS DNS-SD service discovery and advertisement, peer resolution, TCP XML stream and integration with Client. Current transport explicitly supports unauthenticated/plaintext operation only; capability metadata, peer security negotiation and full avatar/discovery integration are incomplete.

**Evidence / follow-up:** docs/linklocal.md, LinkLocalStream and link-local service implementation. DNS PTR/SRV/TXT and A/AAAA, normal stanza dispatch, legacy headers and required-TLS rejection documented. XEP-0174 section 13.1 permits explicitly configured plain communication, so absence of TLS alone is not a violation of the mandatory plaintext profile; it remains a significant library limitation. Capability and avatar metadata/discovery are not fully integrated. Caller handles peer visibility, UI and security warning; do not describe unauthenticated link-local peers as verified identities.

### [XEP-0191](https://xmpp.org/extensions/xep-0191.html) — 1.3 — complete

Blocking list query, block/unblock selected JIDs, unblock all, server-origin push handling and acknowledgement. Application maintains local projection and UI.

**Evidence / follow-up:** xmpp_blocking.cpp BlockingTask and BlockingPushTask, origin checks and IQ-result, empty unblock list; tests/message/blocking.cpp. Generic disco determines service support. Matching and enforcement on incoming traffic are server obligations.

### [XEP-0231](https://xmpp.org/extensions/xep-0231.html) — 1.1 — partial

BoB XML, CID/hash model, payload and max-age, IQ retrieval/serving, configurable cache and file-backed publication. Known-hash content is verified before use/caching; SHA-1 CIDs use historical sha1 with legacy sha-1 accepted. Unknown CID forms remain unsupported.

**Evidence / follow-up:** xmpp_bitsofbinary.cpp and xmpp_tasks.cpp reject invalid payloads and mismatched IQ results; tests/message/bobeme.cpp covers digest and alias compatibility. Unknown-algorithm sender-scoped cache is not implemented; expiry policy belongs to supplied cache.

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
- CAPTCHA challenge validation is an explicit stub; BoB has concrete validation and interoperability defects. These should be tracked as separate implementation work.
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

## Suggested implementation follow-up

Priorities are provisional and should be confirmed with focused regression tests before changing behavior.

| Batch | Candidate work |
| --- | --- |
| Protocol correctness | XEP-0215 extdisco push acknowledgement, origin validation, cache and expiry handling; XEP-0231 BoB digest verification and CID spelling; XEP-0198 stream management error recovery; XEP-0115 capabilities canonicalization and validation. |
| Small reusable helpers | XEP-0199 outgoing ping; XEP-0049 generic Private XML task; XEP-0249 direct invitation attributes; XEP-0380 EME helper; XEP-0424 ordinary retraction reason and tombstone model. |
| Broader API coverage | XEP-0004 result tables; XEP-0045 administration and affiliation queries; XEP-0060 PubSub management operations; XEP-0313 MAM ID queries and metadata; XEP-0402 native bookmark selection. |
| Encryption lifecycle | XEP-0384 signed-prekey rotation and opt-out handling; review alongside affiliation-query support. |
| Jingle | XEP-0166 security-info dispatch; XEP-0343 SCTP channel signaling; XEP-0353 proposal coordination; ICE recovery and transport capabilities. |

Optional improvements, such as XEP-0363 upload purposes, remain separate from required baseline support. Do not add per-reaction namespace checks merely to broaden validation (maintainer decision for XEP-0444). The audit records evidence and limitations; implementation and regression tests belong in separate changes.
