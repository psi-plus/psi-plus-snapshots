/*
 * Copyright (C) 2005-2008  Justin Karneges
 * Copyright (C) 2020  Ivan Romanov <drizt72@zoho.eu>
 *
 * Permission is hereby granted, free of charge, to any person obtaining a
 * copy of this software and associated documentation files (the
 * "Software"), to deal in the Software without restriction, including
 * without limitation the rights to use, copy, modify, merge, publish,
 * distribute, sublicense, and/or sell copies of the Software, and to
 * permit persons to whom the Software is furnished to do so, subject to
 * the following conditions:
 *
 * The above copyright notice and this permission notice shall be included
 * in all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS
 * OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF
 * MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.
 * IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY
 * CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT,
 * TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE
 * SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
 */

#include "jdns_core_p.h"

#include <time.h>

#include "jdns_packet.h"
#include "jdns_mdnsd.h"

#define JDNS_UNICAST_OUT_MAX  512
#define JDNS_UNICAST_IN_MAX   16384
#define JDNS_TCP_IN_MAX       65535
#define JDNS_TCP_MAX_ACTIVE   32
#define JDNS_TCP_TIMEOUT_MS   5000

// cache no more than 7 days
#define JDNS_TTL_MAX          (86400 * 7)
#define JDNS_CACHE_MAX        16384
#define JDNS_CNAME_MAX        16
#define JDNS_QUERY_MAX        4096

//----------------------------------------------------------------------------
// util
//----------------------------------------------------------------------------

// declare this here, but implement it later after we define jdns_session_t


static unsigned char _hex_nibble(unsigned char c)
{
    if(c <= 9)
        return '0' + c;
    else if(c <= 15)
        return 'a' + (c - 10);
    else
        return '?';
}

static void _hex_byte(unsigned char c, unsigned char *dest)
{
    dest[0] = _hex_nibble((unsigned char)(c >> 4));
    dest[1] = _hex_nibble((unsigned char)(c & 0x0f));
}

static jdns_string_t *_make_printable(const unsigned char *str, int size)
{
    unsigned char *buf;
    int n, i;
    jdns_string_t *out;

    if(size == 0)
    {
        out = jdns_string_new();
        jdns_string_set_cstr(out, "");
        return out;
    }

    // make room for the largest possible result
    buf = (unsigned char *)malloc(size * 4);
    i = 0;
    for(n = 0; n < size; ++n)
    {
        unsigned char c = str[n];
        if(c == '\\')
        {
            buf[i++] = '\\';
            buf[i++] = '\\';
        }
        else if(c >= 0x20 && c < 0x7f)
        {
            buf[i++] = c;
        }
        else
        {
            buf[i++] = '\\';
            buf[i++] = 'x';
            _hex_byte(c, buf + i);
            i += 2;
        }
    }

    out = jdns_string_new();
    jdns_string_set(out, buf, i);
    free(buf);
    return out;
}

static jdns_string_t *_make_printable_str(const jdns_string_t *str)
{
    return _make_printable(str->data, str->size);
}

jdns_string_t *_make_printable_cstr(const char *str){
    size_t len = strlen(str);
    if(len > INT_MAX / 4)
        return 0; // _make_printable expands bytes into up to four characters
    return _make_printable((const unsigned char *)str, (int)len);
}

const char *_qtype2str(int qtype){
    const char *str;
    switch(qtype)
    {
        case JDNS_RTYPE_A:     str = "A";     break;
        case JDNS_RTYPE_AAAA:  str = "AAAA";  break;
        case JDNS_RTYPE_MX:    str = "MX";    break;
        case JDNS_RTYPE_SRV:   str = "SRV";   break;
        case JDNS_RTYPE_CNAME: str = "CNAME"; break;
        case JDNS_RTYPE_PTR:   str = "PTR";   break;
        case JDNS_RTYPE_TXT:   str = "TXT";   break;
        case JDNS_RTYPE_HINFO: str = "HINFO"; break;
        case JDNS_RTYPE_NS:    str = "NS";    break;
        case JDNS_RTYPE_ANY:   str = "ANY";   break;
        default:               str = "";      break;
    }
    return str;
}

static int _cmp_rdata(const jdns_rr_t *a, const jdns_rr_t *b)
{
    if(a->rdlength != b->rdlength)
        return 0;
    if(a->rdlength && memcmp(a->rdata, b->rdata, a->rdlength) != 0)
        return 0;
    return 1;
}

int _cmp_rr(const jdns_rr_t *a, const jdns_rr_t *b){
    if(a->type != b->type)
        return 0;
    if(!jdns_domain_cmp(a->owner, b->owner))
        return 0;
    switch(a->type)
    {
        case JDNS_RTYPE_A:
            if(!jdns_address_cmp(a->data.address, b->data.address))
                return 0;
            break;
        case JDNS_RTYPE_AAAA:
            if(!_cmp_rdata(a, b))
                return 0;
            break;
        case JDNS_RTYPE_MX:
            return a->data.server->priority == b->data.server->priority
                && jdns_domain_cmp(a->data.server->name, b->data.server->name);
        case JDNS_RTYPE_SRV:
            if(a->data.server->port != b->data.server->port
                || a->data.server->priority != b->data.server->priority
                || a->data.server->weight != b->data.server->weight
                || !jdns_domain_cmp(a->data.server->name, b->data.server->name)
            )
                return 0;
            break;
        case JDNS_RTYPE_CNAME:
            if(!jdns_domain_cmp(a->data.name, b->data.name))
                return 0;
            break;
        case JDNS_RTYPE_PTR:
            if(!jdns_domain_cmp(a->data.name, b->data.name))
                return 0;
            break;
        case JDNS_RTYPE_TXT:
            if(!_cmp_rdata(a, b))
                return 0;
            break;
        case JDNS_RTYPE_HINFO:
            if(!_cmp_rdata(a, b))
                return 0;
            break;
        case JDNS_RTYPE_NS:
            return jdns_domain_cmp(a->data.name, b->data.name);
        default:
            if(!_cmp_rdata(a, b))
                return 0;
            break;
    }
    return 1;
}

/* Deliver supplementary sections with this transaction only. Cache
 * admission is restricted to validated answers and SOA-derived denials. */
static void append_supplementary(const jdns_packet_t *packet, jdns_response_t *r, int classmask)
{
    int n;
    for(n = 0; n < packet->authorityRecords->count; ++n)
    {
        jdns_packet_resource_t *res = (jdns_packet_resource_t *)packet->authorityRecords->item[n];
        jdns_rr_t *rr;
        if((res->qclass & classmask) != 0x0001)
            continue;
        rr = jdns_rr_from_resource(res, packet);
        if(!rr)
            continue;
        jdns_response_append_authority(r, rr);
        jdns_rr_delete(rr);
    }
    for(n = 0; n < packet->additionalRecords->count; ++n)
    {
        jdns_packet_resource_t *res = (jdns_packet_resource_t *)packet->additionalRecords->item[n];
        jdns_rr_t *rr;
        if((res->qclass & classmask) != 0x0001)
            continue;
        rr = jdns_rr_from_resource(res, packet);
        if(!rr)
            continue;
        jdns_response_append_additional(r, rr);
        jdns_rr_delete(rr);
    }
}

jdns_response_t *mdns_packet_response(const jdns_packet_t *packet)
{
    int n;
    jdns_response_t *r = jdns_response_new();
    for(n = 0; n < packet->answerRecords->count; ++n)
    {
        const jdns_packet_resource_t *res = (const jdns_packet_resource_t *)packet->answerRecords->item[n];
        jdns_rr_t *rr;
        if((res->qclass & 0x7fff) != 1)
            continue;
        rr = jdns_rr_from_resource(res, packet);
        if(rr)
        {
            jdns_response_append_answer(r, rr);
            jdns_rr_delete(rr);
        }
    }
    append_supplementary(packet, r, 0x7fff);
    return r;
}

// size must be 1 to 16
static void _print_hexdump_line(jdns_session_t *s, const unsigned char *buf, int size)
{
    char line[67]; // 3 * 16 + 2 + 16 + zero byte
    int n;

    memset(line, ' ', 66);
    line[66] = 0;
    if(size > 16)
        size = 16;
    for(n = 0; n < size; ++n)
    {
        unsigned char c = buf[n];
        _hex_byte(c, ((unsigned char *)line) + n * 3);
        line[n * 3 + 2] = ' ';
        if(c >= 0x20 && c < 0x7f)
            line[50 + n] = c;
        else
            line[50 + n] = '.';
    }
    _debug_line(s, "  %s", line);
}

void _print_hexdump(jdns_session_t *s, const unsigned char *buf, int size){
    int n;
    int lines;
    int len;

    lines = size / 16;
    if(size % 16 != 0)
        ++lines;
    for(n = 0; n < lines; ++n)
    {
        int at = n * 16;
        if(at + 16 <= size)
            len = 16;
        else
            len = size - at;
        _print_hexdump_line(s, buf + at, len);
    }
}

static void _print_packet_resources(jdns_session_t *s, const jdns_list_t *reslist)
{
    int n;
    for(n = 0; n < reslist->count; ++n)
    {
        jdns_packet_resource_t *r;
        jdns_string_t *str;
        r = (jdns_packet_resource_t *)reslist->item[n];
        str = _make_printable_str(r->qname);
        _debug_line(s, "    %04x/%04x [%s] ttl=%ld size=%d", r->qclass, r->qtype, str->data, r->ttl, r->rdlength);
        jdns_string_delete(str);
    }
}

void _print_packet(jdns_session_t *s, const jdns_packet_t *packet){
    _debug_line(s, "Packet:");
    _debug_line(s, "  id:   %d", packet->id);
    _debug_line(s, "  opts: qr:%d, opcode:%d, aa:%d, tc:%d, rd:%d, ra:%d, z:%d, ad:%d, cd:%d, rcode:%d",
        packet->opts.qr, packet->opts.opcode, packet->opts.aa, packet->opts.tc,
        packet->opts.rd, packet->opts.ra, packet->opts.z, packet->opts.ad, packet->opts.cd, packet->opts.rcode);
    _debug_line(s, "  qdcount=%d, ancount=%d, nscount=%d, arcount=%d",
        packet->qdcount, packet->ancount, packet->nscount, packet->arcount);
    if(packet->questions->count > 0)
    {
        _debug_line(s, "  questions: (class/type name)");
        int n;
        for(n = 0; n < packet->questions->count; ++n)
        {
            jdns_packet_question_t *q;
            jdns_string_t *str;
            q = (jdns_packet_question_t *)packet->questions->item[n];
            str = _make_printable_str(q->qname);
            _debug_line(s, "    %04x/%04x [%s]", q->qclass, q->qtype, str->data);
            jdns_string_delete(str);
        }
    }
    if(packet->answerRecords->count > 0)
    {
        _debug_line(s, "  answerRecords: (class/type owner ttl size)");
        _print_packet_resources(s, packet->answerRecords);
    }
    if(packet->authorityRecords->count > 0)
    {
        _debug_line(s, "  authorityRecords: (class/type owner ttl size)");
        _print_packet_resources(s, packet->authorityRecords);
    }
    if(packet->additionalRecords->count > 0)
    {
        _debug_line(s, "  additionalRecords: (class/type owner ttl size)");
        _print_packet_resources(s, packet->additionalRecords);
    }
}

