/*
 * Multicast DNS integration and publication logic, extracted from jdns.c.
 * Copyright (C) 2005-2008 Justin Karneges
 * Copyright (C) 2020 Ivan Romanov
 *
 * SPDX-License-Identifier: MIT
 */
#include "jdns_core_p.h"

#define JDNS_UDP_MUL_OUT_MAX 9000
#define JDNS_UDP_MUL_IN_MAX 16384

uint64_t _callback_time_now(mdnsd d, void *arg)
{
    jdns_session_t *s = (jdns_session_t *)arg;
    (void)d;
    return (uint64_t)jdns_now(s);
}

int _callback_rand_int(mdnsd d, void *arg)
{
    jdns_session_t *s = (jdns_session_t *)arg;
    (void)d;
    return s->cb.rand_int(s, s->cb.app);
}

//----------------------------------------------------------------------------
// jdns - multicast
//----------------------------------------------------------------------------
static jdns_rr_t *_mdnsda2rr(mdnsda a)
{
    jdns_rr_t *rr;

    if(a->type == JDNS_RTYPE_ANY || (a->type == JDNS_RTYPE_MX && !a->rdname))
        return 0;

    // for AAAA, TXT and HINFO, run the raw rdata through jdns_rr's parser
    if(a->type == JDNS_RTYPE_AAAA || a->type == JDNS_RTYPE_TXT || a->type == JDNS_RTYPE_HINFO)
    {
        jdns_packet_resource_t *pr = jdns_packet_resource_new();
        pr->qname = jdns_string_new();
        jdns_string_set_cstr(pr->qname, (const char *)a->name);
        pr->qtype = a->type;
        pr->qclass = 0x0001; // class is always 1 for us
        if(a->ttl == 0)
            pr->ttl = 0;
        else
            pr->ttl = a->real_ttl;
        pr->rdata = jdns_copy_array(a->rdata, a->rdlen);
        pr->rdlength = a->rdlen;

        // we don't need a reference for these types
        rr = jdns_rr_from_resource(pr, 0);
        jdns_packet_resource_delete(pr);
    }
    // else, pull the values out of 'a' directly
    else
    {
        rr = jdns_rr_new();
        rr->owner = _ustrdup(a->name);
        rr->qclass = 0x0001; // class is always 1 for us
        if(a->ttl == 0)
            rr->ttl = 0;
        else
            rr->ttl = a->real_ttl;

        switch(a->type)
        {
            case JDNS_RTYPE_A:
            {
                jdns_address_t *addr = jdns_address_new();
                jdns_address_set_ipv4(addr, a->ip);
                jdns_rr_set_A(rr, addr);
                jdns_address_delete(addr);
                break;
            }
            case JDNS_RTYPE_AAAA:
            {
                // covered earlier
                break;
            }
            case JDNS_RTYPE_MX:
            {
                jdns_rr_set_MX(rr, a->rdname, a->srv.priority);
                break;
            }
            case JDNS_RTYPE_SRV:
            {
                jdns_rr_set_SRV(rr, a->rdname, a->srv.port, a->srv.priority, a->srv.weight);
                break;
            }
            case JDNS_RTYPE_CNAME:
            {
                jdns_rr_set_CNAME(rr, a->rdname);
                break;
            }
            case JDNS_RTYPE_PTR:
            {
                jdns_rr_set_PTR(rr, a->rdname);
                break;
            }
            case JDNS_RTYPE_TXT:
            {
                // covered earlier
                break;
            }
            case JDNS_RTYPE_HINFO:
            {
                // covered earlier
                break;
            }
            case JDNS_RTYPE_NS:
            {
                jdns_rr_set_NS(rr, a->rdname);
                break;
            }
            default:
            {
                jdns_rr_set_record(rr, a->type, a->rdata, a->rdlen);
                break;
            }
        }
    }

    return rr;
}

static void deliver_multicast_answer(jdns_session_t *s, int req_id, const jdns_rr_t *rr)
{
    jdns_event_t *event = jdns_event_new();
    event->type = JDNS_EVENT_RESPONSE;
    event->id = req_id;
    event->status = JDNS_STATUS_SUCCESS;
    event->response = jdns_response_new();
    jdns_response_append_answer(event->response, rr);
    _append_event(s, event);
}

