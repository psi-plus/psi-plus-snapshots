/* DNS Push client on one authenticated DSO connection. SPDX-License-Identifier: MIT */
#include "jdns_p.h"
#include "jdns_push.h"

enum {
    KEEPALIVE = 1, RETRY = 2, PADDING = 3,
    SUBSCRIBE = 0x40, PUSH = 0x41, UNSUBSCRIBE = 0x42, RECONFIRM = 0x43,
    MAX_PUSH = 16382, REQUEST_TIMEOUT = 30000, DEFAULT_INTERVAL = 15000,
    UNSUPPORTED = 3600000, MAX_SUBSCRIPTIONS = 1024
};

typedef struct subscription {
    struct subscription *next, *bucket_next;
    jdns_string_t *name;
    unsigned short id, type, qclass;
    int active, cancelled;
    int64_t deadline;
} subscription_t;

struct jdns_push {
    subscription_t *head, *by_id[64];
    unsigned short sequence, keep_id;
    int established, closed, count;
    uint32_t inactivity, keepalive;
    int64_t keep_deadline, last_message, idle_since, blocked_until;
};

static unsigned short get16(const unsigned char *p)
{
    return (unsigned short)((p[0] << 8) | p[1]);
}

static uint32_t get32(const unsigned char *p)
{
    return ((uint32_t)get16(p) << 16) | get16(p + 2);
}

static void put16(unsigned char *p, unsigned short n)
{
    p[0] = (unsigned char)(n >> 8);
    p[1] = (unsigned char)n;
}

static void put32(unsigned char *p, uint32_t n)
{
    put16(p, (unsigned short)(n >> 16));
    put16(p + 2, (unsigned short)n);
}

static jdns_push_event_t *event_new(jdns_push_kind_t kind, unsigned short id)
{
    jdns_push_event_t *e = (jdns_push_event_t *)calloc(1, sizeof(*e));
    e->kind = kind;
    e->id = id;
    return e;
}

void jdns_push_event_delete(jdns_push_event_t *e)
{
    int i;
    if(!e)
        return;
    for(i = 0; i < e->count; ++i)
        jdns_rr_delete(e->changes[i].record);
    free(e->changes);
    jdns_string_delete(e->wire);
    free(e);
}

jdns_push_t *jdns_push_new(void)
{
    jdns_push_t *s = (jdns_push_t *)calloc(1, sizeof(*s));
    if(s)
        s->inactivity = s->keepalive = DEFAULT_INTERVAL;
    return s;
}

static void remove_sub(jdns_push_t *s, subscription_t **link, int64_t now)
{
    subscription_t *sub = *link;
    subscription_t **slot = &s->by_id[sub->id % 64];
    while(*slot != sub)
        slot = &(*slot)->bucket_next;
    *slot = sub->bucket_next;
    *link = sub->next;
    jdns_string_delete(sub->name);
    free(sub);
    if(!--s->count)
        s->idle_since = now;
}

void jdns_push_delete(jdns_push_t *s)
{
    if(s) {
        while(s->head)
            remove_sub(s, &s->head, 0);
        free(s);
    }
}

static subscription_t **lookup(jdns_push_t *s, unsigned short id)
{
    subscription_t **link = &s->head;
    while(*link && (*link)->id != id)
        link = &(*link)->next;
    return link;
}

static unsigned short allocate_id(jdns_push_t *s)
{
    // The subscription bound guarantees a free nonzero ID, even on wrap.
    do {
        ++s->sequence;
    } while(!s->sequence || s->sequence == s->keep_id || *lookup(s, s->sequence));
    return s->sequence;
}

static jdns_push_event_t *finish(jdns_push_t *s, jdns_push_kind_t kind, int code, uint32_t delay)
{
    jdns_push_event_t *e = event_new(kind, 0);
    e->rcode = code;
    e->retry_ms = delay;
    s->closed = 1;
    return e;
}