static void _print_rr(jdns_session_t *s, const jdns_rr_t *rr, const unsigned char *owner)
{
    jdns_string_t *ownerstr;

    ownerstr = jdns_string_new();

    // not the expected owner?
    if(!owner || !jdns_domain_cmp(owner, rr->owner))
    {
        unsigned char *buf;
        jdns_string_t *str = _make_printable_cstr((const char *)rr->owner);
        buf = (unsigned char *)malloc(str->size + 3); // " [%s]"
        buf[0] = ' ';
        buf[1] = '[';
        memcpy(buf + 2, str->data, str->size);
        buf[str->size + 2] = ']';
        jdns_string_set(ownerstr, buf, str->size + 3);
        jdns_string_delete(str);
        free(buf);
    }
    else
        jdns_string_set_cstr(ownerstr, "");

    switch(rr->type)
    {
        case JDNS_RTYPE_A:
        {
            _debug_line(s, "    A: [%s] (ttl=%d)%s", rr->data.address->c_str, rr->ttl, ownerstr->data);
            break;
        }
        case JDNS_RTYPE_AAAA:
        {
            _debug_line(s, "    AAAA: [%s] (ttl=%d)%s", rr->data.address->c_str, rr->ttl, ownerstr->data);
            break;
        }
        case JDNS_RTYPE_MX:
        {
            jdns_string_t *str = _make_printable_cstr((const char *)rr->data.server->name);
            _debug_line(s, "    MX: [%s] priority=%d (ttl=%d)%s", str->data, rr->data.server->priority, rr->ttl, ownerstr->data);
            jdns_string_delete(str);
            break;
        }
        case JDNS_RTYPE_SRV:
        {
            jdns_string_t *str = _make_printable_cstr((const char *)rr->data.server->name);
            _debug_line(s, "    SRV: [%s] port=%d priority=%d weight=%d (ttl=%d)%s", str->data, rr->data.server->port, rr->data.server->priority, rr->data.server->weight, rr->ttl, ownerstr->data);
            jdns_string_delete(str);
            break;
        }
        case JDNS_RTYPE_CNAME:
        {
            jdns_string_t *str = _make_printable_cstr((const char *)rr->data.name);
            _debug_line(s, "    CNAME: [%s] (ttl=%d)%s", str->data, rr->ttl, ownerstr->data);
            jdns_string_delete(str);
            break;
        }
        case JDNS_RTYPE_PTR:
        {
            jdns_string_t *str = _make_printable_cstr((const char *)rr->data.name);
            _debug_line(s, "    PTR: [%s] (ttl=%d)%s", str->data, rr->ttl, ownerstr->data);
            jdns_string_delete(str);
            break;
        }
        case JDNS_RTYPE_TXT:
        {
            _debug_line(s, "    TXT: count=%d (ttl=%d)%s", rr->data.texts->count, rr->ttl, ownerstr->data);
            int n;
            for(n = 0; n < rr->data.texts->count; ++n)
            {
                jdns_string_t *str, *pstr;
                str = rr->data.texts->item[n];
                pstr = _make_printable_str(str);
                _debug_line(s, "      len=%d [%s]", str->size, pstr->data);
                jdns_string_delete(pstr);
            }
            break;
        }
        case JDNS_RTYPE_HINFO:
        {
            jdns_string_t *cpu, *os;
            cpu = _make_printable_str(rr->data.hinfo.cpu);
            os = _make_printable_str(rr->data.hinfo.os);
            _debug_line(s, "    HINFO: [%s] [%s] (ttl=%d)%s", cpu->data, os->data, rr->ttl, ownerstr->data);
            jdns_string_delete(cpu);
            jdns_string_delete(os);
            break;
        }
        case JDNS_RTYPE_NS:
        {
            jdns_string_t *str = _make_printable_cstr((const char *)rr->data.name);
            _debug_line(s, "    NS: [%s] (ttl=%d)%s", str->data, rr->ttl, ownerstr->data);
            jdns_string_delete(str);
            break;
        }
        default:
        {
            _debug_line(s, "    Unknown (%d): %d bytes (ttl=%d)%s", rr->type, rr->rdlength, rr->ttl, ownerstr->data);
            break;
        }
    }
    jdns_string_delete(ownerstr);
}

void _print_records(jdns_session_t *s, const jdns_response_t *r, const unsigned char *owner){
    int n;
    _debug_line(s, "Records:");
    _debug_line(s, "  Answer Records: %d", r->answerCount);
    for(n = 0; n < r->answerCount; ++n)
        _print_rr(s, r->answerRecords[n], owner);
    _debug_line(s, "  Authority Records: %d", r->authorityCount);
    for(n = 0; n < r->authorityCount; ++n)
        _print_rr(s, r->authorityRecords[n], owner);
    _debug_line(s, "  Additional Records: %d", r->additionalCount);
    for(n = 0; n < r->additionalCount; ++n)
        _print_rr(s, r->additionalRecords[n], owner);
}

static int _min(int a, int b)
{
    return (a < b) ? a : b;
}

//----------------------------------------------------------------------------
// jdns_event
//----------------------------------------------------------------------------
jdns_event_t *jdns_event_new()
{
    jdns_event_t *e = alloc_type(jdns_event_t);
    e->response = 0;
    return e;
}

void jdns_event_delete(jdns_event_t *e)
{
    if(!e)
        return;
    jdns_response_delete(e->response);
    jdns_free(e);
}

//----------------------------------------------------------------------------
// jdns - internal types
//----------------------------------------------------------------------------
/* list_item_t declared in jdns_core_p.h */

/* list_t declared in jdns_core_p.h */

static list_t *list_new()
{
    list_t *l = alloc_type(list_t);
    l->count = 0;
    l->item = 0;
    return l;
}

static void list_delete(list_t *l)
{
    int n;
    if(!l)
        return;
    for(n = 0; n < l->count; ++n)
        l->item[n]->dtor(l->item[n]);
    if(l->item)
        free(l->item);
    jdns_free(l);
}

void list_insert(list_t *l, void *item, int pos){
    list_item_t *i = (list_item_t *)item;
    if(!l->item)
        l->item = (list_item_t **)malloc(sizeof(list_item_t *));
    else
        l->item = (list_item_t **)realloc(l->item, sizeof(list_item_t *) * (l->count + 1));
    if(pos != -1)
        memmove(l->item + pos + 1, l->item + pos, (l->count - pos) * sizeof(list_item_t *));
    else
        pos = l->count;
    l->item[pos] = i;
    ++l->count;
}

void list_remove(list_t *l, void *item){
    int n;
    list_item_t *i = (list_item_t *)item;
    int pos = -1;
    for(n = 0; n < l->count; ++n)
    {
        if(l->item[n] == i)
        {
            pos = n;
            break;
        }
    }
    if(pos == -1)
        return;

    i->dtor(i);
    if(l->count > 1)
    {
        memmove(l->item + pos, l->item + pos + 1, (l->count - pos - 1) * sizeof(list_item_t *));
        --l->count;
    }
    else
    {
        free(l->item);
        l->item = 0;
        l->count = 0;
    }
}

typedef struct name_server
{
    void (*dtor)(void *);
    int id;
    jdns_address_t *address;
    int port;
    int mdns_group;
} name_server_t;

static void name_server_delete(name_server_t *ns);
static void name_server_delete_generic(void *p) { name_server_delete((name_server_t *)p); }

static name_server_t *name_server_new()
{
    name_server_t *ns = alloc_type(name_server_t);
    ns->dtor = name_server_delete_generic;
    ns->address = 0;
    return ns;
}

void name_server_delete(name_server_t *ns)
{
    if(!ns)
        return;
    jdns_address_delete(ns->address);
    jdns_free(ns);
}

int _intarray_indexOf(int *array, int count, int val)
{
    int n;
    for(n = 0; n < count; ++n)
    {
        if(array[n] == val)
            return n;
    }
    return -1;
}

int _intarray_add(int **array, int *count, int val)
{
    int *p;
    if(!*array)
        p = (int *)malloc(sizeof(int));
    else
        p = (int *)realloc(*array, sizeof(int) * (*count + 1));
    if(!p)
        return 0;
    *array = p;
    (*array)[*count] = val;
    ++(*count);
    return 1;
}

void _intarray_remove(int **array, int *count, int pos)
{
    int *p;
    if(*count > 1)
    {
        memmove(*array + pos, *array + pos + 1, (*count - pos - 1) * sizeof(int));
        --(*count);
        p = (int *)realloc(*array, sizeof(int) * (*count));
        if(p)
            *array = p;
    }
    else
    {
        free(*array);
        *array = 0;
        *count = 0;
    }
}

/* query_t declared in jdns_core_p.h */

void query_delete(query_t *q);
static void query_delete_generic(void *p) { query_delete((query_t *)p); }

query_t *query_new()
{
    query_t *q = alloc_type(query_t);
    q->dtor = query_delete_generic;
    q->req_ids_count = 0;
    q->req_ids = 0;
    q->qname = 0;
    q->servers_sent_count = 0;
    q->servers_sent = 0;
    q->servers_tried_count = 0;
    q->servers_tried = 0;
    q->servers_failed_count = 0;
    q->servers_failed = 0;
    q->nxdomain = 0;
    q->nxdomain_server_id = -1;
    q->nxdomain_received = 0;
    q->nxdomain_ttl = 0;
    q->nxdomain_aliases = 0;
    q->tcp_server = 0;
    q->tcp_id = -1;
    q->async_inflight = 0;
    q->cname_chain_count = 0;
    q->cname_parent = 0;
    q->cname_child = 0;
    q->mul_session = 0;
    q->mul_joined = NULL;
    return q;
}

void query_delete(query_t *q)
{
    if(!q)
        return;
    if(q->req_ids)
        free(q->req_ids);
    free(q->mul_joined);
    if(q->qname)
        free(q->qname);
    free(q->servers_sent);
    if(q->servers_tried)
        free(q->servers_tried);
    if(q->servers_failed)
        free(q->servers_failed);
    jdns_response_delete(q->nxdomain_aliases);
    jdns_free(q);
}

int query_have_req_id(const query_t *q, int req_id)
{
    if(_intarray_indexOf(q->req_ids, q->req_ids_count, req_id) != -1)
        return 1;
    return 0;
}

