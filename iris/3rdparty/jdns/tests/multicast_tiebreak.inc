/* RFC 6762 sections 8.1 and 8.2, using multicast.c's virtual clock.
 * SPDX-License-Identifier: MIT
 */
static const unsigned char probe_owner[] = "_demo._tcp.local.";
static const unsigned char probe_low[] = {169, 254, 99, 200};
static const unsigned char probe_high[] = {169, 254, 200, 50};

static int propose(jdns_session_t *s, const unsigned char *owner, int type,
                   const unsigned char *data, int length)
{
    jdns_rr_t *rr = jdns_rr_new();
    int id;
    jdns_rr_set_owner(rr, owner);
    jdns_rr_set_record(rr, type, data, length);
    rr->ttl = 120;
    id = jdns_publish(s, JDNS_PUBLISH_UNIQUE, rr);
    assert(id > 0);
    jdns_rr_delete(rr);
    return id;
}

static void proposal_rr(FakeNetwork *f, int type, const unsigned char *data, int length)
{
    unsigned char *rr = f->received + f->received_length;
    assert(f->received_length + 12 + length <= (int)sizeof(f->received));
    put16(rr, 0xc00c); // owner in the question
    put16(rr + 2, (unsigned)type);
    put16(rr + 4, 0x8001); // the cache-flush bit is ignored
    put16(rr + 8, 90); // TTL is irrelevant
    put16(rr + 10, (unsigned)length);
    memcpy(rr + 12, data, (size_t)length);
    f->received_length += 12 + length;
    ++f->received[9];
}

static void inject_probe(jdns_session_t *s, FakeNetwork *f)
{
    jdns_set_handle_readable(s, 7);
    jdns_step(s);
    assert(!f->received_length);
}

static void expect_probe(const FakeNetwork *f, int records, int first)
{
    int pos = skip_wire_name(f, 12);
    assert(!wire16(f->sent + 2) && wire16(f->sent + 4) == 1);
    assert(wire16(f->sent + 8) == (unsigned)records);
    assert(wire16(f->sent + pos) == JDNS_RTYPE_ANY);
    assert(wire16(f->sent + pos + 2) == (first ? 0x8001 : 1));
}

static void single_proposal(int lose)
{
    FakeNetwork f = {0};
    jdns_session_t *s = new_multicast(&f);
    int id = propose(s, probe_owner, JDNS_RTYPE_A, lose ? probe_low : probe_high, 4);
    int i;
    f.now = 250;
    jdns_step(s);
    assert(f.sends == 1);
    expect_probe(&f, 1, 1);
    make_question(&f, JDNS_RTYPE_ANY, 0x8001);
    proposal_rr(&f, JDNS_RTYPE_A, lose ? probe_high : probe_low, 4);
    inject_probe(s, &f);
    assert(!next_event(s));
    if(lose) {
        // A replay of the winning probe cannot restart the one-second wait.
        f.now += 500;
        make_question(&f, JDNS_RTYPE_ANY, 0x8001);
        proposal_rr(&f, JDNS_RTYPE_A, probe_high, 4);
        inject_probe(s, &f);
        f.now += 499;
        jdns_step(s);
        assert(f.sends == 1 && !next_event(s));
        ++f.now;
        jdns_step(s);
        assert(f.sends == 2);
        expect_probe(&f, 1, 1);
    }
    for(i = 0; i < 2; ++i) {
        f.now += 250;
        jdns_step(s);
        assert(f.sends == 2 + lose + i && !next_event(s));
        expect_probe(&f, 1, 0);
    }
    f.now += 249;
    jdns_step(s);
    assert(!next_event(s));
    ++f.now;
    jdns_step(s);
    consume_event(s, JDNS_EVENT_PUBLISH, id, JDNS_STATUS_SUCCESS);
    assert(!next_event(s));
    jdns_session_delete(s);
}