static int _multicast_query_ans(mdnsda a, void *arg)
{
    int n;
    // The same record can satisfy both ANY and a type-specific subscription.
    // mdnsd already matched this callback to the correct one.
    query_t *q = (query_t *)arg;
    jdns_rr_t *rr = _mdnsda2rr(a);
    if(!rr)
        return 0;
    for(n = 0; n < q->req_ids_count; ++n)
    {
        // A listener joining during the grace period did not see the
        // retired value. Only it needs a rescue, only earlier listeners
        // need the final removal. Both events can share a clock tick.
        if(a->retired_at && (q->mul_joined[n] >= a->retired_at) != (a->ttl != 0))
            continue;
        deliver_multicast_answer(q->mul_session, q->req_ids[n], rr);
    }
    jdns_rr_delete(rr);
    return 0;
}

query_t *_get_multicast_query(jdns_session_t *s, const unsigned char *qname, int qtype)
{
    int n;
    query_t *q;
    jdns_string_t *str;

    // check for existing queries
    for(n = 0; n < s->queries->count; ++n)
    {
        q = (query_t *)s->queries->item[n];
        if(jdns_domain_cmp(q->qname, qname) && q->qtype == qtype)
        {
            str = _make_printable_cstr((const char *)q->qname);
            _debug_line(s, "[%d] reusing query for: [%s] [%s]", q->id, _qtype2str(qtype), str->data);
            jdns_string_delete(str);
            return q;
        }
    }

    q = query_new();
    q->id = get_next_qid(s);
    q->qname = _ustrdup(qname);
    q->qtype = qtype;
    q->step = 0;
    q->mul_session = s;
    list_insert(s->queries, q, -1);

    str = _make_printable_cstr((const char *)q->qname);
    _debug_line(s, "[%d] querying: [%s] [%s]", q->id, _qtype2str(qtype), str->data);
    jdns_string_delete(str);
    return q;
}

int _multicast_query(jdns_session_t *s, const unsigned char *name, int qtype)
{
    query_t *q;
    int req_id;
    jdns_string_t *str;

    str = _make_printable_cstr((const char *)name);
    _debug_line(s, "query input: [%s]", str->data);
    jdns_string_delete(str);

    // Deliver any pending removals only to subscribers that saw the records.
    mdnsd_expire(s->mdns);
    q = _get_multicast_query(s, name, qtype);
    req_id = get_next_req_id(s);
    if(!query_add_req_id(q, req_id))
    {
        if(!q->req_ids_count)
            list_remove(s->queries, q);
        return -1;
    }

    // start the mdnsd_query if necessary
    if(q->step == 0)
    {
        q->step = 1;
        mdnsd_query(s->mdns, (char *)q->qname, q->qtype, _multicast_query_ans, q);
    }
    else
    {
        // Replay only the daemon's current cache to the new listener. Keeping
        // a second list here duplicated refreshes and survived interface resets.
        mdnsda a = 0;
        while((a = mdnsd_list(s->mdns, (char *)q->qname, q->qtype, a)) != 0)
        {
            jdns_rr_t *rr = _mdnsda2rr(a);
            if(rr)
            {
                deliver_multicast_answer(s, req_id, rr);
                jdns_rr_delete(rr);
            }
        }
    }
    return req_id;
}

void _multicast_cancel(jdns_session_t *s, int req_id)
{
    int n;
    for(n = 0; n < s->queries->count; ++n)
    {
        query_t *q = (query_t *)s->queries->item[n];
        if(query_have_req_id(q, req_id))
        {
            query_remove_req_id(q, req_id);

            // if no one else is depending on this request, then take action
            if(q->req_ids_count == 0)
            {
                mdnsd_query(s->mdns, (char *)q->qname, q->qtype, NULL, 0);
                list_remove(s->queries, q);
            }
            break;
        }
    }
}

static void report_published(jdns_session_t *s, published_item_t *pub)
{
    jdns_event_t *event;
    jdns_string_t *str;

    if(pub->reported)
        return;
    pub->reported = 1;
    str = _make_printable_cstr((char *)pub->qname);
    _debug_line(s, "published name %s for type %d", str->data, pub->qtype);
    jdns_string_delete(str);

    event = jdns_event_new();
    event->type = JDNS_EVENT_PUBLISH;
    event->id = pub->id;
    event->status = JDNS_STATUS_SUCCESS;
    _append_event(s, event);
}

