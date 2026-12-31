/* Wire-level mDNS tests using multicast.c's virtual transport.
 * SPDX-License-Identifier: MIT
 */

static unsigned int wire16(const unsigned char *p)
{
    return (unsigned int)p[0] * 256 + p[1];
}

static int skip_wire_name(const FakeNetwork *f, int off)
{
    for(;;) {
        unsigned int n;
        assert(off < f->sent_length);
        n = f->sent[off++];
        if(!n)
            return off;
        if((n & 0xc0) == 0xc0) {
            assert(off < f->sent_length);
            return off + 1;
        }
        assert(n <= 63);
        off += (int)n;
    }
}

static void make_question(FakeNetwork *f, int type, int qclass)
{
    int at;
    memset(f->received, 0, sizeof(f->received));
    put16(f->received, 0x1234);
    f->received[5] = 1;
    at = append_dns_name(f->received, 12, "_demo._tcp.local.");
    put16(f->received + at, (unsigned int)type);
    put16(f->received + at + 2, (unsigned int)qclass);
    f->received_length = at + 4;
}

static void add_ptr_answer(FakeNetwork *f, int ttl, int authority)
{
    unsigned char answer[1024];
    int len = make_ptr_response(answer, ttl) - 12;
    f->received[authority ? 9 : 7] = 1;
    memcpy(f->received + f->received_length, answer + 12, (size_t)len);
    f->received_length += len;
}

static void exchange(jdns_session_t *s, FakeNetwork *f, int sends)
{
    int before = f->sends;
    jdns_set_handle_readable(s, 7);
    pump(s, f, 3);
    assert(!f->received_length && f->sends - before == sends);
}

static void check_answer(const FakeNetwork *f, unsigned long dest, int port, int count)
{
    assert(f->last_destination == dest && f->last_destination_port == port);
    assert(wire16(f->sent) == (port == 5353 ? 0 : 0x1234));
    assert(wire16(f->sent + 2) == 0x8400);
    assert(wire16(f->sent + 4) == (port == 5353 ? 0u : 1u));
    assert(wire16(f->sent + 6) == (unsigned int)count);
}

static void consume_event(jdns_session_t *s, int type, int id, int status)
{
    jdns_event_t *event = next_event(s);
    assert(event && event->type == type && event->id == id && event->status == status);
    jdns_event_delete(event);
}

static void question_routing(void)
{
    FakeNetwork f = {0};
    jdns_session_t *s = new_multicast(&f);
    jdns_rr_t *rr = new_ptr_record();
    int at, id = jdns_publish(s, JDNS_PUBLISH_UNIQUE, rr);

    // A legacy query cannot make the responder return tentative data.
    f.source_port = 53000;
    make_question(&f, JDNS_RTYPE_PTR, 1);
    exchange(s, &f, 3); // only the three multicast probes
    assert(f.last_destination == 0xe00000fb && !(f.sent[2] & 0x80));
    pump(s, &f, 28);
    consume_event(s, JDNS_EVENT_PUBLISH, id, JDNS_STATUS_SUCCESS);

    // Legacy clients get one direct answer, original question and ID, no
    // cache-flush bit, and a TTL of at most ten seconds.
    make_question(&f, JDNS_RTYPE_ANY, 255);
    exchange(s, &f, 1);
    check_answer(&f, 0x7f000001, 53000, 1);
    at = skip_wire_name(&f, 12);
    assert(wire16(f.sent + at) == JDNS_RTYPE_ANY && wire16(f.sent + at + 2) == 255);
    at = skip_wire_name(&f, at + 4);
    assert(wire16(f.sent + at) == JDNS_RTYPE_PTR && wire16(f.sent + at + 2) == 1);
    assert(wire16(f.sent + at + 4) == 0 && wire16(f.sent + at + 6) == 10);

    // The QU flag is orthogonal to class ANY. The mDNS reply is still
    // authoritative and carries cache-flush, with no echoed question.
    f.source_port = 5353;
    make_question(&f, JDNS_RTYPE_ANY, 0x80ff);
    exchange(s, &f, 1);
    check_answer(&f, 0x7f000001, 5353, 1);
    at = skip_wire_name(&f, 12);
    assert(wire16(f.sent + at + 2) == 0x8001 && wire16(f.sent + at + 6) == 120);

    f.now += 31000;
    make_question(&f, JDNS_RTYPE_ANY, 0x8001);
    add_ptr_answer(&f, 120, 1); // QU probe receives a direct reply even when stale
    exchange(s, &f, 1);
    check_answer(&f, 0x7f000001, 5353, 1);
    make_question(&f, JDNS_RTYPE_PTR, 0x8001);
    exchange(s, &f, 1); // a normal QU after a quarter TTL refreshes the link
    check_answer(&f, 0xe00000fb, 5353, 1);

    make_question(&f, JDNS_RTYPE_PTR, 1);
    exchange(s, &f, 0); // less than one second since the multicast
    make_question(&f, JDNS_RTYPE_PTR, 1);
    exchange(s, &f, 1);
    check_answer(&f, 0xe00000fb, 5353, 1);
    make_question(&f, JDNS_RTYPE_PTR, 0x8003);
    exchange(s, &f, 0);
    make_question(&f, JDNS_RTYPE_PTR, 0x8001);
    f.received[2] = 8; // unsupported opcode
    exchange(s, &f, 0);

    // Withdrawing while the reply is queued must produce only a goodbye.
    make_question(&f, JDNS_RTYPE_PTR, 0x8001);
    jdns_set_handle_readable(s, 7);
    pump(s, &f, 1);
    at = f.sends;
    jdns_cancel_publish(s, id);
    pump(s, &f, 3);
    assert(f.sends == at + 1);
    check_answer(&f, 0xe00000fb, 5353, 1);
    at = skip_wire_name(&f, 12);
    assert(wire16(f.sent + at + 6) == 0);
    jdns_rr_delete(rr);
    jdns_session_delete(s);
}