int query_add_req_id(query_t *q, int req_id)
{
    if(q->mul_session)
    {
        uint64_t *joined = (uint64_t *)realloc(q->mul_joined, (q->req_ids_count + 1) * sizeof(*joined));
        if(!joined)
            return 0;
        q->mul_joined = joined;
        joined[q->req_ids_count] = mdnsd_cache_revision(q->mul_session->mdns);
    }
    return _intarray_add(&q->req_ids, &q->req_ids_count, req_id);
}

void query_remove_req_id(query_t *q, int req_id)
{
    int pos;

    pos = _intarray_indexOf(q->req_ids, q->req_ids_count, req_id);
    if(pos != -1)
    {
        if(q->mul_joined && pos + 1 < q->req_ids_count)
            memmove(q->mul_joined + pos, q->mul_joined + pos + 1,
                    (q->req_ids_count - pos - 1) * sizeof(*q->mul_joined));
        _intarray_remove(&q->req_ids, &q->req_ids_count, pos);
    }
}

int query_server_tried(const query_t *q, int ns_id)
{
    if(_intarray_indexOf(q->servers_tried, q->servers_tried_count, ns_id) != -1)
        return 1;
    return 0;
}

void query_add_server_tried(query_t *q, int ns_id)
{
    _intarray_add(&q->servers_tried, &q->servers_tried_count, ns_id);
}

int query_server_failed(const query_t *q, int ns_id);

void query_clear_servers_tried(query_t *q)
{
    int n;

    // all failed servers must continue to be considered tried servers, so
    //   only clear tried servers that haven't failed
    for(n = 0; n < q->servers_tried_count; ++n)
    {
        if(!query_server_failed(q, q->servers_tried[n]))
        {
            _intarray_remove(&q->servers_tried, &q->servers_tried_count, n);
            --n; // adjust position
        }
    }
}

int query_server_failed(const query_t *q, int ns_id)
{
    if(_intarray_indexOf(q->servers_failed, q->servers_failed_count, ns_id) != -1)
        return 1;
    return 0;
}

void query_add_server_failed(query_t *q, int ns_id)
{
    _intarray_add(&q->servers_failed, &q->servers_failed_count, ns_id);
}

void query_name_server_gone(query_t *q, int ns_id)
{
    int pos;

    if(q->nxdomain_server_id == ns_id)
    {
        q->nxdomain = 0;
        q->nxdomain_server_id = -1;
        jdns_response_delete(q->nxdomain_aliases);
        q->nxdomain_aliases = 0;
    }

    pos = _intarray_indexOf(q->servers_sent, q->servers_sent_count, ns_id);
    if(pos != -1)
        _intarray_remove(&q->servers_sent, &q->servers_sent_count, pos);

    pos = _intarray_indexOf(q->servers_tried, q->servers_tried_count, ns_id);
    if(pos != -1)
        _intarray_remove(&q->servers_tried, &q->servers_tried_count, pos);

    pos = _intarray_indexOf(q->servers_failed, q->servers_failed_count, ns_id);
    if(pos != -1)
        _intarray_remove(&q->servers_failed, &q->servers_failed_count, pos);
}

typedef struct datagram
{
    void (*dtor)(void *);
    int handle;
    jdns_address_t *dest_address;
    int dest_port;
    unsigned char *data;
    int size;

    // query association
    query_t *query;

    // name server association
    int ns_id;
} datagram_t;

void datagram_delete(datagram_t *a);
static void datagram_delete_generic(void *p) { datagram_delete((datagram_t *)p); }

datagram_t *datagram_new()
{
    datagram_t *a = alloc_type(datagram_t);
    a->dtor = datagram_delete_generic;
    a->dest_address = 0;
    a->data = 0;
    a->size = 0;
    a->query = 0;
    return a;
}

void datagram_delete(datagram_t *a)
{
    if(!a)
        return;
    jdns_address_delete(a->dest_address);
    if(a->data)
        free(a->data);
    jdns_free(a);
}

// RFC 2308 section 5. NXDOMAIN applies to all types at this name.
// A missing record with an ordinary qtype denotes NODATA for that type.
#define CACHE_NXDOMAIN (-1)

typedef struct cache_item
{
    void (*dtor)(void *);
    unsigned char *qname;
    int qtype;
    int64_t time_start;
    int ttl;
    jdns_rr_t *record;
} cache_item_t;

void cache_item_delete(cache_item_t *e);
static void cache_item_delete_generic(void *p) { cache_item_delete((cache_item_t *)p); }

cache_item_t *cache_item_new()
{
    cache_item_t *a = alloc_type(cache_item_t);
    a->dtor = cache_item_delete_generic;
    a->qname = 0;
    a->record = 0;
    return a;
}

void cache_item_delete(cache_item_t *a)
{
    if(!a)
        return;
    if(a->qname)
        free(a->qname);
    jdns_rr_delete(a->record);
    jdns_free(a);
}

/* event_t declared in jdns_core_p.h */

void event_delete(event_t *e);
static void event_delete_generic(void *p) { event_delete((event_t *)p); }

event_t *event_new()
{
    event_t *e = alloc_type(event_t);
    e->dtor = event_delete_generic;
    e->event = 0;
    return e;
}

void event_delete(event_t *e)
{
    if(!e)
        return;
    jdns_event_delete(e->event);
    jdns_free(e);
}

/* published_item_t declared in jdns_core_p.h */

void published_item_delete(published_item_t *a);
static void published_item_delete_generic(void *p) { published_item_delete((published_item_t *)p); }

published_item_t *published_item_new()
{
    published_item_t *a = alloc_type(published_item_t);
    a->dtor = published_item_delete_generic;
    a->reported = 0;
    a->qname = 0;
    a->rec = 0;
    a->rr = 0;
    return a;
}

void published_item_delete(published_item_t *a)
{
    if(!a)
        return;
    if(a->qname)
        free(a->qname);
    jdns_rr_delete(a->rr);
    jdns_free(a);
}

//----------------------------------------------------------------------------
// jdns
//----------------------------------------------------------------------------
/* Internal resolver session defined in jdns_core_p.h */

jdns_session_t *jdns_session_new(jdns_callbacks_t *callbacks)
{
    jdns_session_t *s;
    if(!callbacks || !callbacks->time_now || !callbacks->rand_int || !callbacks->debug_line)
        return 0;
    s = alloc_type(jdns_session_t);
    memcpy(&s->cb, callbacks, sizeof(jdns_callbacks_t));
    s->mode = 0;
    s->tcp.tcp_send = 0;
    s->tcp.tcp_cancel = 0;
    s->tcp_count = 0;
    s->async_unicast = 0;
    s->initialized = 0;
    s->shutdown = 0;
    s->next_qid = 0;
    s->next_req_id = 1;
    s->previous_tick = 0;
    s->elapsed_ms = 0;
    s->next_timer = 0;
    s->next_name_server_id = 0;
    s->handle = 0;
    s->handle_readable = 0;
    s->handle_writable = 1;
    s->port = 0;
    s->name_servers = list_new();
    s->queries = list_new();
    s->outgoing = list_new();
    s->events = list_new();
    s->cache = list_new();

    s->do_hold_req_ids = 0;
    s->held_req_ids_count = 0;
    s->held_req_ids = 0;

    s->mdns = 0;
    s->published = list_new();
    s->maddr = 0;

    return s;
}

/* A stream attempt temporarily owns the query timer. Revoke its ID before
 * notifying the backend so a late completion cannot affect another attempt. */
static name_server_t *detach_tcp(jdns_session_t *s, query_t *q, int cancel)
{
    name_server_t *ns = q->tcp_server;
    int id = q->tcp_id;
    q->tcp_server = 0;
    q->tcp_id = -1;
    --s->tcp_count;
    q->time_start = 0;
    q->time_next = 0;
    if(cancel)
        s->tcp.tcp_cancel(s, s->cb.app, id);
    return ns;
}

static void cancel_all_tcp(jdns_session_t *s)
{
    int i;
    for(i = 0; s->tcp_count && i < s->queries->count; ++i)
    {
        query_t *q = (query_t *)s->queries->item[i];
        if(q->tcp_server)
            detach_tcp(s, q, 1);
    }
}

void jdns_session_delete(jdns_session_t *s)
{
    if(!s)
        return;
    cancel_all_tcp(s);
    if(s->handle)
        s->datagram.transport_unbind(s, s->cb.app, s->handle);
    if(s->async_unicast && s->async.cancel)
    {
        int i;
        for(i = 0; i < s->queries->count; ++i)
        {
            query_t *q = (query_t *)s->queries->item[i];
            if(q->async_inflight)
                s->async.cancel(s, s->cb.app, q->id);
        }
    }
    list_delete(s->name_servers);
    list_delete(s->queries);
    list_delete(s->outgoing);
    list_delete(s->events);
    list_delete(s->cache);

    if(s->held_req_ids)
        free(s->held_req_ids);

    if(s->mdns)
        mdnsd_free(s->mdns);

    list_delete(s->published);
    jdns_address_delete(s->maddr);

    free(s);
}

// declare some internal functions





static void _remove_name_server_datagrams(jdns_session_t *s, int ns_id);
static void _remove_query_datagrams(jdns_session_t *s, const query_t *q);

static int _unicast_query(jdns_session_t *s, const unsigned char *name, int qtype);
static void _unicast_cancel(jdns_session_t *s, query_t *q);







static int jdns_step_unicast(jdns_session_t *s, int64_t now);


static void _hold_req_id(jdns_session_t *s, int req_id)
{
    int pos;

    // make sure we don't hold an id twice
    pos = _intarray_indexOf(s->held_req_ids, s->held_req_ids_count, req_id);
    if(pos != -1)
        return;

    _intarray_add(&s->held_req_ids, &s->held_req_ids_count, req_id);
}

static void _unhold_req_id(jdns_session_t *s, int req_id)
{
    int pos;

    pos = _intarray_indexOf(s->held_req_ids, s->held_req_ids_count, req_id);
    if(pos != -1)
        _intarray_remove(&s->held_req_ids, &s->held_req_ids_count, pos);
}

static void _set_hold_ids_enabled(jdns_session_t *s, int enabled)
{
    if(enabled && !s->do_hold_req_ids)
    {
        s->do_hold_req_ids = 1;
    }
    else if(!enabled && s->do_hold_req_ids)
    {
        s->do_hold_req_ids = 0;

        if(s->held_req_ids)
            free(s->held_req_ids);
        s->held_req_ids = 0;
        s->held_req_ids_count = 0;
    }
}

static int _int_wrap(int *src, int start)
{
    int x = *src;
    *src = x == INT_MAX ? start : x + 1;
    return x;
}