// An unread success for a unique publication belongs to the old probe.
// A success the application already saw remains valid for this operation.
static void revoke_pending_success(jdns_session_t *s, published_item_t *pub)
{
    int n;
    for(n = s->events->count - 1; n >= 0; --n)
    {
        event_t *e = (event_t *)s->events->item[n];
        if(e->event->type == JDNS_EVENT_PUBLISH && e->event->id == pub->id
           && e->event->status == JDNS_STATUS_SUCCESS)
        {
            list_remove(s->events, e);
            pub->reported = 0;
        }
    }
}

void _multicast_pubresult(int result, char *name, int type, void *arg)
{
    jdns_session_t *s;
    published_item_t *pub;
    jdns_event_t *event;
    int n;

    s = (jdns_session_t *)arg;

    // find the associated pub item
    pub = 0;
    for(n = 0; n < s->published->count; ++n)
    {
        published_item_t *i = (published_item_t *)s->published->item[n];
        if(jdns_domain_cmp(i->qname, (const unsigned char *)name) && i->qtype == type)
        {
            pub = i;
            break;
        }
    }

    // note: this can't happen, but we'll check anyway
    if(!pub)
    {
        _debug_line(s, "no such multicast published item");
        return;
    }

    if(result == MDNSD_REPROBING)
        revoke_pending_success(s, pub);
    else if(result == 1)
        report_published(s, pub);
    else
    {
        jdns_string_t *str = _make_printable_cstr(name);
        revoke_pending_success(s, pub);
        _debug_line(s, "publication failed for %s type %d", str->data, type);
        jdns_string_delete(str);

        event = jdns_event_new();
        event->type = JDNS_EVENT_PUBLISH;
        event->id = pub->id;
        event->status = result < 0 ? JDNS_STATUS_ERROR : JDNS_STATUS_CONFLICT;
        _append_event_and_hold_id(s, event);

        list_remove(s->published, pub);
    }
}

static jdns_string_t *_create_text(const jdns_stringlist_t *texts)
{
    jdns_string_t *out;
    int n;
    int total;
    unsigned char *buf;

    buf = 0;
    total = 0;
    for(n = 0; n < texts->count; ++n)
        total += texts->item[n]->size + 1;
    if(total > 0)
    {
        int at = 0;
        buf = (unsigned char *)malloc(total);
        for(n = 0; n < texts->count; ++n)
        {
            unsigned int len = texts->item[n]->size;
            buf[at++] = len;
            memcpy(buf + at, texts->item[n]->data, len);
            at += len;
        }
    }

    out = jdns_string_new();
    if(buf)
    {
        out->data = buf;
        out->size = total;
    }
    else
    {
        // RFC 6763 section 6: an empty TXT record is one empty character
        // string, not zero octets of RDATA.
        const unsigned char empty = 0;
        jdns_string_set(out, &empty, 1);
    }
    return out;
}

static void _publish_applyrr_unknown(jdns_session_t *s, mdnsdr r, const jdns_rr_t *rr)
{
    // Unsupported or explicitly raw records carry their own RDATA.
    mdnsd_set_raw(s->mdns, r, (char *)rr->rdata, rr->rdlength);
}

static int _publish_applyrr(jdns_session_t *s, mdnsdr r, const jdns_rr_t *rr)
{
    if(!rr->haveKnown)
    {
        _publish_applyrr_unknown(s, r, rr);
        return 1;
    }

    switch(rr->type)
    {
        case JDNS_RTYPE_A:
        {
            uint32_t ip_net = htonl((uint32_t)rr->data.address->addr.v4);
            mdnsd_set_raw(s->mdns, r, (char *)&ip_net, 4);
            break;
        }
        case JDNS_RTYPE_AAAA:
        {
            mdnsd_set_raw(s->mdns, r, (char *)rr->data.address->addr.v6, 16);
            break;
        }
        case JDNS_RTYPE_MX:
        {
            mdnsd_set_srv(s->mdns, r, rr->data.server->priority, 0, 0, (char *)rr->data.server->name);
            break;
        }
        case JDNS_RTYPE_SRV:
        {
            mdnsd_set_srv(s->mdns, r, rr->data.server->priority, rr->data.server->weight, rr->data.server->port, (char *)rr->data.server->name);
            break;
        }
        case JDNS_RTYPE_NS:
        case JDNS_RTYPE_CNAME:
        {
            mdnsd_set_host(s->mdns, r, (char *)rr->data.name);
            break;
        }
        case JDNS_RTYPE_PTR:
        {
            mdnsd_set_host(s->mdns, r, (char *)rr->data.name);
            break;
        }
        case JDNS_RTYPE_TXT:
        {
            jdns_string_t *out = _create_text(rr->data.texts);
            mdnsd_set_raw(s->mdns, r, (char *)out->data, out->size);
            jdns_string_delete(out);
            break;
        }
        case JDNS_RTYPE_HINFO:
        {
            jdns_string_t *out;
            jdns_stringlist_t *list;

            list = jdns_stringlist_new();
            jdns_stringlist_append(list, rr->data.hinfo.cpu);
            jdns_stringlist_append(list, rr->data.hinfo.os);
            out = _create_text(list);
            jdns_stringlist_delete(list);

            mdnsd_set_raw(s->mdns, r, (char *)out->data, out->size);
            jdns_string_delete(out);
            break;
        }
        default:
        {
            _publish_applyrr_unknown(s, r, rr);
            break;
        }
    }

    return 1;
}