static jdns_push_event_t *send_message(jdns_push_t *s, int64_t now, unsigned short id,
                                       int response, int code, int type, int len)
{
    jdns_push_event_t *e = event_new(JDNS_PUSH_SEND, id);
    int size = type ? 16 + len : 12;
    unsigned char *p = (unsigned char *)calloc(1, size + 1);
    e->wire = jdns_string_new();
    e->wire->data = p;
    e->wire->size = size;
    put16(p, id);
    p[2] = response ? 0xb0 : 0x30;
    p[3] = (unsigned char)code;
    if(type) {
        put16(p + 12, (unsigned short)type);
        put16(p + 14, (unsigned short)len);
    }
    s->last_message = now;
    if(type != KEEPALIVE)
        s->idle_since = now;
    return e;
}

static int valid_time(int64_t now)
{
    return now >= 0 && now <= INT64_MAX - UINT32_MAX;
}

jdns_push_event_t *jdns_push_step(jdns_push_t *s, int64_t now, int *wait_ms)
{
    subscription_t *sub;
    int64_t next = INT64_MAX;
    if(!wait_ms)
        return NULL;
    *wait_ms = -1;
    if(!s || s->closed || !valid_time(now))
        return NULL;
    if(s->established && !s->count && s->inactivity != UINT32_MAX) {
        next = s->idle_since + s->inactivity;
        if(now >= next)
            return finish(s, JDNS_PUSH_CLOSE, 0, 0);
    }
    for(sub = s->head; sub; sub = sub->next) {
        if(!sub->active && sub->deadline < next)
            next = sub->deadline;
    }
    if(s->keep_id && s->keep_deadline < next)
        next = s->keep_deadline;
    if(now >= next)
        return finish(s, JDNS_PUSH_ABORT, 0, UNSUPPORTED);
    if(!s->keep_id && s->keepalive != UINT32_MAX) {
        int64_t due = s->last_message + s->keepalive;
        if(!s->established || now >= due) {
            jdns_push_event_t *e;
            s->keep_id = allocate_id(s);
            s->keep_deadline = now + (s->established && s->keepalive < REQUEST_TIMEOUT
                                      ? s->keepalive : REQUEST_TIMEOUT);
            e = send_message(s, now, s->keep_id, 0, 0, KEEPALIVE, 8);
            put32(e->wire->data + 16, DEFAULT_INTERVAL);
            put32(e->wire->data + 20, DEFAULT_INTERVAL);
            *wait_ms = 0;
            return e;
        }
        if(due < next)
            next = due;
    }
    if(next != INT64_MAX)
        *wait_ms = next - now > INT_MAX ? INT_MAX : (int)(next - now);
    return NULL;
}

jdns_string_t *jdns_push_name(const unsigned char *name)
{
    return name && *name ? jdns_packet_query_name(name) : NULL;
}

static jdns_push_event_t *question(jdns_push_t *s, int64_t now, unsigned short id, const jdns_string_t *name,
                                   unsigned short type, unsigned short qclass, const unsigned char *data, int size)
{
    unsigned char wire[256];
    int n = jdns_packet_encode_name(name, wire);
    jdns_push_event_t *e;
    unsigned char *p;
    if(n < 1 || size < 0 || size > 65535 - 20 - n || (size && !data))
        return NULL;
    e = send_message(s, now, id, 0, 0, id ? SUBSCRIBE : RECONFIRM, n + 4 + size);
    p = e->wire->data + 16;
    memcpy(p, wire, n);
    put16(p + n, type);
    put16(p + n + 2, qclass);
    if(size)
        memcpy(p + n + 4, data, size);
    return e;
}