static void escaped_publication(void)
{
    static const unsigned char owner[] = "_d\\101mo._tcp.local.";
    static const unsigned char target[] = "s\\097mple._demo._tcp.local.";
    FakeNetwork f = {0};
    jdns_session_t *s = new_multicast(&f);
    jdns_rr_t *rr = new_ptr_record();
    int id, duplicate;
    jdns_rr_set_owner(rr, owner);
    jdns_rr_set_PTR(rr, target);
    id = jdns_publish(s, JDNS_PUBLISH_SHARED, rr);
    consume_event(s, JDNS_EVENT_PUBLISH, id, JDNS_STATUS_SUCCESS);
    assert(!strcmp((const char *)rr->owner, (const char *)owner));
    assert(!strcmp((const char *)rr->data.name, (const char *)target));
    pump(s, &f, 30);
    make_question(&f, JDNS_RTYPE_PTR, 1);
    exchange(s, &f, 1);
    check_answer(&f, 0xe00000fb, 5353, 1);
    pump(s, &f, 5);
    make_question(&f, JDNS_RTYPE_PTR, 1);
    add_ptr_answer(&f, 120, 0);
    exchange(s, &f, 0);

    jdns_rr_delete(rr);
    rr = new_ptr_record();
    duplicate = jdns_publish(s, JDNS_PUBLISH_SHARED, rr);
    consume_event(s, JDNS_EVENT_PUBLISH, duplicate, JDNS_STATUS_ERROR);
    jdns_rr_set_PTR(rr, (const unsigned char *)"oth\\101r._demo._tcp.local.");
    jdns_update_publish(s, id, rr);
    jdns_probe(s);
    pump(s, &f, 30);
    make_question(&f, JDNS_RTYPE_PTR, 1);
    add_ptr_answer(&f, 120, 0);
    exchange(s, &f, 1); // the old target no longer suppresses the answer
    jdns_rr_set_PTR(rr, (const unsigned char *)"other._demo._tcp.local.");
    duplicate = jdns_publish(s, JDNS_PUBLISH_SHARED, rr);
    consume_event(s, JDNS_EVENT_PUBLISH, duplicate, JDNS_STATUS_ERROR);
    // An update to an already published target must leave both entries intact.
    jdns_rr_set_PTR(rr, (const unsigned char *)"sample._demo._tcp.local.");
    duplicate = jdns_publish(s, JDNS_PUBLISH_SHARED, rr);
    consume_event(s, JDNS_EVENT_PUBLISH, duplicate, JDNS_STATUS_SUCCESS);
    jdns_rr_set_PTR(rr, target);
    jdns_update_publish(s, id, rr);
    pump(s, &f, 30);
    make_question(&f, JDNS_RTYPE_PTR, 1);
    add_ptr_answer(&f, 120, 0);
    exchange(s, &f, 1);
    check_answer(&f, 0xe00000fb, 5353, 1);
    jdns_rr_delete(rr);
    jdns_session_delete(s);
}

