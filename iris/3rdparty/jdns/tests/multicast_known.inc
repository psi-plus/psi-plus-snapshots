/* RFC 6762 sections 7.2 and 15.2. SPDX-License-Identifier: MIT */

static int publish_ptr(jdns_session_t *s, FakeNetwork *f, const char *target)
{
    jdns_rr_t *rr = new_ptr_record();
    int id;
    if(target)
        jdns_rr_set_PTR(rr, (const unsigned char *)target);
    id = jdns_publish(s, JDNS_PUBLISH_SHARED, rr);
    consume_event(s, JDNS_EVENT_PUBLISH, id, JDNS_STATUS_SUCCESS);
    jdns_rr_delete(rr);
    pump(s, f, 32); // let initial announcements finish
    return id;
}

static void receive_query(jdns_session_t *s, FakeNetwork *f)
{
    jdns_set_handle_readable(s, 7);
    assert(jdns_step(s) & JDNS_STEP_TIMER);
    assert(!f->received_length);
}

static int begin_known(jdns_session_t *s, FakeNetwork *f, int qclass, int ttl)
{
    make_question(f, JDNS_RTYPE_ANY, qclass);
    f->received[2] |= 2;
    if(ttl)
        add_ptr_answer(f, ttl, 0);
    receive_query(s, f);
    return jdns_next_timer(s);
}

static void continue_known(jdns_session_t *s, FakeNetwork *f, int ttl, int more)
{
    f->received_length = make_ptr_response(f->received, ttl);
    f->received[2] = more ? 2 : 0; // zero questions, one known answer, different ID
    receive_query(s, f);
}

static void known_deadline_and_partial_suppression(void)
{
    FakeNetwork f = {0};
    jdns_session_t *s = new_multicast(&f);
    int before, timer, offset;
    publish_ptr(s, &f, NULL);
    publish_ptr(s, &f, "other._demo._tcp.local.");
    before = f.sends;
    timer = begin_known(s, &f, 1, 59);
    assert(timer >= 400 && timer <= 502);
    f.now += 390;
    continue_known(s, &f, 60, 1); // exactly half the TTL suppresses sample
    assert(jdns_next_timer(s) >= 400 && jdns_next_timer(s) <= 502);
    f.now += 380;
    continue_known(s, &f, 120, 0);
    assert(f.sends == before && jdns_next_timer(s) <= 122);
    f.now += 122;
    jdns_step(s);
    assert(f.sends == before + 1);
    check_answer(&f, 0xe00000fb, 5353, 1);
    offset = skip_wire_name(&f, 12) + 10;
    assert(offset + 6 <= f.sent_length && !memcmp(f.sent + offset, "\005other", 6));
    jdns_session_delete(s);
}

static void known_source_isolation(void)
{
    FakeNetwork f = {0};
    jdns_session_t *s = new_multicast(&f);
    int before;
    publish_ptr(s, &f, NULL);
    before = f.sends;
    f.source_ip = 0xc0000201;
    begin_known(s, &f, 0x8001, 0);
    f.source_ip = 0xc0000202;
    begin_known(s, &f, 0x8001, 0);
    f.source_port = 53000;
    continue_known(s, &f, 120, 0); // legacy source port
    f.source_port = 5353;
    continue_known(s, &f, 59, 0); // insufficient TTL
    f.source_ip = 0xc0000201;
    continue_known(s, &f, 60, 0);
    f.now += 501;
    jdns_step(s);
    assert(f.sends == before + 1);
    check_answer(&f, 0xc0000202, 5353, 1);
    // A Known Answer in a query is never a cache entry.
    jdns_query(s, (const unsigned char *)"_demo._tcp.local.", JDNS_RTYPE_PTR);
    assert(!next_event(s));
    jdns_session_delete(s);
}

static void known_same_source(void)
{
    FakeNetwork f = {0};
    jdns_session_t *s;
    int before, i;
    f.ipv6 = 1;
    s = new_multicast(&f);
    publish_ptr(s, &f, NULL);
    before = f.sends;
    begin_known(s, &f, 0x8001, 0);
    begin_known(s, &f, 0x8001, 0);
    // Only the newest list at this source can consume the continuation.
    continue_known(s, &f, 120, 0);
    f.now += 501;
    jdns_step(s);
    assert(f.sends == before + 1);
    assert(f.last_destination6[0] == 0 && f.last_destination6[15] == 1);
    before = f.sends;
    for(i = 0; i < 32; ++i)
        begin_known(s, &f, 0x8001, 0);
    assert(f.sends == before);
    f.now += 501;
    jdns_step(s);
    assert(f.sends > before && f.sends <= before + 4);
    jdns_session_delete(s);
}

static void known_timeout_and_cleanup(void)
{
    FakeNetwork f = {0};
    jdns_session_t *s = new_multicast(&f);
    int id = publish_ptr(s, &f, NULL);
    int before = f.sends;
    begin_known(s, &f, 0x8001, 0); // lost continuation
    f.now += 399;
    jdns_step(s);
    assert(f.sends == before);
    f.now += 102;
    jdns_step(s);
    assert(f.sends == before + 1);
    check_answer(&f, 0x7f000001, 5353, 1);

    begin_known(s, &f, 0x8001, 0);
    jdns_cancel_publish(s, id);
    jdns_step(s);
    before = f.sends;
    f.now += 501;
    jdns_step(s);
    assert(f.sends == before);

    publish_ptr(s, &f, NULL);
    begin_known(s, &f, 0x8001, 0);
    jdns_probe(s);
    before = f.sends;
    f.now += 501;
    jdns_step(s);
    assert(f.sends == before + 1);
    check_answer(&f, 0xe00000fb, 5353, 1); // new announcement only
    begin_known(s, &f, 0x8001, 0);
    jdns_shutdown(s);
    jdns_step(s);
    jdns_session_delete(s);
}

static void known_bounded_queue(void)
{
    FakeNetwork f = {0};
    jdns_session_t *s = new_multicast(&f);
    int before, i;
    publish_ptr(s, &f, NULL);
    before = f.sends;
    for(i = 1; i <= 100; ++i) {
        f.source_ip = 0xc0000200u + i;
        begin_known(s, &f, 0x8001, 0);
    }
    assert(f.sends == before);
    f.now += 501;
    jdns_step(s);
    assert(f.sends > before && f.sends <= before + 64);
    before = f.sends;
    begin_known(s, &f, 0x8001, 0);
    f.now += 501;
    jdns_step(s);
    assert(f.sends == before + 1);
    check_answer(&f, f.source_ip, 5353, 1);
    jdns_session_delete(s);
}

static void multipacket_known_answers(void)
{
    known_deadline_and_partial_suppression();
    known_source_isolation();
    known_same_source();
    known_timeout_and_cleanup();
    known_bounded_queue();
}