// starts at 0
int get_next_qid(jdns_session_t *s){
    int n, id;
    id = -1;
    while(id == -1)
    {
        id = _int_wrap(&s->next_qid, 0);
        for(n = 0; n < s->queries->count; ++n)
        {
            const query_t *q = (const query_t *)s->queries->item[n];
            if(q->id == id || q->tcp_id == id)
            {
                id = -1;
                break;
            }
        }
    }
    return id;
}

// starts at 1
int get_next_req_id(jdns_session_t *s){
    int n, k, id;
    id = -1;
    while(id == -1)
    {
        id = _int_wrap(&s->next_req_id, 1);

        // no query using this?
        for(n = 0; n < s->queries->count; ++n)
        {
            query_t *q = (query_t *)s->queries->item[n];
            for(k = 0; k < q->req_ids_count; ++k)
            {
                if(q->req_ids[k] == id)
                {
                    id = -1;
                    break;
                }
            }
            if(id == -1)
                break;
        }

        // no publish using this?
        for(n = 0; n < s->published->count; ++n)
        {
            if(((published_item_t *)s->published->item[n])->id == id)
            {
                id = -1;
                break;
            }
        }

        // successful unicast queries or any kind of error result in
        //   events for actions that are no longer active.  we need
        //   to make sure ids for these actions are not reassigned
        //   until the user explicitly releases them
        for(n = 0; n < s->held_req_ids_count; ++n)
        {
            if(s->held_req_ids[n] == id)
            {
                id = -1;
                break;
            }
        }
    }
    return id;
}

// random number fitting in 16 bits
static int get_next_dns_id(jdns_session_t *s)
{
    int n, id, active_ids;
    active_ids = 0;
    id = -1;
    while(id == -1)
    {
        // use random number for dns id
        id = s->cb.rand_int(s, s->cb.app) & 0xffff;

        for(n = 0; n < s->queries->count; ++n)
        {
            query_t *q = (query_t *)s->queries->item[n];
            if(q->dns_id != -1)
            {
                ++active_ids;
                if(active_ids >= JDNS_QUERY_MAX)
                    return -1;

                if(q->dns_id == id)
                {
                    id = -1;
                    break;
                }
            }
        }
    }
    return id;
}

// starts at 0
static int get_next_name_server_id(jdns_session_t *s)
{
    int n, id;
    id = -1;
    while(id == -1)
    {
        id = _int_wrap(&s->next_name_server_id, 0);
        for(n = 0; n < s->name_servers->count; ++n)
        {
            if(((name_server_t *)s->name_servers->item[n])->id == id)
            {
                id = -1;
                break;
            }
        }
    }
    return id;
}

int jdns_init_unicast(jdns_session_t *s, const jdns_datagram_callbacks_t *callbacks,
                      const jdns_address_t *addr, int port)
{
    int ret;
    if(!s || s->initialized || !callbacks || !callbacks->transport_bind || !callbacks->transport_unbind ||
       !callbacks->transport_read || !callbacks->transport_write)
        return 0;
    s->datagram = *callbacks;
    s->mode = 0;
    ret = s->datagram.transport_bind(s, s->cb.app, addr, port, 0);
    if(ret <= 0)
        return 0;
    s->handle = ret;
    s->port = port;
    s->initialized = 1;
    return 1;
}

int jdns_set_tcp_fallback(jdns_session_t *s, const jdns_tcp_callbacks_t *callbacks)
{
    int i;
    if(!s || !s->initialized || s->shutdown || s->mode != 0 ||
       s->async_unicast ||
       (callbacks && (!callbacks->tcp_send || !callbacks->tcp_cancel)))
        return 0;
    // Passive UDP cache listeners cannot start a stream.
    for(i = 0; i < s->queries->count; ++i)
        if(((const query_t *)s->queries->item[i])->step != -1)
            return 0;
    s->tcp.tcp_send = callbacks ? callbacks->tcp_send : 0;
    s->tcp.tcp_cancel = callbacks ? callbacks->tcp_cancel : 0;
    return 1;
}

int jdns_init_async_unicast(jdns_session_t *s, const jdns_async_callbacks_t *callbacks)
{
    if(!s || s->initialized || !callbacks || !callbacks->send || !callbacks->cancel)
        return 0;
    s->async = *callbacks;
    s->mode = 0;
    s->async_unicast = 1;
    s->initialized = 1;
    return 1;
}

int jdns_init_multicast(jdns_session_t *s, const jdns_datagram_callbacks_t *callbacks,
                        const jdns_address_t *addr, int port, const jdns_address_t *maddr)
{
    int ret;
    if(!s || s->initialized || !callbacks || !callbacks->transport_bind || !callbacks->transport_unbind ||
       !callbacks->transport_read || !callbacks->transport_write)
        return 0;
    if(!maddr)
        return 0;
    s->datagram = *callbacks;
    s->mode = 1;
    ret = s->datagram.transport_bind(s, s->cb.app, addr, port, maddr);
    if(ret <= 0)
        return 0;
    s->handle = ret;
    s->port = port;
    s->maddr = jdns_address_copy(maddr);

    // Class IN, with a conservative target size for normal mDNS datagrams.
    s->mdns = mdnsd_new(0x0001, 1000, s->port, _callback_time_now, _callback_rand_int, s);
    s->initialized = 1;
    return 1;
}

void jdns_shutdown(jdns_session_t *s)
{
    if(s && s->initialized && !s->shutdown)
    {
        s->shutdown = 1;
        cancel_all_tcp(s);
    }
}

int jdns_set_nameservers(jdns_session_t *s, const jdns_nameserverlist_t *nslist)
{
    int n, k;

    // Clearing the unicast server list ends all its queries. A multicast
    // subscription must instead be unregistered from mdnsd before removal.
    if(!s || !s->initialized || s->shutdown || s->mode != 0 || s->async_unicast || !nslist)
        return 0;

    /* RFC 7858 reserves port 853 for encrypted DNS. Validate the entire
       list before changing any pending queries or existing servers. */
    for(n = 0; n < nslist->count; ++n)
        if(((jdns_nameserver_t *)nslist->item[n])->port == 853)
            return 0;

    // removed?
    for(k = 0; k < s->name_servers->count; ++k)
    {
        name_server_t *ns = (name_server_t *)(s->name_servers->item[k]);
        int found = 0;
        for(n = 0; n < nslist->count; ++n)
        {
            jdns_nameserver_t *i = (jdns_nameserver_t *)nslist->item[n];
            if(jdns_address_cmp(ns->address, i->address) && ns->port == i->port)
            {
                found = 1;
                break;
            }
        }
        if(!found)
        {
            int i;
            int ns_id;

            // remove any pending packets to this nameserver
            _remove_name_server_datagrams(s, ns->id);

            _debug_line(s, "ns [%s:%d] (id=%d) removed", ns->address->c_str, ns->port, ns->id);
            ns_id = ns->id;
            for(i = 0; i < s->queries->count; ++i)
            {
                query_t *q = (query_t *)s->queries->item[i];
                if(q->tcp_server == ns)
                    detach_tcp(s, q, 1);
                query_name_server_gone(q, ns_id);
            }
            list_remove(s->name_servers, ns);
            --k; // adjust position
        }
    }

    // added?
    for(n = 0; n < nslist->count; ++n)
    {
        name_server_t *ns;
        jdns_nameserver_t *i;
        int found;

        i = (jdns_nameserver_t *)nslist->item[n];
        found = 0;
        for(k = 0; k < s->name_servers->count; ++k)
        {
            ns = (name_server_t *)(s->name_servers->item[k]);
            if(jdns_address_cmp(ns->address, i->address) && ns->port == i->port)
            {
                found = 1;
                break;
            }
        }
        if(found)
        {
            _debug_line(s, "ns [%s:%d] (id=%d) still present", ns->address->c_str, ns->port, ns->id);
        }
        else
        {
            jdns_address_t *group = i->address->isIpv6
                ? jdns_address_multicast6_new() : jdns_address_multicast4_new();
            ns = name_server_new();
            ns->mdns_group = i->port == JDNS_MULTICAST_PORT && jdns_address_cmp(i->address, group);
            jdns_address_delete(group);
            ns->id = get_next_name_server_id(s);
            ns->address = jdns_address_copy(i->address);
            ns->port = i->port;
            list_insert(s->name_servers, ns, -1);
            _debug_line(s, "ns [%s:%d] (id=%d) added", ns->address->c_str, ns->port, ns->id);
        }
    }

    // no nameservers?
    if(nslist->count == 0)
    {
        _debug_line(s, "nameserver count is zero, invalidating any queries");

        // invalidate all of the queries!
        for(n = 0; n < s->queries->count; ++n)
        {
            query_t *q = (query_t *)s->queries->item[n];

            // report event to any requests listening
            for(k = 0; k < q->req_ids_count; ++k)
            {
                jdns_event_t *event = jdns_event_new();
                event->type = JDNS_EVENT_RESPONSE;
                event->id = q->req_ids[k];
                event->status = JDNS_STATUS_TIMEOUT;
                _append_event_and_hold_id(s, event);
            }

            // this line is probably redundant, but just for
            //  consistency we'll do it...
            _remove_query_datagrams(s, q);

            list_remove(s->queries, q);
            --n; // adjust position
        }
    }
    return 1;
}

void jdns_probe(jdns_session_t *s)
{
    if(!s || !s->initialized || s->shutdown || s->mode != 1)
        return;

    _multicast_flush(s);
}

int jdns_query(jdns_session_t *s, const unsigned char *name, int rtype)
{
    int id;
    jdns_string_t *qname;
    if(!s || !s->initialized || s->shutdown || !name)
        return -1;
    qname = rtype >= 1 && rtype <= 65535 ? jdns_packet_query_name(name) : 0;
    if(!qname)
    {
        /* Preserve the asynchronous error and cancellation contract, even
         * when there is no valid wire request to give the transport. */
        jdns_event_t *event = jdns_event_new();
        id = get_next_req_id(s);
        event->type = JDNS_EVENT_RESPONSE;
        event->id = id;
        event->status = JDNS_STATUS_ERROR;
        _append_event_and_hold_id(s, event);
        return id;
    }
    if(s->mode == 0)
        id = _unicast_query(s, qname->data, rtype);
    else
        id = _multicast_query(s, qname->data, rtype);
    jdns_string_delete(qname);
    return id;
}

static void _remove_events(jdns_session_t *s, int event_type, int id)
{
    int n;
    for(n = 0; n < s->events->count; ++n)
    {
        event_t *e = (event_t *)s->events->item[n];
        if(e->event->type == event_type && e->event->id == id)
        {
            list_remove(s->events, e);
            --n; // adjust position
        }
    }
}