static void known_answer_suppression(void)
{
    FakeNetwork f = {0};
    jdns_session_t *s = new_multicast(&f);
    jdns_rr_t *rr = new_ptr_record();
    int first, second;
    rr->ttl = 121;
    first = jdns_publish(s, JDNS_PUBLISH_SHARED, rr);
    consume_event(s, JDNS_EVENT_PUBLISH, first, JDNS_STATUS_SUCCESS);
    pump(s, &f, 30);

    make_question(&f, JDNS_RTYPE_ANY, 255);
    add_ptr_answer(&f, 61, 0);
    exchange(s, &f, 0);
    make_question(&f, JDNS_RTYPE_ANY, 255);
    add_ptr_answer(&f, 60, 0);
    exchange(s, &f, 1);
    check_answer(&f, 0xe00000fb, 5353, 1);

    jdns_rr_set_PTR(rr, (const unsigned char *)"other._demo._tcp.local.");
    second = jdns_publish(s, JDNS_PUBLISH_SHARED, rr);
    consume_event(s, JDNS_EVENT_PUBLISH, second, JDNS_STATUS_SUCCESS);
    pump(s, &f, 30);
    make_question(&f, JDNS_RTYPE_PTR, 0x8001);
    add_ptr_answer(&f, 121, 0);
    exchange(s, &f, 1);
    check_answer(&f, 0x7f000001, 5353, 1); // suppress only the matching value

    make_question(&f, JDNS_RTYPE_PTR, 0x8001);
    f.received[5] = 2;
    put16(f.received + f.received_length, 0xc00c);
    put16(f.received + f.received_length + 2, JDNS_RTYPE_ANY);
    put16(f.received + f.received_length + 4, 1);
    f.received_length += 6;
    exchange(s, &f, 1); // overlapping QU and QM
    check_answer(&f, 0xe00000fb, 5353, 2);

    f.source_port = 53001;
    make_question(&f, JDNS_RTYPE_ANY, 1);
    exchange(s, &f, 1);
    check_answer(&f, 0x7f000001, 53001, 2);
    jdns_cancel_publish(s, first);
    jdns_cancel_publish(s, second);
    jdns_rr_delete(rr);
    jdns_session_delete(s);
}

static void subscription_reset(void)
{
    FakeNetwork f = {0};
    jdns_session_t *s = new_multicast(&f);
    const unsigned char *owner = (const unsigned char *)"_demo._tcp.local.";
    int a, b;
    a = jdns_query(s, owner, JDNS_RTYPE_PTR);
    f.source_port = 53000;
    f.received_length = make_ptr_response(f.received, 120);
    jdns_set_handle_readable(s, 7);
    pump(s, &f, 1);
    assert(!next_event(s));

    f.source_port = 5353;
    f.received_length = make_ptr_response(f.received, 120);
    f.received[3] = 3; // bad rcode
    jdns_set_handle_readable(s, 7);
    pump(s, &f, 1);
    assert(!next_event(s));

    f.received_length = make_ptr_response(f.received, 120);
    jdns_set_handle_readable(s, 7);
    pump(s, &f, 1);
    consume_event(s, JDNS_EVENT_RESPONSE, a, JDNS_STATUS_SUCCESS);

    b = jdns_query(s, owner, JDNS_RTYPE_PTR); // leave a replay pending
    jdns_probe(s);
    assert(b != a && !next_event(s)); // do not replay data from the old interface
    jdns_cancel_query(s, a);
    f.received_length = make_ptr_response(f.received, 120);
    jdns_set_handle_readable(s, 7);
    pump(s, &f, 1);
    consume_event(s, JDNS_EVENT_RESPONSE, b, JDNS_STATUS_SUCCESS);
    a = jdns_query(s, owner, JDNS_RTYPE_PTR);
    consume_event(s, JDNS_EVENT_RESPONSE, a, JDNS_STATUS_SUCCESS);
    assert(!next_event(s));
    jdns_cancel_query(s, b);
    jdns_cancel_query(s, a);
    jdns_session_delete(s);
}