jdns_push_event_t *jdns_push_subscribe(jdns_push_t *s, int64_t now, const unsigned char *owner,
                                        unsigned short type, unsigned short qclass)
{
    subscription_t *sub;
    jdns_string_t *name;
    jdns_push_event_t *e;
    if(!s || s->closed || !s->established || !valid_time(now) || now < s->blocked_until
       || !type || !qclass || s->count >= MAX_SUBSCRIPTIONS)
        return NULL;
    name = jdns_push_name(owner);
    if(!name)
        return NULL;
    for(sub = s->head; sub; sub = sub->next) {
        if(!sub->cancelled && sub->type == type && sub->qclass == qclass
           && jdns_domain_cmp(sub->name->data, name->data)) {
            jdns_string_delete(name);
            return NULL;
        }
    }
    e = question(s, now, allocate_id(s), name, type, qclass, NULL, 0);
    if(!e) {
        jdns_string_delete(name);
        return NULL;
    }
    sub = (subscription_t *)calloc(1, sizeof(*sub));
    sub->name = name;
    sub->id = e->id;
    sub->type = type;
    sub->qclass = qclass;
    sub->deadline = now + REQUEST_TIMEOUT;
    sub->next = s->head;
    s->head = sub;
    sub->bucket_next = s->by_id[sub->id % 64];
    s->by_id[sub->id % 64] = sub;
    ++s->count;
    return e;
}

jdns_push_event_t *jdns_push_unsubscribe(jdns_push_t *s, int64_t now, unsigned short id)
{
    subscription_t **link;
    jdns_push_event_t *e;
    if(!s || s->closed || !valid_time(now))
        return NULL;
    link = lookup(s, id);
    if(!*link || (*link)->cancelled)
        return NULL;
    // A cancelled SUBSCRIBE still has exactly one outstanding response.
    if((*link)->active)
        remove_sub(s, link, now);
    else
        (*link)->cancelled = 1;
    e = send_message(s, now, 0, 0, 0, UNSUBSCRIBE, 2);
    put16(e->wire->data + 16, id);
    return e;
}

static int matches(const subscription_t *sub, const jdns_push_change_t *change)
{
    const jdns_rr_t *rr = change->record;
    return sub->active && jdns_domain_cmp(sub->name->data, rr->owner)
        && (change->operation == JDNS_PUSH_REMOVE_NAME || sub->qclass == 255 || sub->qclass == rr->qclass)
        && (change->operation == JDNS_PUSH_REMOVE_NAME || change->operation == JDNS_PUSH_REMOVE_CLASS
            || sub->type == 255 || sub->type == rr->type || rr->type == JDNS_RTYPE_CNAME);
}

int jdns_push_matches(const jdns_push_t *s, unsigned short id, const jdns_push_change_t *change)
{
    const subscription_t *sub;
    if(!s || s->closed || !change || !change->record || !change->record->owner)
        return 0;
    for(sub = id ? s->by_id[id % 64] : s->head; sub; sub = id ? sub->bucket_next : sub->next) {
        if((!id || id == sub->id) && matches(sub, change))
            return 1;
    }
    return 0;
}

jdns_push_event_t *jdns_push_reconfirm(jdns_push_t *s, int64_t now, const jdns_rr_t *rr)
{
    jdns_push_change_t change;
    jdns_string_t *name;
    jdns_push_event_t *e;
    jdns_rr_t copy;
    if(!rr || !valid_time(now) || rr->type <= 0 || rr->type > 65535 || rr->type == 255
       || rr->qclass <= 0 || rr->qclass > 65535 || rr->qclass == 255)
        return NULL;
    name = jdns_push_name(rr->owner);
    if(!name)
        return NULL;
    copy = *rr;
    copy.owner = name->data;
    change.record = &copy;
    change.operation = JDNS_PUSH_ADD;
    e = jdns_push_matches(s, 0, &change)
        ? question(s, now, 0, name, (unsigned short)rr->type, (unsigned short)rr->qclass, rr->rdata, rr->rdlength)
        : NULL;
    jdns_string_delete(name);
    return e;
}

/* Decode only the primary TLV. Offsets are relative to the DNS header,
 * never to the TLV or to the TLS stream's length field. */