static void multiple_proposals(int lose)
{
    FakeNetwork f = {0};
    jdns_session_t *s = new_multicast(&f);
    // The peer sends the SRV before the TXT and uses a compressed SRV
    // target. The local target is stored as a presentation name.
    unsigned char srv[] = {0,0, 0,0, 0,42, 0xc0,12};
    unsigned char txt[] = {1,'a'};
    jdns_rr_t *rr = new_ptr_record();
    int a, b;
    jdns_rr_set_SRV(rr, probe_owner, 42, 0, 0);
    a = jdns_publish(s, JDNS_PUBLISH_UNIQUE, rr);
    jdns_rr_delete(rr);
    b = propose(s, probe_owner, JDNS_RTYPE_TXT, txt, sizeof(txt));
    assert(a != b);
    f.now = 250;
    jdns_step(s);
    assert(f.sends == 1);
    expect_probe(&f, 2, 1);
    make_question(&f, JDNS_RTYPE_ANY, 0x8001);
    if(lose)
        srv[5] = 43;
    proposal_rr(&f, JDNS_RTYPE_SRV, srv, sizeof(srv));
    proposal_rr(&f, JDNS_RTYPE_TXT, txt, sizeof(txt));
    proposal_rr(&f, JDNS_RTYPE_TXT, txt, sizeof(txt));
    inject_probe(s, &f);
    f.now += 250;
    jdns_step(s);
    assert(f.sends == (lose ? 1 : 2) && !next_event(s));
    if(lose) {
        f.now += 750;
        jdns_step(s);
        assert(f.sends == 2);
    }
    expect_probe(&f, 2, lose);
    jdns_cancel_publish(s, a);
    jdns_cancel_publish(s, b);
    jdns_session_delete(s);
}

static void later_record_wins(void)
{
    FakeNetwork f = {0};
    jdns_session_t *s = new_multicast(&f);
    int id = propose(s, probe_owner, JDNS_RTYPE_A, probe_low, 4);
    int independent = propose(s, (const unsigned char *)"another.local.", JDNS_RTYPE_A, probe_high, 4);
    f.now = 250;
    jdns_step(s);
    assert(f.sends == 2);
    make_question(&f, JDNS_RTYPE_ANY, 0x8001);
    proposal_rr(&f, JDNS_RTYPE_A, probe_low, 4);
    proposal_rr(&f, JDNS_RTYPE_A, probe_high, 4);
    inject_probe(s, &f);
    f.now += 250;
    jdns_step(s);
    assert(f.sends == 3);
    f.now += 250;
    jdns_step(s);
    assert(f.sends == 4);
    f.now += 250;
    jdns_step(s);
    consume_event(s, JDNS_EVENT_PUBLISH, independent, JDNS_STATUS_SUCCESS);
    assert(!next_event(s));
    jdns_step(s); // announcement
    f.now += 250;
    jdns_step(s);
    expect_probe(&f, 1, 1);
    // An established owner's response to our new ANY probe takes priority.
    f.received_length = make_ptr_response(f.received, 120);
    inject_probe(s, &f);
    consume_event(s, JDNS_EVENT_PUBLISH, id, JDNS_STATUS_CONFLICT);
    assert(!next_event(s));
    jdns_session_delete(s);
}

static void publish_across_interface_resets(void)
{
    FakeNetwork f = {0};
    jdns_session_t *s = new_multicast(&f);
    jdns_rr_t *rr = new_ptr_record();
    int shared, unique = propose(s, probe_owner, JDNS_RTYPE_A, probe_low, 4);
    pump(s, &f, 6);
    shared = jdns_publish(s, JDNS_PUBLISH_SHARED, rr);
    jdns_rr_delete(rr);
    jdns_probe(s); // success for the old interface is still pending
    consume_event(s, JDNS_EVENT_PUBLISH, shared, JDNS_STATUS_SUCCESS);
    assert(!next_event(s));
    pump(s, &f, 10);
    consume_event(s, JDNS_EVENT_PUBLISH, unique, JDNS_STATUS_SUCCESS);
    assert(!next_event(s));
    jdns_probe(s); // the application already saw the successful publication
    pump(s, &f, 10);
    assert(!next_event(s));
    jdns_cancel_publish(s, shared);
    jdns_probe(s);
    f.now += 250;
    jdns_step(s);
    f.received_length = make_ptr_response(f.received, 120);
    inject_probe(s, &f);
    consume_event(s, JDNS_EVENT_PUBLISH, unique, JDNS_STATUS_CONFLICT);
    assert(!next_event(s));
    jdns_session_delete(s);
}