static void reject_withdrawal_as_publication(void)
{
    FakeNetwork f = {0};
    jdns_session_t *s = new_multicast(&f);
    jdns_rr_t *rr = new_ptr_record();
    int id;
    rr->ttl = 0;
    id = jdns_publish(s, JDNS_PUBLISH_SHARED, rr);
    consume_event(s, JDNS_EVENT_PUBLISH, id, JDNS_STATUS_ERROR);
    rr->ttl = 120;
    id = jdns_publish(s, JDNS_PUBLISH_UNIQUE, rr);
    pump(s, &f, 30);
    consume_event(s, JDNS_EVENT_PUBLISH, id, JDNS_STATUS_SUCCESS);
    rr->ttl = 0;
    jdns_update_publish(s, id, rr);
    pump(s, &f, 2);
    jdns_cancel_publish(s, id);
    pump(s, &f, 2);
    jdns_rr_delete(rr);
    jdns_session_delete(s);
}

static void ipv6_routing(void)
{
    static const unsigned char loopback[16] = {0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,1};
    static const unsigned char mdns[16] = {0xff,2,0,0,0,0,0,0,0,0,0,0,0,0,0,0xfb};
    FakeNetwork f = {0};
    jdns_session_t *s;
    jdns_rr_t *rr = new_ptr_record();
    int id;

    f.ipv6 = 1;
    s = new_multicast(&f);
    id = jdns_publish(s, JDNS_PUBLISH_SHARED, rr);
    consume_event(s, JDNS_EVENT_PUBLISH, id, JDNS_STATUS_SUCCESS);
    pump(s, &f, 30);
    make_question(&f, JDNS_RTYPE_PTR, 0x8001);
    exchange(s, &f, 1);
    assert(f.last_destination_port == 5353 && !memcmp(f.last_destination6, loopback, 16));
    make_question(&f, JDNS_RTYPE_PTR, 1);
    exchange(s, &f, 1);
    assert(f.last_destination_port == 5353 && !memcmp(f.last_destination6, mdns, 16));
    jdns_cancel_publish(s, id);
    jdns_rr_delete(rr);
    jdns_session_delete(s);
}

static void legacy_srv_target(void)
{
    FakeNetwork f = {0};
    jdns_session_t *s = new_multicast(&f);
    jdns_rr_t *rr = new_ptr_record();
    unsigned char target[1024];
    int id, at, len;
    jdns_rr_set_SRV(rr, (const unsigned char *)"server.local.", 4242, 0, 0);
    id = jdns_publish(s, JDNS_PUBLISH_UNIQUE, rr);
    pump(s, &f, 30);
    consume_event(s, JDNS_EVENT_PUBLISH, id, JDNS_STATUS_SUCCESS);

    f.source_port = 53456;
    make_question(&f, JDNS_RTYPE_SRV, 1);
    exchange(s, &f, 1);
    check_answer(&f, 0x7f000001, 53456, 1);
    at = skip_wire_name(&f, skip_wire_name(&f, 12) + 4);
    assert(wire16(f.sent + at) == JDNS_RTYPE_SRV);
    len = append_dns_name(target, 0, "server.local.");
    assert(wire16(f.sent + at + 8) == (unsigned int)len + 6);
    assert(f.sent_length == at + 16 + len);
    assert(!memcmp(f.sent + at + 16, target, (size_t)len));
    jdns_cancel_publish(s, id);
    jdns_rr_delete(rr);
    jdns_session_delete(s);
}