void jdns_cancel_query(jdns_session_t *s, int id)
{
    int n;

    _unhold_req_id(s, id);

    // remove any events associated with the query.  this avoids any
    //   possibility that stale events from one query are mistaken to be
    //   events resulting from a later query that happened to reuse the
    //   id.  it also means we don't deliver events for cancelled queries,
    //   which can simplify application logic.
    _remove_events(s, JDNS_EVENT_RESPONSE, id);

    // multicast
    if(s->mode == 1)
    {
        _multicast_cancel(s, id);
        return;
    }

    // unicast
    for(n = 0; n < s->queries->count; ++n)
    {
        query_t *q = (query_t *)s->queries->item[n];
        if(query_have_req_id(q, id))
        {
            query_remove_req_id(q, id);

            // note: calling _unicast_cancel might remove an item
            //  from s->queries, thereby screwing up our iterator
            //  position, but that's ok because we just break
            //  anyway.

            // if no one else is depending on this request, then take action
            if(q->req_ids_count == 0 && !q->cname_parent)
            {
                // remove a possible cname child
                if(q->cname_child && q->cname_child->req_ids_count == 0)
                {
                    q->cname_child->cname_parent = 0;
                    _unicast_cancel(s, q->cname_child);
                    q->cname_child = 0;
                }

                _unicast_cancel(s, q);
            }
            break;
        }
    }
}

int jdns_publish(jdns_session_t *s, int mode, const jdns_rr_t *rr)
{
    if(!s || !s->initialized || s->shutdown || s->mode != 1 || !rr)
        return -1;
    return _multicast_publish(s, mode, rr);
}

void jdns_update_publish(jdns_session_t *s, int id, const jdns_rr_t *rr)
{
    if(s && s->initialized && !s->shutdown && s->mode == 1 && rr)
        _multicast_update_publish(s, id, rr);
}

void jdns_cancel_publish(jdns_session_t *s, int id)
{
    if(!s || !s->initialized || s->mode != 1)
        return;
    _unhold_req_id(s, id);

    _remove_events(s, JDNS_EVENT_PUBLISH, id);

    // Shutdown owns all withdrawals and may already have sent the
    // goodbyes. Cancellation can still suppress a pending application event.
    if(!s->shutdown)
        _multicast_cancel_publish(s, id);
}

int jdns_step(jdns_session_t *s)
{
    if(!s || !s->initialized)
        return 0;

    // session is shut down
    if(s->shutdown == 2)
        return 0;

    if(s->mode == 0)
        return jdns_step_unicast(s, jdns_now(s));
    return jdns_step_multicast(s);
}

int jdns_next_timer(jdns_session_t *s)
{
    return s->next_timer;
}

void jdns_set_handle_readable(jdns_session_t *s, int handle)
{
    (void)handle;
    s->handle_readable = 1;
}

void jdns_set_handle_writable(jdns_session_t *s, int handle)
{
    (void)handle;
    s->handle_writable = 1;
}

jdns_event_t *jdns_next_event(jdns_session_t *s)
{
    jdns_event_t *event = 0;
    if(s->events->count > 0)
    {
        event_t *e = (event_t *)s->events->item[0];
        event = e->event;
        e->event = 0;
        list_remove(s->events, e);
    }
    return event;
}

void jdns_set_hold_ids_enabled(jdns_session_t *s, int enabled)
{
    _set_hold_ids_enabled(s, enabled);
}

//----------------------------------------------------------------------------
// jdns - internal functions
//----------------------------------------------------------------------------

// we don't have vsnprintf on windows, so don't pass anything enormous to
//   this function.  the plan is that no line should exceed 1000 bytes,
//   although _print_rr() might get close.  a 2048 byte buffer should be
//   plenty then.
void _debug_line(jdns_session_t *s, const char *format, ...)
{
    char *buf = (char *)malloc(2048);
    va_list ap;
    va_start(ap, format);
    jdns_vsprintf_s(buf, 2048, format, ap);
    va_end(ap);
    s->cb.debug_line(s, s->cb.app, buf);
    free(buf);
}

/* mDNS clock and entropy adapters are in jdns_multicast.c */

void _append_event(jdns_session_t *s, jdns_event_t *event)
{
    event_t *e = event_new();
    e->event = event;
    list_insert(s->events, e, -1);
}

void _append_event_and_hold_id(jdns_session_t *s, jdns_event_t *event)
{
    if(s->do_hold_req_ids)
        _hold_req_id(s, event->id);
    _append_event(s, event);
}

void _remove_name_server_datagrams(jdns_session_t *s, int ns_id)
{
    int n;
    for(n = 0; n < s->outgoing->count; ++n)
    {
        datagram_t *a = (datagram_t *)s->outgoing->item[n];
        if(a->ns_id == ns_id)
        {
            list_remove(s->outgoing, a);
            --n; // adjust position
        }
    }
}

void _remove_query_datagrams(jdns_session_t *s, const query_t *q)
{
    int n;
    for(n = 0; n < s->outgoing->count; ++n)
    {
        datagram_t *a = (datagram_t *)s->outgoing->item[n];
        if(a->query == q)
        {
            list_remove(s->outgoing, a);
            --n; // adjust position
        }
    }
}

void _process_message(jdns_session_t *s, jdns_packet_t *p, int64_t now, query_t *q, name_server_t *ns);

/* Locate the one on-wire query belonging to the asynchronous transport.
 * User-facing request IDs can share a query because JDNS deduplicates them. */
static query_t *_find_async_query(jdns_session_t *s, int request_id)
{
    int i;
    if(!s || (!s->async_unicast && !s->tcp_count) || s->shutdown)
        return 0;
    for(i = 0; i < s->queries->count; ++i)
    {
        query_t *q = (query_t *)s->queries->item[i];
        if((q->async_inflight && q->id == request_id) ||
           (q->tcp_server && q->tcp_id == request_id))
            return q;
    }
    return 0;
}

static void cache_nxdomain(jdns_session_t *s, const query_t *q, int64_t now);

static void finish_query_error(jdns_session_t *s, query_t *q, int status)
{
    int k;
    for(k = 0; k < q->req_ids_count; ++k)
    {
        jdns_event_t *event = jdns_event_new();
        event->type = JDNS_EVENT_RESPONSE;
        event->id = q->req_ids[k];
        event->status = status;
        _append_event_and_hold_id(s, event);
    }

    if(q->cname_parent)
    {
        query_t *parent = q->cname_parent;
        parent->cname_child = 0;
        for(k = 0; k < parent->req_ids_count; ++k)
        {
            jdns_event_t *event = jdns_event_new();
            event->type = JDNS_EVENT_RESPONSE;
            event->id = parent->req_ids[k];
            event->status = status;
            _append_event_and_hold_id(s, event);
        }
        _remove_query_datagrams(s, parent);
        list_remove(s->queries, parent);
    }

    _remove_query_datagrams(s, q);
    list_remove(s->queries, q);
}

/* A failed UDP or TCP attempt only rules out its own configured server.
 * Return true if the query was retired. A native backend owns all retries. */
static int server_failure(jdns_session_t *s, query_t *q, const name_server_t *ns,
                          int64_t now, int status)
{
    int i;
    if(ns)
    {
        if(!query_server_tried(q, ns->id))
            query_add_server_tried(q, ns->id);
        if(!query_server_failed(q, ns->id))
            query_add_server_failed(q, ns->id);
        for(i = 0; i < s->name_servers->count; ++i)
        {
            const name_server_t *other = (const name_server_t *)s->name_servers->item[i];
            if(!query_server_failed(q, other->id))
                return 0;
        }
    }
    if(q->nxdomain)
    {
        cache_nxdomain(s, q, now);
        status = JDNS_STATUS_NXDOMAIN;
    }
    finish_query_error(s, q, status);
    return 1;
}

int jdns_async_fail(jdns_session_t *s, int request_id, int status)
{
    query_t *q = _find_async_query(s, request_id);
    if(!q)
        return 0;
    if(status != JDNS_STATUS_TIMEOUT)
        status = JDNS_STATUS_ERROR;
    if(q->tcp_server)
    {
        name_server_t *ns = detach_tcp(s, q, 0);
        server_failure(s, q, ns, jdns_now(s), status);
    }
    else
    {
        q->async_inflight = 0;
        finish_query_error(s, q, status);
    }
    return 1;
}

/* A transaction ID alone cannot identify the question (RFC 5452 §9.1). */
static int matches_unicast_reply(const jdns_packet_t *packet, const query_t *q)
{
    const jdns_packet_question_t *question;
    if(!packet->opts.qr || packet->opts.opcode != 0 || packet->id != q->dns_id ||
       packet->qdcount != 1 || packet->questions->count != 1)
        return 0;
    question = (const jdns_packet_question_t *)packet->questions->item[0];
    return question->qclass == 1 && question->qtype == q->qtype &&
           jdns_domain_cmp((const unsigned char *)question->qname->data, q->qname);
}

int jdns_async_complete(jdns_session_t *s, int request_id,
    const unsigned char *data, int size)
{
    query_t *q = _find_async_query(s, request_id);
    jdns_packet_t *packet;

    if(!q)
        return 0;
    if(q->tcp_server && jdns_now(s) - q->time_start >= JDNS_TCP_TIMEOUT_MS)
    {
        jdns_async_fail(s, request_id, JDNS_STATUS_TIMEOUT);
        return 0;
    }
    if(!data || size < 12 || size > JDNS_TCP_IN_MAX ||
       !jdns_packet_import_complete(&packet, data, size))
    {
        jdns_async_fail(s, request_id, JDNS_STATUS_ERROR);
        return 0;
    }

    /* A stream response cannot trigger another stream retry. */
    if(packet->opts.tc || !matches_unicast_reply(packet, q))
    {
        jdns_packet_delete(packet);
        jdns_async_fail(s, request_id, JDNS_STATUS_ERROR);
        return 0;
    }

    {
        name_server_t *ns = q->tcp_server ? detach_tcp(s, q, 0) : 0;
        q->async_inflight = 0;
        _process_message(s, packet, jdns_now(s), q, ns);
    }
    jdns_packet_delete(packet);
    return 1;
}


// return 1 if 'q' should be deleted, 0 if not
static int process_answer(jdns_session_t *s, jdns_response_t *r, query_t *q);

static jdns_response_t *cache_get_response(jdns_session_t *s, const unsigned char *qname, int qtype,
                                           int64_t now, int *nxdomain)
{
    int n;
    jdns_response_t *r = 0;
    *nxdomain = 0;
    for(n = 0; n < s->cache->count; ++n)
    {
        cache_item_t *i = (cache_item_t *)s->cache->item[n];
        int64_t left;
        // Only a positive CNAME can answer a query for a different type.
        if(i->qtype != qtype && i->qtype != CACHE_NXDOMAIN && !(i->record && i->qtype == JDNS_RTYPE_CNAME))
            continue;
        if(!jdns_domain_cmp(i->qname, qname))
            continue;
        left = i->ttl * 1000 - (now - i->time_start);
        if(left <= 0)
            continue;
        if(!r)
            r = jdns_response_new();
        if(!i->record)
        {
            *nxdomain = i->qtype == CACHE_NXDOMAIN;
            break;
        }

        // Age the returned copy only. Re-reading the cache cannot extend
        // the lifetime of an RRset or subtract its age a second time.
        jdns_response_append_answer(r, i->record);
        r->answerRecords[r->answerCount - 1]->ttl = (int)(left / 1000);
    }
    return r;
}