// Use the same presentation as imported names for hashing, owner and
// target comparisons. Do not change the caller's record or raw RDATA.
static int normalize_name(unsigned char **name)
{
    jdns_string_t *normalized;
    if(!strchr((const char *)*name, '\\'))
        return 1;
    normalized = jdns_packet_query_name(*name);
    if(!normalized)
        return 0;
    jdns_free(*name);
    *name = normalized->data;
    normalized->data = NULL;
    jdns_string_delete(normalized);
    return 1;
}

static jdns_rr_t *copy_publication(const jdns_rr_t *source)
{
    jdns_rr_t *rr;
    unsigned char **target = NULL;

    // A zero TTL is reserved for withdrawal. Sending one would free the
    // daemon's record while its publication ID was still active.
    if(source->ttl <= 0 || source->type == JDNS_RTYPE_ANY || !jdns_rr_verify(source))
        return NULL;
    rr = jdns_rr_copy(source);
    if(rr->haveKnown)
    {
        if(rr->type == JDNS_RTYPE_SRV || rr->type == JDNS_RTYPE_MX)
            target = &rr->data.server->name;
        else if(rr->type == JDNS_RTYPE_PTR || rr->type == JDNS_RTYPE_NS || rr->type == JDNS_RTYPE_CNAME)
            target = &rr->data.name;
    }
    if(!normalize_name(&rr->owner) || (target && !normalize_name(target)))
    {
        jdns_rr_delete(rr);
        return NULL;
    }
    return rr;
}

static int duplicate_publication(jdns_session_t *s, int mode, const jdns_rr_t *rr, const published_item_t *except)
{
    int n;
    for(n = 0; n < s->published->count; ++n)
    {
        published_item_t *i = (published_item_t *)s->published->item[n];
        if(i == except || i->qtype != rr->type || !jdns_domain_cmp(i->qname, rr->owner))
            continue;
        // Distinct service instances may share a DNS-SD PTR owner.
        if(mode == JDNS_PUBLISH_SHARED && i->mode == JDNS_PUBLISH_SHARED
           && rr->type == JDNS_RTYPE_PTR && rr->haveKnown && i->rr->haveKnown
           && !jdns_domain_cmp(i->rr->data.name, rr->data.name))
            continue;
        return 1;
    }
    return 0;
}

int _multicast_publish(jdns_session_t *s, int mode, const jdns_rr_t *source)
{
    mdnsdr r = NULL;
    published_item_t *pub;
    int next_id = get_next_req_id(s);
    jdns_event_t *event;
    jdns_rr_t *rr = NULL;

    if(mode != JDNS_PUBLISH_SHARED && mode != JDNS_PUBLISH_UNIQUE)
        goto error;
    rr = copy_publication(source);
    if(!rr || duplicate_publication(s, mode, rr, NULL))
        goto error;

    if(mode == JDNS_PUBLISH_UNIQUE)
        r = mdnsd_unique(s->mdns, (char *)rr->owner, rr->type, rr->ttl, _multicast_pubresult, s);
    else
        r = mdnsd_shared(s->mdns, (char *)rr->owner, rr->type, rr->ttl);

    if(!_publish_applyrr(s, r, rr))
        goto error;

    pub = published_item_new();
    pub->id = next_id;
    pub->mode = mode;
    pub->qname = _ustrdup(rr->owner);
    pub->qtype = rr->type;
    pub->rec = r;
    pub->rr = rr;
    list_insert(s->published, pub, -1);

    // mdnsd doesn't report publish events for shared, so do that here
    if(mode == JDNS_PUBLISH_SHARED)
        report_published(s, pub);

    return pub->id;

error:
    jdns_rr_delete(rr);
    _debug_line(s, "attempt to publish record, malformed, unsupported, or duplicate type");

    if(r)
    {
        // don't publish
        mdnsd_done(s->mdns, r);
    }

    // send an error to the app
    event = jdns_event_new();
    event->type = JDNS_EVENT_PUBLISH;
    event->id = next_id;
    event->status = JDNS_STATUS_ERROR;
    _append_event_and_hold_id(s, event);

    return next_id;
}