static void conflicting_address(jdns_session_t *s, FakeNetwork *f, int section)
{
    int at;
    memset(f->received, 0, sizeof(f->received));
    f->received[2] = 0x84;
    f->received[section] = 1;
    at = append_dns_name(f->received, 12, (const char *)probe_owner);
    put16(f->received + at, JDNS_RTYPE_A);
    put16(f->received + at + 2, 0x8001);
    put16(f->received + at + 6, 120);
    put16(f->received + at + 8, sizeof(probe_high));
    memcpy(f->received + at + 10, probe_high, sizeof(probe_high));
    f->received_length = at + 10 + sizeof(probe_high);
    inject_probe(s, f);
}

static void established_conflict(int section, int persists)
{
    FakeNetwork f = {0};
    jdns_session_t *s = new_multicast(&f);
    int before, id = propose(s, probe_owner, JDNS_RTYPE_A, probe_low, 4);
    pump(s, &f, 30);
    if(persists)
        consume_event(s, JDNS_EVENT_PUBLISH, id, JDNS_STATUS_SUCCESS);
    before = f.sends;
    conflicting_address(s, &f, section);
    assert(!next_event(s));
    f.now += 250;
    jdns_step(s);
    assert(f.sends == before + 1);
    expect_probe(&f, 1, 1);
    if(persists) {
        conflicting_address(s, &f, section);
        consume_event(s, JDNS_EVENT_PUBLISH, id, JDNS_STATUS_CONFLICT);
        pump(s, &f, 10);
        assert(f.sends == before + 1);
    } else {
        pump(s, &f, 30);
        consume_event(s, JDNS_EVENT_PUBLISH, id, JDNS_STATUS_SUCCESS);
        f.source_port = 53000;
        make_question(&f, JDNS_RTYPE_A, 1);
        exchange(s, &f, 1);
        check_answer(&f, 0x7f000001, 53000, 1);
    }
    assert(!next_event(s));
    jdns_session_delete(s);
}

static void blocked_first_probe(void)
{
    FakeNetwork f = {0};
    jdns_session_t *s = new_multicast(&f);
    int id = propose(s, probe_owner, JDNS_RTYPE_A, probe_low, 4);
    f.fail_writes = 1;
    f.now = 250;
    jdns_step(s);
    assert(!f.sends && !f.fail_writes);
    f.now += 5000;
    f.received_length = make_ptr_response(f.received, 120);
    inject_probe(s, &f);
    assert(!next_event(s)); // no conflict before an actual send
    jdns_set_handle_writable(s, 7);
    jdns_step(s);
    assert(f.sends == 1);
    expect_probe(&f, 1, 1);
    f.now += 249;
    jdns_step(s);
    assert(f.sends == 1);
    ++f.now;
    jdns_step(s);
    assert(f.sends == 2);
    jdns_cancel_publish(s, id);
    jdns_session_delete(s);
}

static void excessive_conflicts(void)
{
    FakeNetwork f = {0};
    jdns_session_t *s = new_multicast(&f);
    int i;
    for(i = 1; i <= 15; ++i) {
        int id = propose(s, probe_owner, JDNS_RTYPE_A, probe_low, 4);
        f.now += 250;
        jdns_step(s);
        assert(f.sends == i);
        f.received_length = make_ptr_response(f.received, 120);
        inject_probe(s, &f);
        consume_event(s, JDNS_EVENT_PUBLISH, id, JDNS_STATUS_CONFLICT);
    }
    propose(s, probe_owner, JDNS_RTYPE_A, probe_low, 4);
    f.now += 4999;
    jdns_step(s);
    assert(f.sends == 15 && !next_event(s));
    ++f.now;
    jdns_step(s);
    assert(f.sends == 16);
    jdns_session_delete(s);
}