static int decode_change(jdns_packet_t *packet, int *at, jdns_push_change_t *change)
{
    jdns_packet_resource_t r = {0};
    const unsigned char *p;
    uint32_t ttl;
    int result = 0;
    if(!jdns_packet_push_owner(packet, at, &r.qname))
        return 0;
    if(packet->raw_size - *at < 10)
        goto done;
    p = packet->raw_data + *at;
    r.qtype = get16(p);
    r.qclass = get16(p + 2);
    ttl = get32(p + 4);
    r.rdlength = get16(p + 8);
    *at += 10;
    if(r.rdlength > packet->raw_size - *at)
        goto done;
    r.rdata = packet->raw_data + *at;
    *at += r.rdlength;
    if(ttl == UINT32_MAX - 1) {
        jdns_rr_t *rr;
        if(r.rdlength)
            goto done;
        rr = change->record = jdns_rr_new();
        rr->owner = _ustrdup(r.qname->data);
        rr->type = r.qclass == 255 ? 0 : r.qtype;
        rr->qclass = r.qclass;
        change->operation = r.qclass == 255 ? JDNS_PUSH_REMOVE_NAME :
                            r.qtype == 255 ? JDNS_PUSH_REMOVE_CLASS : JDNS_PUSH_REMOVE_SET;
    } else {
        jdns_string_t *expanded;
        jdns_packet_t plain = {0};
        if(ttl > INT32_MAX && ttl != UINT32_MAX) {
            // Reserved TTL. Ignore this change, retaining any compression targets.
            expanded = jdns_packet_resource_data(&r, packet);
            jdns_string_delete(expanded);
            result = 1;
            goto done;
        }
        if(r.qclass == 255 || r.qtype == 255)
            goto done;
        change->operation = ttl == UINT32_MAX ? JDNS_PUSH_REMOVE : JDNS_PUSH_ADD;
        r.ttl = ttl == UINT32_MAX ? 0 : ttl;
        expanded = jdns_packet_resource_data(&r, packet);
        if(!expanded)
            goto done;
        r.rdata = expanded->data;
        r.rdlength = (unsigned short)expanded->size;
        plain.raw_data = r.rdata;
        plain.raw_size = r.rdlength;
        // Address encodings are class-specific (RFC 3597 section 3).
        if(r.qclass != 1 && (r.qtype == JDNS_RTYPE_A || r.qtype == JDNS_RTYPE_AAAA)) {
            jdns_rr_t *rr = change->record = jdns_rr_new();
            rr->owner = _ustrdup(r.qname->data);
            rr->type = r.qtype;
            rr->qclass = r.qclass;
            rr->ttl = (int)r.ttl;
            rr->rdlength = r.rdlength;
            rr->rdata = jdns_copy_array(r.rdata, r.rdlength);
        } else {
            change->record = jdns_rr_from_resource(&r, &plain);
        }
        jdns_string_delete(expanded);
        if(!change->record)
            goto done;
    }
    result = 1;
done:
    jdns_string_delete(r.qname);
    return result;
}

static jdns_push_event_t *updates(jdns_push_t *s, const unsigned char *data, int end)
{
    jdns_push_event_t *e = event_new(JDNS_PUSH_UPDATE, 0);
    jdns_packet_t packet = {0};
    int at = 16;
    packet.raw_size = end;
    packet.raw_data = (unsigned char *)data;
    packet.push_labels = (unsigned char *)calloc(end, 1);
    // A root label and the fixed fields take at least eleven octets.
    e->changes = (jdns_push_change_t *)calloc((end - at) / 11 + 1, sizeof(*e->changes));
    while(at < end) {
        jdns_push_change_t c = {0};
        if(!decode_change(&packet, &at, &c)) {
            free(packet.push_labels);
            jdns_push_event_delete(e);
            return finish(s, JDNS_PUSH_ABORT, 1, UNSUPPORTED);
        }
        if(jdns_push_matches(s, 0, &c))
            e->changes[e->count++] = c;
        else if(c.record)
            jdns_rr_delete(c.record);
    }
    free(packet.push_labels);
    return e;
}

static uint32_t retry_default(int code)
{
    if(code == 4 || code == 11)
        return UNSUPPORTED;
    return code == 2 ? 60000 : 300000;
}