void _multicast_update_publish(jdns_session_t *s, int id, const jdns_rr_t *source)
{
    jdns_rr_t *rr;
    mdnsdr r;
    published_item_t *pub;
    int n;

    pub = 0;
    for(n = 0; n < s->published->count; ++n)
    {
        published_item_t *i = (published_item_t *)s->published->item[n];
        if(i->id == id)
        {
            pub = i;
            break;
        }
    }
    if(!pub)
        return;

    // An update cannot change the identity of the published RRset.
    rr = copy_publication(source);
    if(!rr || rr->type != pub->qtype || !jdns_domain_cmp(rr->owner, pub->qname)
       || duplicate_publication(s, pub->mode, rr, pub))
    {
        jdns_rr_delete(rr);
        return;
    }

    r = pub->rec;

    // We still own a unique name: update it in place using cache-flush.
    // Releasing it and probing again can mistake our looped-back goodbye
    // (or an old cached answer from another browser) for a name conflict.
    if(pub->mode == JDNS_PUBLISH_SHARED)
    {
        mdnsd_done(s->mdns, r);
        r = mdnsd_shared(s->mdns, (char *)pub->rr->owner, pub->rr->type, rr->ttl);
    }
    pub->rec = r;
    mdnsd_set_ttl(r, rr->ttl);

    if(!_publish_applyrr(s, r, rr))
    {
        jdns_rr_delete(rr);
        _debug_line(s, "attempt to update_publish an unsupported type");
        return;
    }
    jdns_rr_delete(pub->rr);
    pub->rr = rr; // interface refreshes must retain the new value
}

void _multicast_cancel_publish(jdns_session_t *s, int id)
{
    int n;
    for(n = 0; n < s->published->count; ++n)
    {
        published_item_t *i = (published_item_t *)s->published->item[n];
        if(i->id == id)
        {
            mdnsd_done(s->mdns, i->rec);
            list_remove(s->published, i);
            break;
        }
    }
}

void _multicast_flush(jdns_session_t *s)
{
    int n;

    // to flush, we make like our queries and published items are all new.
    // we'll do this by destroying/creating the mdnsd object again (so it
    // is fresh) and then reapply all queries and published items to it.

    // An answer may still be in the event queue when the interface goes
    // away. Discard it together with the cache it came from.
    for(n = s->events->count - 1; n >= 0; --n)
    {
        event_t *e = (event_t *)s->events->item[n];
        if(e->event->type == JDNS_EVENT_RESPONSE && e->event->status == JDNS_STATUS_SUCCESS)
            list_remove(s->events, e);
    }

    // start over with mdnsd
    mdnsd_free(s->mdns);
    s->mdns = mdnsd_new(0x0001, 1000, s->port, _callback_time_now, _callback_rand_int, s);

    // attempt to publish again
    for(n = 0; n < s->published->count; ++n)
    {
        published_item_t *i;
        mdnsdr r;

        i = (published_item_t *)s->published->item[n];
        if(i->mode == JDNS_PUBLISH_UNIQUE)
        {
            revoke_pending_success(s, i);
            r = mdnsd_unique(s->mdns, (char *)i->rr->owner, i->rr->type, i->rr->ttl, _multicast_pubresult, s);
        }
        else
            r = mdnsd_shared(s->mdns, (char *)i->rr->owner, i->rr->type, i->rr->ttl);
        _publish_applyrr(s, r, i->rr);
        i->rec = r;
    }

    // restore the queries
    for(n = 0; n < s->queries->count; ++n)
    {
        query_t *q = (query_t *)s->queries->item[n];

        // All surviving subscribers predate the new daemon's empty cache.
        memset(q->mul_joined, 0, q->req_ids_count * sizeof(*q->mul_joined));
        mdnsd_query(s->mdns, (char *)q->qname, q->qtype, _multicast_query_ans, q);
    }
}