query_t *_find_first_active_query(jdns_session_t *s, const unsigned char *qname, int qtype)
{
    int n;

    for(n = 0; n < s->queries->count; ++n)
    {
        query_t *q;
        q = (query_t *)s->queries->item[n];
        // A CNAME child belongs to its parent and can be replaced or
        // cancelled with it. Only share client requests with other clients.
        if(!q->cname_parent && q->step != -1 && q->qtype == qtype && jdns_domain_cmp(q->qname, qname))
            return q;
    }

    return 0;
}

query_t *_get_query(jdns_session_t *s, const unsigned char *qname, int qtype, int unique)
{
    query_t *q;
    jdns_string_t *str;

    if(!unique)
    {
        q = _find_first_active_query(s, qname, qtype);
        if(q)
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
    q->dns_id = -1;
    q->time_start = 0;
    q->time_next = 0;
    q->retrying = 0;
    list_insert(s->queries, q, -1);

    str = _make_printable_cstr((const char *)q->qname);
    _debug_line(s, "[%d] querying: [%s] [%s]", q->id, _qtype2str(qtype), str->data);
    jdns_string_delete(str);
    return q;
}

int _unicast_query(jdns_session_t *s, const unsigned char *name, int qtype)
{
    query_t *q;
    int req_id;
    jdns_string_t *str;

    str = _make_printable_cstr((const char *)name);
    _debug_line(s, "query input: [%s]", str->data);
    jdns_string_delete(str);

    q = _get_query(s, name, qtype, 0);
    req_id = get_next_req_id(s);
    if(!query_add_req_id(q, req_id))
    {
        if(!q->req_ids_count)
            list_remove(s->queries, q);
        return -1;
    }
    return req_id;
}

void _unicast_cancel(jdns_session_t *s, query_t *q)
{
    // A blocked write is still owned by JDNS, including a queued retry.
    _remove_query_datagrams(s, q);
    /* An asynchronous transport is a request, not a datagram to leave
       running for one minute to opportunistically warm the cache. */
    if(s->async_unicast || q->tcp_server)
    {
        if(q->tcp_server)
            detach_tcp(s, q, 1);
        if(q->async_inflight)
        {
            q->async_inflight = 0;
            s->async.cancel(s, s->cb.app, q->id);
        }
        list_remove(s->queries, q);
        return;
    }
    // Only retain a passive listener if a reply can still arrive.
    if(!q->servers_sent_count || q->dns_id == -1)
        list_remove(s->queries, q);
    // otherwise, just deactivate
    else
    {
        // deactivate and remain in the background for
        //  1 minute.  this will allow us to cache a
        //  reply, even if the user is not currently
        //  interested.
        q->step = -1;
        q->time_start = jdns_now(s);
        q->time_next = 60000;
    }
}

// returns 0 if the query cannot be encoded
/* Assemble one DNS wire request. Shared by real UDP datagrams and native
 * async request transports; neither transport is responsible for encoding. */
static jdns_packet_t *_make_query_packet(jdns_session_t *s, query_t *q)
{
    jdns_packet_t *packet = jdns_packet_new();
    packet->id = q->dns_id;
    packet->opts.rd = 1;
    {
        jdns_packet_question_t *question = jdns_packet_question_new();
        question->qname = jdns_string_new();
        jdns_string_set_cstr(question->qname, (const char *)q->qname);
        question->qtype = q->qtype;
        question->qclass = 0x0001;
        jdns_list_insert(packet->questions, question, -1);
        jdns_packet_question_delete(question);
    }
    if(!jdns_packet_export(packet, JDNS_UNICAST_OUT_MAX))
    {
        _debug_line(s, "outgoing packet export error, not sending");
        jdns_packet_delete(packet);
        return 0;
    }
    return packet;
}

static int _dispatch_async_query(jdns_session_t *s, query_t *q)
{
    jdns_packet_t *packet = _make_query_packet(s, q);
    if(!packet)
        return 0;
    q->async_inflight = 1;
    s->async.send(s, s->cb.app, q->id, packet->raw_data, packet->raw_size);
    jdns_packet_delete(packet);
    return 1;
}

int _queue_packet(jdns_session_t *s, query_t *q, const name_server_t *ns)
{
    jdns_packet_t *packet = _make_query_packet(s, q);
    datagram_t *a;
    if(!packet)
        return 0;

    a = datagram_new();
    a->handle = s->handle;
    if(ns)
    {
        a->dest_address = jdns_address_copy(ns->address);
        a->dest_port = ns->port;
        a->ns_id = ns->id;
    }
    else
    {
        a->dest_address = 0;
        a->dest_port = 0;
        a->ns_id = -1;
    }
    a->data = jdns_copy_array(packet->raw_data, packet->raw_size);
    a->size = packet->raw_size;
    a->query = q;
    jdns_packet_delete(packet);
    list_insert(s->outgoing, a, -1);
    return 1;
}

// return 1 if packets still need to be written
int _unicast_do_writes(jdns_session_t *s, int64_t now);

// return 1 if packets still need to be read
int _unicast_do_reads(jdns_session_t *s, int64_t now);

/* Durations are bounded by the retry policy and JDNS_TTL_MAX. Avoid
 * narrowing the elapsed time after an arbitrarily long sleep. */
static int remaining_ms(int64_t now, int64_t start, int duration)
{
    int64_t elapsed = now - start;
    if(elapsed <= 0)
        return duration;
    return elapsed >= duration ? 0 : duration - (int)elapsed;
}

int jdns_step_unicast(jdns_session_t *s, int64_t now)
{
    int n;
    int need_read = 0;
    int need_write = 0;
    int smallest_time = -1;
    int flags;

    if(s->shutdown == 1)
    {
        jdns_event_t *event = jdns_event_new();
        event->type = JDNS_EVENT_SHUTDOWN;
        _append_event(s, event);
        s->shutdown = 2;
        return 0;
    }

    // expire cached items
    for(n = 0; n < s->cache->count; ++n)
    {
        cache_item_t *i = (cache_item_t *)s->cache->item[n];
        if(now >= i->time_start + (i->ttl * 1000))
        {
            jdns_string_t *str = _make_printable_cstr((const char *)i->qname);
            _debug_line(s, "cache exp [%s]", str->data);
            jdns_string_delete(str);
            list_remove(s->cache, i);
            --n; // adjust position
        }
    }

    need_write = _unicast_do_writes(s, now);
    if(!s->async_unicast)
        need_read = _unicast_do_reads(s, now);

    // calculate next timer (based on queries and cache)
    for(n = 0; n < s->queries->count; ++n)
    {
        query_t *q = (query_t *)(s->queries->item[n]);
        if(q->time_start != -1)
        {
            int timeleft = remaining_ms(now, q->time_start, q->time_next);

            if(smallest_time == -1 || timeleft < smallest_time)
                smallest_time = timeleft;
        }
    }
    for(n = 0; n < s->cache->count; ++n)
    {
        cache_item_t *i = (cache_item_t *)(s->cache->item[n]);
        int timeleft = remaining_ms(now, i->time_start, i->ttl * 1000);

        if(smallest_time == -1 || timeleft < smallest_time)
            smallest_time = timeleft;
    }

    flags = 0;
    if(smallest_time != -1)
    {
        flags |= JDNS_STEP_TIMER;
        s->next_timer = smallest_time;

        // offset it a little bit, so that the user doesn't call
        //  us too early, resulting in a no-op and another timer
        //  of 1 millisecond.
        s->next_timer += 2;
    }
    if(need_read || need_write)
        flags |= JDNS_STEP_HANDLE;
    return flags;
}

int _unicast_do_writes(jdns_session_t *s, int64_t now)
{
    int need_write = 0;
    int n, k;

    for(n = 0; n < s->queries->count; ++n)
    {
        query_t *q;
        int timeleft;
        int giveup;
        name_server_t *ns;
        int already_sending;

        q = (query_t *)s->queries->item[n];

        // nothing to do
        if(q->time_start == -1)
            continue;

        timeleft = remaining_ms(now, q->time_start, q->time_next);
        _debug_line(s, "[%d] next=%d (left=%d)", q->id, q->time_next, timeleft);
        if(timeleft > 0)
            continue;

        if(q->tcp_server)
        {
            name_server_t *ns = detach_tcp(s, q, 1);
            if(server_failure(s, q, ns, now, JDNS_STATUS_TIMEOUT))
            {
                --n;
                continue;
            }
        }

        if(q->step != -1)
        {
            int nxdomain;
            jdns_response_t *r = cache_get_response(s, q->qname, q->qtype, now, &nxdomain);
            if(r)
            {
                _debug_line(s, "[%d] using cached answer", q->id);
                if(nxdomain)
                {
                    finish_query_error(s, q, JDNS_STATUS_NXDOMAIN);
                    --n;
                }
                else if(process_answer(s, r, q))
                {
                    _remove_query_datagrams(s, q);
                    list_remove(s->queries, q);
                    --n; // adjust position
                }

                jdns_response_delete(r);
                continue;
            }
        }

        // inactive
        if(q->step == -1)
        {
            // time up on an inactive query?  remove it
            _debug_line(s, "removing inactive query");
            _remove_query_datagrams(s, q);
            list_remove(s->queries, q);
            --n; // adjust position
            continue;
        }

        giveup = 0;

        // Retry and nameserver selection belong to JDNS only for the
        // classic UDP unicast. A native async transport owns both.
        if(!s->async_unicast && q->step == 8)
            giveup = 1;

        if(!s->async_unicast && s->name_servers->count == 0)
            giveup = 1;

        if(giveup)
        {
            // Exhaustion of retries also settles an earlier NXDOMAIN.
            server_failure(s, q, 0, now, JDNS_STATUS_TIMEOUT);
            --n; // adjust position
            continue;
        }

        // assign a packet id if we don't have one yet
        if(q->dns_id == -1)
        {
            q->dns_id = get_next_dns_id(s);

            // couldn't get an id?
            if(q->dns_id == -1)
            {
                _debug_line(s, "unable to reserve packet id");

                finish_query_error(s, q, JDNS_STATUS_ERROR);
                --n; // adjust position
                continue;
            }
        }

        if(s->async_unicast)
        {
            // Native async transport receives a complete DNS request. No
            // datagram/UDP destination or socket handle is instantiated.
            if(!q->async_inflight && !_dispatch_async_query(s, q))
            {
                finish_query_error(s, q, JDNS_STATUS_ERROR);
                --n; // adjust position
                continue;
            }

            // No JDNS retry timer while the transport owns this request.
            q->time_start = -1;
            ++q->step;
            continue;
        }

        // out of name servers?
        if(q->servers_tried_count == s->name_servers->count)
        {
            // clear the 'tried' list, and start over in retry mode
            query_clear_servers_tried(q);
            q->retrying = 1;
        }

        // find a nameserver that has not been tried
        ns = 0;
        for(k = 0; k < s->name_servers->count; ++k)
        {
            name_server_t *i = (name_server_t *)s->name_servers->item[k];
            if(!query_server_tried(q, i->id))
            {
                ns = i;
                break;
            }
        }

        // Reconfiguration can remove the last untried server.
        if(!ns)
        {
            server_failure(s, q, 0, now, JDNS_STATUS_ERROR);
            --n;
            continue;
        }

        // don't send the packet if there is already one in the queue
        already_sending = 0;
        for(k = 0; k < s->outgoing->count; ++k)
        {
            datagram_t *a = (datagram_t *)s->outgoing->item[k];
            if(a->query == q)
            {
                already_sending = 1;
                break;
            }
        }

        // Send a normal recursive unicast DNS query.
        if(!already_sending)
            _queue_packet(s, q, ns);

        query_add_server_tried(q, ns->id);

        // out of name servers?
        if(q->servers_tried_count == s->name_servers->count)
        {
            // clear the 'tried' list, and start over in retry mode
            query_clear_servers_tried(q);
            q->retrying = 1;
        }

        q->time_start = now;
        q->time_next = q->retrying ? 1500 : 800;
        ++q->step;
    }

    // try to send queued outgoing packets
    for(n = 0; n < s->outgoing->count; ++n)
    {
        datagram_t *a = (datagram_t *)s->outgoing->item[n];
        int ret;

        if(!s->handle_writable)
        {
            need_write = 1;
            break;
        }

        if(a->dest_address)
            _debug_line(s, "SEND %s:%d (size=%d)", a->dest_address->c_str, a->dest_port, a->size);
        else
            _debug_line(s, "SEND managed (size=%d)", a->size);
        _print_hexdump(s, a->data, a->size);

        ret = s->datagram.transport_write(s, s->cb.app, a->handle, a->dest_address, a->dest_port, a->data, a->size);
        if(ret == 0)
        {
            s->handle_writable = 0;
            need_write = 1;
            break;
        }

        if(_intarray_indexOf(a->query->servers_sent, a->query->servers_sent_count, a->ns_id) == -1)
            _intarray_add(&a->query->servers_sent, &a->query->servers_sent_count, a->ns_id);
        list_remove(s->outgoing, a);
        --n; // adjust position
    }

    return need_write;
}

static void cache_add(jdns_session_t *s, const unsigned char *qname, int qtype, int64_t time_start, int ttl, const jdns_rr_t *record)
{
    cache_item_t *i;
    jdns_string_t *str;
    if(ttl == 0)
        return;
    if(s->cache->count >= JDNS_CACHE_MAX)
        return;
    i = cache_item_new();
    i->qname = _ustrdup(qname);
    i->qtype = qtype;
    i->time_start = time_start;
    i->ttl = ttl;
    if(record)
        i->record = jdns_rr_copy(record);
    list_insert(s->cache, i, -1);

    str = _make_printable_cstr((const char *)i->qname);
    _debug_line(s, "cache add [%s] for %d seconds", str->data, i->ttl);
    jdns_string_delete(str);
}

// Replace a complete RRset, including contradictory negative entries.
// A CNAME and ordinary data cannot coexist at the same name (RFC 2181).
static void cache_invalidate(jdns_session_t *s, const unsigned char *qname, int qtype, int alias)
{
    int n;
    for(n = s->cache->count - 1; n >= 0; --n)
    {
        cache_item_t *i = (cache_item_t *)s->cache->item[n];
        if((alias || qtype == CACHE_NXDOMAIN || i->qtype == CACHE_NXDOMAIN || i->qtype == qtype
            || (i->qtype == JDNS_RTYPE_CNAME && i->record)) && jdns_domain_cmp(i->qname, qname))
            list_remove(s->cache, i);
    }
}

static void cache_rrset(jdns_session_t *s, const jdns_response_t *r, int64_t now)
{
    int n;
    const jdns_rr_t *first = r->answerRecords[0];
    int ttl = _min(first->ttl, JDNS_TTL_MAX);
    cache_invalidate(s, first->owner, first->type, first->type == JDNS_RTYPE_CNAME);
    // Never return just part of a cached RRset when cache space is tight.
    if(r->answerCount > JDNS_CACHE_MAX - s->cache->count)
        return;
    for(n = 0; n < r->answerCount; ++n)
        cache_add(s, first->owner, first->type, now, ttl, r->answerRecords[n]);
}

static void cache_nxdomain(jdns_session_t *s, const query_t *q, int64_t now)
{
    int k;
    // RFC 2308 section 1. Only the final target is nonexistent.
    // All TTLs start at receipt, before possible server retries.
    const unsigned char *name = q->qname;
    int64_t received = q->nxdomain_received;
    if(q->nxdomain_aliases)
    {
        for(k = 0; k < q->nxdomain_aliases->answerCount; ++k)
        {
            const jdns_rr_t *rr = q->nxdomain_aliases->answerRecords[k];
            int ttl = _min(rr->ttl, JDNS_TTL_MAX);
            if(received + ttl * 1000 > now)
            {
                cache_invalidate(s, rr->owner, rr->type, 1);
                cache_add(s, rr->owner, rr->type, received, ttl, rr);
            }
            name = rr->data.name;
        }
    }
    if(received + q->nxdomain_ttl * 1000 > now)
    {
        cache_invalidate(s, name, CACHE_NXDOMAIN, 0);
        cache_add(s, name, CACHE_NXDOMAIN, received, q->nxdomain_ttl, 0);
    }
}

static name_server_t *reply_source(const jdns_session_t *s, const query_t *q,
                                    const jdns_address_t *addr, int port)
{
    name_server_t *group = 0;
    int k;
    for(k = 0; k < s->name_servers->count; ++k)
    {
        name_server_t *ns = (name_server_t *)s->name_servers->item[k];
        if(ns->port != port || ns->address->isIpv6 != addr->isIpv6 ||
           _intarray_indexOf(q->servers_sent, q->servers_sent_count, ns->id) == -1)
            continue;
        if(jdns_address_cmp(ns->address, addr))
            return ns;
        /* Legacy unicast mDNS replies come from a responder on the link,
           not from the group address (RFC 6762 §6.7). */
        if(ns->mdns_group)
            group = ns;
    }
    return group;
}

static int start_tcp(jdns_session_t *s, query_t *q, name_server_t *ns, int64_t now)
{
    jdns_packet_t *request;
    int accepted;
    const jdns_address_t *addr = ns->address;
    if(!s->tcp.tcp_send || s->tcp_count >= JDNS_TCP_MAX_ACTIVE || q->step < 0 ||
       (addr->isIpv6 ? addr->addr.v6[0] == 0xff : (addr->addr.v4 >> 28) == 0xe))
        return 0;
    request = _make_query_packet(s, q);
    if(!request)
        return 0;
    q->tcp_id = get_next_qid(s);
    accepted = s->tcp.tcp_send(s, s->cb.app, q->tcp_id, addr, ns->port,
                               request->raw_data, request->raw_size);
    jdns_packet_delete(request);
    if(!accepted)
    {
        q->tcp_id = -1;
        return 0;
    }
    _remove_query_datagrams(s, q);
    q->tcp_server = ns;
    ++s->tcp_count;
    q->time_start = now;
    q->time_next = JDNS_TCP_TIMEOUT_MS;
    return 1;
}

int _unicast_do_reads(jdns_session_t *s, int64_t now)
{
    int need_read;
    int n;

    // let's always ask for reads, just so the user doesn't have to
    //  worry about what should happen to incoming packets otherwise
    need_read = 1;

    if(!s->handle_readable)
        return need_read;

    while(1)
    {
        unsigned char buf[JDNS_UNICAST_IN_MAX];
        int bufsize = JDNS_UNICAST_IN_MAX;
        int ret;
        jdns_packet_t *packet;
        jdns_address_t *addr;
        int port = 0;
        query_t *q;
        name_server_t *ns;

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

        // A TC response may end in the middle of a record. Only a complete
        // matching question may trigger a stream retry. Never deliver its RRs.
        if(!jdns_packet_import(&packet, buf, bufsize))
        {
            jdns_address_delete(addr);
            continue;
        }
        if(!packet->fully_parsed && !(s->tcp.tcp_send && packet->opts.tc))
        {
            jdns_packet_delete(packet);
            jdns_address_delete(addr);
            continue;
        }

        if(packet->fully_parsed)
            _print_packet(s, packet);

        if(s->queries->count == 0)
        {
            _debug_line(s, "we have no queries");

            jdns_address_delete(addr);
            jdns_packet_delete(packet);
            continue;
        }

        // who does it belong to?
        q = 0;
        ns = 0;
        for(n = 0; n < s->queries->count; ++n)
        {
            query_t *i = (query_t *)s->queries->item[n];
            if(i->dns_id == -1)
                continue;

            if(i->dns_id == packet->id)
            {
                q = i;
                break;
            }
        }

        if(q && matches_unicast_reply(packet, q))
            ns = reply_source(s, q, addr, port);
        jdns_address_delete(addr);

        // Another contacted server may still produce a complete response
        // during a stream retry. Never start a second stream for this query.
        if(!ns || (q->tcp_server && (q->tcp_server == ns || packet->opts.tc)))
        {
            _debug_line(s, "ignoring unmatched DNS response");
            jdns_packet_delete(packet);
            continue;
        }

        if(!query_server_failed(q, ns->id) &&
           (!packet->opts.tc || !start_tcp(s, q, ns, now)))
            _process_message(s, packet, now, q, ns);
        jdns_packet_delete(packet);
    }

    return need_read;
}

// Presentation names can contain escaped dots. Only a label boundary
// before an enclosing zone counts, including the root zone.
static int zone_covers(const unsigned char *zone, const unsigned char *name)
{
    const unsigned char *label = name;
    if(zone[0] == '.' && !zone[1])
        return 1;
    while(*label)
    {
        if(jdns_domain_cmp(zone, label))
            return 1;
        while(*label && *label != '.')
        {
            if(*label == '\\' && label[1])
                ++label;
            ++label;
        }
        if(*label)
            ++label;
    }
    return 0;
}

// RFC 2308 sections 3 and 5. A zero TTL is a valid denial for this
// transaction only. Return -1 for a referral or unusable authority data.
static int negative_ttl(const jdns_packet_t *packet, const unsigned char *name, int *has_soa)
{
    const jdns_packet_resource_t *soa = 0;
    int n, at = 0, referral = 0;
    unsigned long minimum = 0;
    *has_soa = 0;
    for(n = 0; n < packet->authorityRecords->count; ++n)
    {
        const jdns_packet_resource_t *rr = (const jdns_packet_resource_t *)packet->authorityRecords->item[n];
        if(rr->qclass != 1)
            continue;
        if(rr->qtype == JDNS_RTYPE_NS)
            referral = 1;
        if(rr->qtype == 6) // SOA
        {
            if(soa || !zone_covers(rr->qname->data, name))
                return -1;
            soa = rr;
        }
    }
    if(!soa)
        return referral ? -1 : 0;

    // MNAME and RNAME may use packet compression. Five 32-bit numbers
    // follow them, ending with MINIMUM.
    for(n = 0; n < 2; ++n)
    {
        jdns_string_t *field;
        if(!jdns_packet_resource_read_name(soa, packet, &at, &field))
            return -1;
        jdns_string_delete(field);
    }
    if(soa->rdlength - at != 20)
        return -1;
    for(n = at + 16; n < soa->rdlength; ++n)
        minimum = (minimum << 8) | soa->rdata[n];
    *has_soa = 1;
    if(minimum > soa->ttl)
        minimum = soa->ttl;
    return _min((int)minimum, JDNS_TTL_MAX);
}

// Read only answers connected to the question. An unrelated answer or an
// additional record must never seed a later query. Do not cache a partial
// RRset when a member fails to decode.
static jdns_response_t *unicast_rrset(const jdns_packet_t *packet, const unsigned char *name, int type)
{
    int n;
    jdns_response_t *r = jdns_response_new();
    for(n = 0; n < packet->answerRecords->count; ++n)
    {
        const jdns_packet_resource_t *res = (const jdns_packet_resource_t *)packet->answerRecords->item[n];
        jdns_rr_t *rr;
        int k;
        if(res->qclass != 1 || !jdns_domain_cmp(res->qname->data, name))
            continue;
        if(type != JDNS_RTYPE_ANY && res->qtype != type && res->qtype != JDNS_RTYPE_CNAME)
            continue;
        rr = jdns_rr_from_resource(res, packet);
        if(!rr)
            goto error;
        for(k = 0; k < r->answerCount; ++k)
        {
            if(_cmp_rr(r->answerRecords[k], rr))
            {
                r->answerRecords[k]->ttl = _min(r->answerRecords[k]->ttl, rr->ttl);
                break;
            }
        }
        if(k == r->answerCount)
            jdns_response_append_answer(r, rr);
        jdns_rr_delete(rr);
        if(type != JDNS_RTYPE_ANY && r->answerCount > 1
           && (res->qtype == JDNS_RTYPE_CNAME || r->answerRecords[0]->type == JDNS_RTYPE_CNAME))
            goto error;
    }
    if(type != JDNS_RTYPE_ANY && r->answerCount > 1)
    {
        // RFC 2181 section 5.2. Use one lifetime for the entire RRset.
        int ttl = r->answerRecords[0]->ttl;
        for(n = 1; n < r->answerCount; ++n)
            ttl = _min(ttl, r->answerRecords[n]->ttl);
        for(n = 0; n < r->answerCount; ++n)
            r->answerRecords[n]->ttl = ttl;
    }
    return r;

error:
    jdns_response_delete(r);
    return 0;
}

static jdns_response_t *unicast_answer(jdns_session_t *s, const jdns_packet_t *packet, query_t *q,
                                       const name_server_t *ns, int64_t now)
{
    const unsigned char *name = q->qname;
    jdns_response_t *aliases[JDNS_CNAME_MAX];
    jdns_response_t *r;
    int n, count = 0;
    if(packet->opts.rcode == 3)
    {
        // Do not commit any part of this denial until other servers have
        // had a chance to return a positive response.
        q->nxdomain = 1;
        q->nxdomain_server_id = ns ? ns->id : -1;
        q->nxdomain_received = now;
        q->nxdomain_ttl = 0;
        jdns_response_delete(q->nxdomain_aliases);
        q->nxdomain_aliases = 0;
    }
    for(;;)
    {
        r = unicast_rrset(packet, name, q->qtype);
        if(!r)
            goto done;
        if(q->qtype == JDNS_RTYPE_ANY || q->qtype == JDNS_RTYPE_CNAME
           || !r->answerCount || r->answerRecords[0]->type != JDNS_RTYPE_CNAME)
            break;
        if(count + q->cname_chain_count >= JDNS_CNAME_MAX)
            goto error;
        aliases[count++] = r;
        name = r->answerRecords[0]->data.name;
    }

    if(r->answerCount && packet->opts.rcode == 3)
        goto error;
    if(!r->answerCount)
    {
        int has_soa;
        int ttl = negative_ttl(packet, name, &has_soa);
        if(packet->opts.rcode == 3)
        {
            if(ttl > 0 && (count || !packet->ancount))
            {
                q->nxdomain_ttl = ttl;
                if(count)
                {
                    q->nxdomain_aliases = jdns_response_new();
                    for(n = 0; n < count; ++n)
                        jdns_response_append_answer(q->nxdomain_aliases, aliases[n]->answerRecords[0]);
                }
            }
            goto error;
        }
        if(count && !has_soa)
        {
            // The packet only carried aliases. Follow the final one using
            // the regular child-query path, even when its TTL is zero.
            jdns_response_delete(r);
            r = aliases[--count];
            q->cname_chain_count += count;
        }
        else
        {
            if(ttl < 0 || (!count && packet->ancount))
                goto error;
            if(q->qtype != JDNS_RTYPE_ANY)
            {
                cache_invalidate(s, name, q->qtype, 0);
                cache_add(s, name, q->qtype, now, ttl, 0);
            }
        }
    }

    // Validate the entire chain before committing any of its RRsets.
    for(n = 0; n < count; ++n)
        cache_rrset(s, aliases[n], now);
    if(q->qtype != JDNS_RTYPE_ANY && r->answerCount)
        cache_rrset(s, r, now);
    goto done;

error:
    jdns_response_delete(r);
    r = 0;
done:
    for(n = 0; n < count; ++n)
        jdns_response_delete(aliases[n]);
    return r;
}

void _process_message(jdns_session_t *s, jdns_packet_t *packet, int64_t now, query_t *q, name_server_t *ns)
{
    jdns_response_t *r = 0;
    if(packet->opts.opcode != 0)
        return;

    // A truncated reply is a server failure, even if all declared records
    // happen to fit. Never pass its contents to the answer or cache paths.
    if(!packet->opts.tc && (packet->opts.rcode == 0 || packet->opts.rcode == 3))
    {
        r = unicast_answer(s, packet, q, ns, now);
        if(r)
        {
            append_supplementary(packet, r, 0xffff);
            _print_records(s, r, q->qname);
        }
    }

    if(!r)
    {
        server_failure(s, q, ns, now, JDNS_STATUS_ERROR);
        return;
    }

    // A validated UDP answer from another endpoint won the race. Revoke
    // the pending stream even if the answer starts a new CNAME lookup.
    if(q->tcp_server)
        detach_tcp(s, q, 1);
    if(q->step == -1 || process_answer(s, r, q))
    {
        _remove_query_datagrams(s, q);
        list_remove(s->queries, q);
    }
    jdns_response_delete(r);
}

static int process_answer(jdns_session_t *s, jdns_response_t *r, query_t *q)
{
    int k;
    // all we got was a cname that we didn't ask for?
    if(r->answerCount == 1 && r->answerRecords[0]->type == JDNS_RTYPE_CNAME && q->qtype != JDNS_RTYPE_CNAME && q->qtype != JDNS_RTYPE_ANY)
    {
        query_t *new_q;

        _debug_line(s, "all we got was a cname, following the chain ...");

        // max chain count, bail
        if(q->cname_chain_count >= JDNS_CNAME_MAX)
        {
            // report event to any requests listening
            for(k = 0; k < q->req_ids_count; ++k)
            {
                jdns_event_t *event = jdns_event_new();
                event->type = JDNS_EVENT_RESPONSE;
                event->id = q->req_ids[k];
                event->status = JDNS_STATUS_ERROR;
                _append_event_and_hold_id(s, event);
            }

            // report error to parent
            if(q->cname_parent)
            {
                // report event to any requests listening
                query_t *cq = q->cname_parent;
                for(k = 0; k < cq->req_ids_count; ++k)
                {
                    jdns_event_t *event = jdns_event_new();
                    event->type = JDNS_EVENT_RESPONSE;
                    event->id = cq->req_ids[k];
                    event->status = JDNS_STATUS_ERROR;
                    _append_event_and_hold_id(s, event);
                }
                list_remove(s->queries, cq);
            }

            return 1;
        }

        new_q = _get_query(s, r->answerRecords[0]->data.name, q->qtype, 1);

        // is the current query a child query? (has a parent)
        if(q->cname_parent)
        {
            // if so, then set new_q as the new child
            new_q->cname_chain_count = q->cname_chain_count + 1;
            new_q->cname_parent = q->cname_parent;
            new_q->cname_parent->cname_child = new_q;

            // and delete the current query
            return 1;
        }
        else
        {
            // otherwise, the current query becomes a parent, with
            //   new_q set as the child
            new_q->cname_chain_count = q->cname_chain_count + 1;
            new_q->cname_parent = q;
            q->cname_child = new_q;
            q->time_start = -1;
            q->dns_id = -1; // don't handle responses
            _remove_query_datagrams(s, q);
        }
    }

    // if this query now has a child, then don't report events or delete
    if(q->cname_child)
        return 0;

    // report event to any requests listening
    for(k = 0; k < q->req_ids_count; ++k)
    {
        jdns_event_t *event = jdns_event_new();
        event->type = JDNS_EVENT_RESPONSE;
        event->id = q->req_ids[k];
        event->status = JDNS_STATUS_SUCCESS;
        event->response = jdns_response_copy(r);
        _append_event_and_hold_id(s, event);
    }

    // report to parent
    if(q->cname_parent)
    {
        // report event to any requests listening
        query_t *cq = q->cname_parent;
        for(k = 0; k < cq->req_ids_count; ++k)
        {
            jdns_event_t *event = jdns_event_new();
            event->type = JDNS_EVENT_RESPONSE;
            event->id = cq->req_ids[k];
            event->status = JDNS_STATUS_SUCCESS;
            event->response = jdns_response_copy(r);
            _append_event_and_hold_id(s, event);
        }
        list_remove(s->queries, cq);
    }

    return 1;
}