static void large_unique_announcement(void)
{
    static const unsigned char txt[1300] = {0};
    FakeNetwork f = {0};
    jdns_session_t *s = new_multicast(&f);
    int seen_a = 0, seen_txt = 0, i;
    propose(s, probe_owner, JDNS_RTYPE_A, probe_low, 4);
    propose(s, probe_owner, JDNS_RTYPE_TXT, txt, sizeof(txt));
    pump(s, &f, 3);
    expect_probe(&f, 2, 0); // the probe still presents the complete group
    f.now += 250;
    f.block_write_at = 5;
    for(i = 0; i < 2; ++i) {
        int at;
        jdns_set_handle_writable(s, 7);
        jdns_step(s);
        assert(f.sends == 4 + i);
        check_answer(&f, 0xe00000fb, 5353, 1);
        at = skip_wire_name(&f, 12);
        assert(wire16(f.sent + at + 2) == 0x8001);
        if(wire16(f.sent + at) == JDNS_RTYPE_TXT) {
            assert(wire16(f.sent + at + 8) == sizeof(txt));
            ++seen_txt;
        } else if(wire16(f.sent + at) == JDNS_RTYPE_A)
            ++seen_a;
    }
    assert(seen_a == 1 && seen_txt == 1);
    jdns_session_delete(s);
}

static void oversized_proposal(void)
{
    static const unsigned char data[9000] = {0};
    FakeNetwork f = {0};
    jdns_session_t *s = new_multicast(&f);
    int id = propose(s, probe_owner, 65000, data, sizeof(data));
    pump(s, &f, 5);
    consume_event(s, JDNS_EVENT_PUBLISH, id, JDNS_STATUS_ERROR);
    assert(!f.sends && !next_event(s));
    jdns_session_delete(s);
}

static void peer_probes(int equal)
{
    FakeNetwork f[2] = {{0}};
    jdns_session_t *s[2];
    int id[2], i, tick, sent[2] = {0}, missed_unicast = 0;
    for(i = 0; i < 2; ++i) {
        s[i] = new_multicast(&f[i]);
        id[i] = propose(s[i], probe_owner, JDNS_RTYPE_A,
                        i || equal ? probe_high : probe_low, 4);
    }
    // Simulate two responders sharing port 5353. Only multicast reaches
    // both sockets. Route both directions after each step so probes cross.
    for(tick = 0; tick < 3000; tick += 5) {
        for(i = 0; i < 2; ++i) {
            f[i].now = tick;
            jdns_step(s[i]);
        }
        for(i = 0; i < 2; ++i) {
            FakeNetwork *peer = &f[1 - i];
            if(f[i].sends == sent[i])
                continue;
            assert(f[i].sends == sent[i] + 1);
            sent[i] = f[i].sends;
            if(f[i].last_destination == 0x7f000001UL) {
                ++missed_unicast;
                continue;
            }
            assert(!peer->received_length && f[i].sent_length <= (int)sizeof(peer->received));
            memcpy(peer->received, f[i].sent, (size_t)f[i].sent_length);
            peer->received_length = f[i].sent_length;
            jdns_set_handle_readable(s[1 - i], 7);
        }
    }
    if(!equal)
        assert(missed_unicast > 0);
    for(i = 0; i < 2; ++i) {
        consume_event(s[i], JDNS_EVENT_PUBLISH, id[i],
                      i || equal ? JDNS_STATUS_SUCCESS : JDNS_STATUS_CONFLICT);
        assert(!next_event(s[i]));
        jdns_session_delete(s[i]);
    }
}

static void tiebreak_tests(void)
{
    peer_probes(0);
    peer_probes(1);
    large_unique_announcement();
    oversized_proposal();
    single_proposal(0);
    single_proposal(1);
    multiple_proposals(0);
    multiple_proposals(1);
    later_record_wins();
    publish_across_interface_resets();
    established_conflict(7, 1);  // Answer
    established_conflict(9, 1);  // Authority
    established_conflict(11, 1); // Additional
    established_conflict(7, 0);
    blocked_first_probe();
    excessive_conflicts();
}