int jdns_step_multicast(jdns_session_t *s)
{
    uint64_t delay;
    struct mytimeval *tv;
    jdns_packet_t *packet;

    if(s->shutdown == 1)
        mdnsd_shutdown(s->mdns);

    while(s->handle_writable)
    {
        jdns_address_t *addr;
        unsigned short port;
        int result = MDNSD_WRITE_ERROR;
        if(!mdnsd_out(s->mdns, &packet, &addr, &port))
            break;
        if(jdns_packet_export(packet, JDNS_UDP_MUL_OUT_MAX))
        {
            const jdns_address_t *dest = addr ? addr : s->maddr;
            if(!addr)
                port = s->port;
            _debug_line(s, "SEND %s:%d (size=%d)", dest->c_str, port, packet->raw_size);
            _print_hexdump(s, packet->raw_data, packet->raw_size);
            result = s->datagram.transport_write(s, s->cb.app, s->handle, dest, port,
                                                  packet->raw_data, packet->raw_size)
                ? MDNSD_WRITE_SENT : MDNSD_WRITE_BLOCKED;
        }
        else
            _debug_line(s, "outgoing packet export error, not sending");

        // mdnsd keeps unsent work in its original queues. If writing blocks,
        // regenerate the datagram with live registrations and TTLs on wakeup.
        mdnsd_out_result(s->mdns, packet, addr != NULL, result);
        jdns_address_delete(addr);
        jdns_packet_delete(packet);
        if(result == MDNSD_WRITE_BLOCKED)
            s->handle_writable = 0;
    }

    if(s->shutdown == 1)
    {
        jdns_event_t *event = jdns_event_new();
        event->type = JDNS_EVENT_SHUTDOWN;
        _append_event(s, event);
        s->shutdown = 2;
        return 0;
    }

    if(s->handle_readable)
    {
        while(1)
        {
            unsigned char buf[JDNS_UDP_MUL_IN_MAX];
            int bufsize = JDNS_UDP_MUL_IN_MAX;
            int ret;
            jdns_address_t *addr;
            int port = 0;
            jdns_response_t *r;

            addr = jdns_address_new();
            ret = s->datagram.transport_read(s, s->cb.app, s->handle, addr, &port, buf, &bufsize);

            // no packet?
            if(ret == 0)
            {
                s->handle_readable = 0;
                jdns_address_delete(addr);
                break;
            }

            if(port <= 0 || port > 65535 || bufsize < 0 || bufsize > (int)sizeof(buf))
            {
                jdns_address_delete(addr);
                continue;
            }
            _debug_line(s, "RECV %s:%d (size=%d)", addr->c_str, port, bufsize);
            _print_hexdump(s, buf, bufsize);

            if(!jdns_packet_import_complete(&packet, buf, bufsize))
            {
                _debug_line(s, "error parsing packet / too large");

                jdns_address_delete(addr);
                continue;
            }

            // Only queries can come from a legacy resolver's ephemeral port.
            // Reject unsupported messages before processing any embedded RRs
            // (RFC 6762 sections 6, 18.3 and 18.11).
            if((packet->opts.qr && port != s->port) || packet->opts.opcode || packet->opts.rcode)
            {
                jdns_packet_delete(packet);
                jdns_address_delete(addr);
                continue;
            }
            _print_packet(s, packet);

            r = mdns_packet_response(packet);
            _print_records(s, r, 0);

            mdnsd_in(s->mdns, packet, r, addr, (unsigned short)port);

            jdns_address_delete(addr);
            jdns_packet_delete(packet);
            jdns_response_delete(r);
        }
    }

    tv = mdnsd_sleep(s->mdns, s->handle_writable);
    delay = tv->tv_sec * 1000 + tv->tv_usec / 1000;
    // Avoid early wakeups without wrapping the public signed timer.
    s->next_timer = delay > INT_MAX - 2 ? INT_MAX : (int)delay + 2;
    // Always listen for incoming datagrams, including when output is blocked.
    return JDNS_STEP_TIMER | JDNS_STEP_HANDLE;
}