static void invalid_publication_data(void)
{
    FakeNetwork f = {0};
    jdns_session_t *s = new_multicast(&f);
    jdns_rr_t *rr = jdns_rr_new();
    jdns_address_t *v4 = jdns_address_multicast4_new();
    jdns_address_t *v6 = jdns_address_multicast6_new();
    int id;

    rr->ttl = 120;
    jdns_rr_set_A(rr, v4);
    assert(!jdns_rr_verify(rr)); // no owner
    jdns_rr_set_owner(rr, (const unsigned char *)"host.local.");
    assert(jdns_rr_verify(rr));
    jdns_rr_set_AAAA(rr, v6);
    assert(jdns_rr_verify(rr));
    jdns_rr_set_A(rr, v6);
    assert(!jdns_rr_verify(rr));
    jdns_rr_set_AAAA(rr, v4);
    assert(!jdns_rr_verify(rr));
    id = jdns_publish(s, JDNS_PUBLISH_SHARED, rr);
    consume_event(s, JDNS_EVENT_PUBLISH, id, JDNS_STATUS_ERROR);

    jdns_rr_set_record(rr, JDNS_RTYPE_MX, NULL, 0);
    assert(!jdns_rr_verify(rr));
    jdns_rr_set_record(rr, JDNS_RTYPE_SRV, NULL, 0);
    assert(!jdns_rr_verify(rr));
    id = jdns_publish(s, JDNS_PUBLISH_UNIQUE, rr);
    consume_event(s, JDNS_EVENT_PUBLISH, id, JDNS_STATUS_ERROR);
    pump(s, &f, 6);
    assert(!f.sends);
    jdns_address_delete(v4);
    jdns_address_delete(v6);
    jdns_rr_delete(rr);
    jdns_session_delete(s);
}

static void check_announced_ptr(const FakeNetwork *f, const char *target)
{
    int at;
    check_answer(f, 0xe00000fb, 5353, 1);
    at = skip_wire_name(f, 12) + 10;
    assert(at < f->sent_length && f->sent[at] == strlen(target));
    assert(at + 1 + f->sent[at] <= f->sent_length);
    assert(!memcmp(f->sent + at + 1, target, f->sent[at]));
}

static void independent_announcements(void)
{
    FakeNetwork f = {0};
    jdns_session_t *s = new_multicast(&f);
    jdns_rr_t *rr = new_ptr_record();
    int id = jdns_publish(s, JDNS_PUBLISH_SHARED, rr);
    consume_event(s, JDNS_EVENT_PUBLISH, id, JDNS_STATUS_SUCCESS);
    jdns_step(s);
    assert(f.sends == 1 && jdns_next_timer(s) == 1002);
    check_announced_ptr(&f, "sample");

    f.now = 250;
    jdns_rr_set_PTR(rr, (const unsigned char *)"other._demo._tcp.local.");
    id = jdns_publish(s, JDNS_PUBLISH_SHARED, rr);
    jdns_rr_delete(rr);
    consume_event(s, JDNS_EVENT_PUBLISH, id, JDNS_STATUS_SUCCESS);
    jdns_step(s);
    assert(f.sends == 2 && jdns_next_timer(s) == 752);
    check_announced_ptr(&f, "other");

    f.now = 500;
    make_question(&f, JDNS_RTYPE_PTR, 1);
    jdns_set_handle_readable(s, 7);
    jdns_step(s);
    f.now = 999;
    jdns_step(s);
    assert(f.sends == 2); // a normal question cannot accelerate either record
    f.now = 1000;
    jdns_step(s);
    assert(f.sends == 3 && jdns_next_timer(s) == 252);
    check_announced_ptr(&f, "sample");
    f.now = 1250;
    jdns_step(s);
    assert(f.sends == 4);
    check_announced_ptr(&f, "other");
    f.now = 10000;
    jdns_step(s);
    assert(f.sends == 4);
    jdns_session_delete(s);
}

static void blocked_announcement(void)
{
    FakeNetwork f = {0};
    jdns_session_t *s = new_multicast(&f);
    jdns_rr_t *rr = new_ptr_record();
    int id = jdns_publish(s, JDNS_PUBLISH_SHARED, rr);
    jdns_rr_delete(rr);
    consume_event(s, JDNS_EVENT_PUBLISH, id, JDNS_STATUS_SUCCESS);
    f.fail_writes = 1;
    jdns_step(s);
    assert(!f.sends && !f.fail_writes);
    f.now = 5000;
    jdns_set_handle_writable(s, 7);
    jdns_step(s);
    assert(f.sends == 1 && jdns_next_timer(s) == 1002);
    f.now = 5999;
    jdns_step(s);
    assert(f.sends == 1);
    f.now = 6000;
    jdns_step(s);
    assert(f.sends == 2);
    jdns_session_delete(s);
}