jdns_push_event_t *jdns_push_receive(jdns_push_t *s, int64_t now, const unsigned char *p, int size)
{
    unsigned short id;
    int response, code, at = 12, first = -1, len = 0, padded = 0, has_retry = 0;
    uint32_t delay;
    if(!s || s->closed)
        return NULL;
    if(!p || size < 12 || size > 65535 || !valid_time(now) || (p[2] & 0x78) != 0x30)
        goto fatal;
    if(s->keep_id && now >= s->keep_deadline)
        return finish(s, JDNS_PUSH_ABORT, 0, UNSUPPORTED);
    id = get16(p);
    response = p[2] & 0x80;
    code = p[3] & 15;
    delay = retry_default(code);
    if((response && !id) || (!response && !s->established))
        goto fatal;
    s->last_message = now;
    if(get32(p + 4) || get32(p + 8)) {
        if(!response && id)
            return send_message(s, now, id, 1, 1, 0, 0);
        goto fatal;
    }
    while(at < size) {
        int type, n;
        if(size - at < 4)
            goto fatal;
        type = get16(p + at);
        n = get16(p + at + 2);
        if(n > size - at - 4)
            goto fatal;
        if(at == 12) {
            first = type;
            len = n;
        }
        if(type == KEEPALIVE) {
            if(at != 12 || n != 8 || (response ? id != s->keep_id : id != 0))
                goto fatal;
        } else if(type == RETRY) {
            if(has_retry || n != 4 || (response ? !code : (at != 12 || id)))
                goto fatal;
            delay = get32(p + at + 4);
            has_retry = 1;
        } else if(type == PADDING) {
            padded = 1;
        } else if(type == PUSH) {
            if(response || id || at != 12 || !n || size > MAX_PUSH)
                goto fatal;
        } else if(type == UNSUBSCRIBE || type == RECONFIRM || (type == SUBSCRIBE && !response)) {
            goto fatal;
        }
        // RFC 8765 section 6.2.2 explicitly ignores SUBSCRIBE in a response.
        at += 4 + n;
    }
    if(!response && first < 0)
        goto fatal;
    if(!response && id)
        return send_message(s, now, id, 1, 11, padded ? PADDING : 0, 0);
    if(!response && first == RETRY)
        return finish(s, JDNS_PUSH_CLOSE, code, delay);
    if(response && id == s->keep_id && code)
        return finish(s, JDNS_PUSH_CLOSE, code, delay);
    if(first == KEEPALIVE) {
        int initial = !s->established;
        uint32_t interval = get32(p + 20);
        if(interval < 10000)
            goto fatal;
        if(response)
            s->keep_id = 0;
        s->inactivity = get32(p + 16);
        s->keepalive = interval;
        if(s->keep_id && now + interval < s->keep_deadline)
            s->keep_deadline = now + interval;
        if(initial) {
            s->established = 1;
            s->idle_since = now;
            return event_new(JDNS_PUSH_READY, id);
        }
        if(!s->count && s->inactivity != UINT32_MAX && now >= s->idle_since + s->inactivity)
            return finish(s, JDNS_PUSH_CLOSE, 0, 0);
        return NULL;
    }
    if(!s->established || (response && id == s->keep_id))
        goto fatal;
    s->idle_since = now;
    if(!response) {
        if(first != PUSH)
            goto fatal;
        return updates(s, p, 16 + len);
    } else {
        subscription_t **link = lookup(s, id);
        subscription_t *sub = *link;
        if(!sub || (sub->active && !code) || (!sub->active && now >= sub->deadline))
            goto fatal;
        if(code && code != 9 && now + delay > s->blocked_until)
            s->blocked_until = now + delay;
        if(code || sub->cancelled) {
            int cancelled = sub->cancelled;
            jdns_push_event_t *e;
            remove_sub(s, link, now);
            if(cancelled && !code)
                return event_new(JDNS_PUSH_CANCELLED, id);
            e = event_new(JDNS_PUSH_REJECTED, id);
            e->rcode = code;
            e->retry_ms = delay;
            return e;
        }
        sub->active = 1;
        return event_new(JDNS_PUSH_ACCEPTED, id);
    }
fatal:
    return finish(s, JDNS_PUSH_ABORT, 1, UNSUPPORTED);
}