static void defense_during_announcement(void)
{
    FakeNetwork f = {0};
    jdns_session_t *s = new_multicast(&f);
    jdns_rr_t *rr = new_ptr_record();
    int id = jdns_publish(s, JDNS_PUBLISH_UNIQUE, rr);
    jdns_rr_delete(rr);
    pump(s, &f, 4);
    consume_event(s, JDNS_EVENT_PUBLISH, id, JDNS_STATUS_SUCCESS);
    assert(f.sends == 4); // three probes, then the first announcement
    check_announced_ptr(&f, "sample");
    f.now += 100;
    make_question(&f, JDNS_RTYPE_ANY, 1);
    add_ptr_answer(&f, 120, 1);
    jdns_set_handle_readable(s, 7);
    jdns_step(s);
    f.now += 149;
    jdns_step(s);
    assert(f.sends == 4);
    ++f.now;
    jdns_step(s);
    assert(f.sends == 5 && jdns_next_timer(s) == 1002);
    check_announced_ptr(&f, "sample");
    f.now += 999;
    jdns_step(s);
    assert(f.sends == 5);
    ++f.now;
    jdns_step(s);
    assert(f.sends == 6);
    check_announced_ptr(&f, "sample");
    jdns_session_delete(s);
}

enum { MANY_PTRS = 160 };

static void check_ptr_burst(jdns_session_t *s, FakeNetwork *f, unsigned long dest, int ttl)
{
    int seen[MANY_PTRS] = {0};
    int before = f->sends, total = 0;
    while(total < MANY_PTRS) {
        int n, at = 12, prior = f->sends;
        // Alternate successful and blocked writes so every wire packet can
        // be inspected and every continuation must survive backpressure.
        f->block_write_at = prior + 2;
        jdns_set_handle_writable(s, 7);
        jdns_step(s);
        assert(f->sends == prior + 1 && f->sent_length <= 1000);
        n = wire16(f->sent + 6);
        assert(n > 0 && n <= MANY_PTRS - total);
        check_answer(f, dest, 5353, n);
        total += n;
        while(n--) {
            int index, size;
            const unsigned char *label;
            at = skip_wire_name(f, at);
            assert(at + 10 <= f->sent_length && wire16(f->sent + at) == JDNS_RTYPE_PTR);
            assert(wire16(f->sent + at + 2) == 1 && !wire16(f->sent + at + 4));
            assert(wire16(f->sent + at + 6) == (unsigned)ttl);
            size = wire16(f->sent + at + 8);
            at += 10;
            assert(size >= 4 && at + size <= f->sent_length);
            label = f->sent + at;
            assert(label[0] > 3 && label[0] < 64);
            index = 100 * (label[1] - '0') + 10 * (label[2] - '0') + label[3] - '0';
            assert(index >= 0 && index < MANY_PTRS && !seen[index]);
            seen[index] = 1;
            at += size;
        }
        assert(at == f->sent_length);
    }
    assert(f->sends > before + 1 && f->block_write_at != 0);
    f->block_write_at = 0;
}

static void large_publication_burst(void)
{
    FakeNetwork f = {0};
    jdns_session_t *s = new_multicast(&f);
    jdns_rr_t *rr = new_ptr_record();
    int i, ids[MANY_PTRS];
    for(i = 0; i < MANY_PTRS; ++i) {
        char target[96];
        snprintf(target, sizeof(target), "%03d-Printer-0123456789abcdef0123456789abcdef01234567._demo._tcp.local.", i);
        jdns_rr_set_PTR(rr, (const unsigned char *)target);
        ids[i] = jdns_publish(s, JDNS_PUBLISH_SHARED, rr);
        consume_event(s, JDNS_EVENT_PUBLISH, ids[i], JDNS_STATUS_SUCCESS);
    }
    jdns_rr_delete(rr);
    check_ptr_burst(s, &f, 0xe00000fb, 120);
    f.now = 1000;
    check_ptr_burst(s, &f, 0xe00000fb, 120);
    make_question(&f, JDNS_RTYPE_PTR, 0x8001);
    jdns_set_handle_readable(s, 7);
    jdns_step(s);
    check_ptr_burst(s, &f, 0x7f000001, 120);
    f.now = 2200;
    make_question(&f, JDNS_RTYPE_PTR, 1);
    jdns_set_handle_readable(s, 7);
    jdns_step(s);
    f.now += 120;
    check_ptr_burst(s, &f, 0xe00000fb, 120);
    for(i = 0; i < MANY_PTRS; ++i)
        jdns_cancel_publish(s, ids[i]);
    check_ptr_burst(s, &f, 0xe00000fb, 0);
    jdns_session_delete(s);
}

static void blocked_reply(int cancel)
{
    FakeNetwork f = {0};
    jdns_session_t *s = new_multicast(&f);
    jdns_rr_t *rr = new_ptr_record();
    int before, id = jdns_publish(s, JDNS_PUBLISH_SHARED, rr);
    consume_event(s, JDNS_EVENT_PUBLISH, id, JDNS_STATUS_SUCCESS);
    pump(s, &f, 32);
    before = f.sends;
    f.source_port = 53000;
    f.fail_writes = 1;
    make_question(&f, JDNS_RTYPE_PTR, 1);
    jdns_set_handle_readable(s, 7);
    jdns_step(s);
    jdns_step(s);
    assert(f.sends == before && f.fail_writes == 0);
    // The next response cannot be sent until the socket is writable.
    if(cancel)
        jdns_cancel_publish(s, id);
    jdns_step(s);
    assert(f.sends == before && jdns_next_timer(s) > 1000);
    jdns_set_handle_writable(s, 7);
    jdns_step(s);
    assert(f.sends == before + 1);
    if(cancel)
        check_answer(&f, 0xe00000fb, 5353, 1); // only a goodbye
    else
        check_answer(&f, 0x7f000001, 53000, 1);
    jdns_step(s);
    assert(f.sends == before + 1);
    jdns_rr_delete(rr);
    jdns_session_delete(s);
}

static void blocked_partial_reply(int legacy)
{
    FakeNetwork f = {0};
    jdns_session_t *s = new_multicast(&f);
    jdns_rr_t *rr = new_ptr_record();
    int before, offset, first = jdns_publish(s, JDNS_PUBLISH_SHARED, rr), second;
    consume_event(s, JDNS_EVENT_PUBLISH, first, JDNS_STATUS_SUCCESS);
    jdns_rr_set_PTR(rr, (const unsigned char *)"other._demo._tcp.local.");
    second = jdns_publish(s, JDNS_PUBLISH_SHARED, rr);
    consume_event(s, JDNS_EVENT_PUBLISH, second, JDNS_STATUS_SUCCESS);
    jdns_rr_delete(rr);
    pump(s, &f, 32);
    before = f.sends;
    f.source_port = legacy ? 53000 : 5353;
    f.fail_writes = 1;
    make_question(&f, JDNS_RTYPE_PTR, legacy ? 1 : 0x8001);
    jdns_set_handle_readable(s, 7);
    jdns_step(s);
    jdns_step(s);
    assert(!f.fail_writes && f.sends == before);
    jdns_cancel_publish(s, first);
    // The first accepted datagram must be the surviving direct reply.
    f.block_write_at = before + 2;
    jdns_set_handle_writable(s, 7);
    jdns_step(s);
    assert(f.sends == before + 1);
    check_answer(&f, 0x7f000001, f.source_port, 1);
    offset = legacy ? skip_wire_name(&f, 12) + 4 : 12;
    offset = skip_wire_name(&f, offset) + 10;
    assert(offset + 6 <= f.sent_length && !memcmp(f.sent + offset, "\005other", 6));
    jdns_set_handle_writable(s, 7);
    jdns_step(s);
    assert(f.sends == before + 2);
    check_answer(&f, 0xe00000fb, 5353, 1);
    offset = skip_wire_name(&f, 12);
    assert(!wire16(f.sent + offset + 6)); // withdrawn record's goodbye
    jdns_session_delete(s);
}

static void queued_error_survives_probe(void)
{
    FakeNetwork f = {0};
    jdns_session_t *s = new_multicast(&f);
    int id = jdns_query(s, (const unsigned char *)"bad..local.", JDNS_RTYPE_PTR);
    jdns_probe(s);
    consume_event(s, JDNS_EVENT_RESPONSE, id, JDNS_STATUS_ERROR);
    assert(!next_event(s));
    jdns_session_delete(s);
}

static void protocol_tests(void)
{
    independent_announcements();
    blocked_announcement();
    defense_during_announcement();
    large_publication_burst();
    blocked_reply(0);
    blocked_reply(1);
    blocked_partial_reply(0);
    blocked_partial_reply(1);
    queued_error_survives_probe();
    question_routing();
    ipv6_routing();
    legacy_srv_target();
    escaped_publication();
    known_answer_suppression();
    subscription_reset();
    reject_withdrawal_as_publication();
    invalid_publication_data();
}
