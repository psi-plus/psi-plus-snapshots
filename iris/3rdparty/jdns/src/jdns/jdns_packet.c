/*
 * Copyright (C) 2006  Justin Karneges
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

#include "jdns_packet.h"

#include "jdns_p.h"

// maximum length of a sublabel
#define MAX_SUBLABEL_LENGTH  63

// maximum length of a label, including final terminating zero (root sublabel)
//   according to RFC 2181, the maximum length is 255, not counting the root
//   sublabel.  so, with the root sublabel, that means a max length of 256.
#define MAX_LABEL_LENGTH     256

// jer's endian functions
static unsigned short int net2short(const unsigned char **bufp)
{
    unsigned short int i;
    i = **bufp;
    i <<= 8;
    i |= *(*bufp + 1);
    *bufp += 2;
    return i;
}

static unsigned long int net2long(const unsigned char **bufp)
{
    unsigned long int l;
    l = **bufp;
    l <<= 8;
    l |= *(*bufp + 1);
    l <<= 8;
    l |= *(*bufp + 2);
    l <<= 8;
    l |= *(*bufp + 3);
    *bufp += 4;
    return l;
}

static void short2net(unsigned short int i, unsigned char **bufp)
{
    *(*bufp + 1) = (unsigned char)i;
    i >>= 8;
    **bufp = (unsigned char)i;
    *bufp += 2;
}

static void long2net(unsigned long int l, unsigned char **bufp)
{
    *(*bufp + 3) = (unsigned char)l;
    l >>= 8;
    *(*bufp + 2) = (unsigned char)l;
    l >>= 8;
    *(*bufp + 1) = (unsigned char)l;
    l >>= 8;
    **bufp = (unsigned char)l;
    *bufp += 4;
}

// label stuff
typedef struct jdns_packet_label
{
    JDNS_OBJECT
    int offset;
    jdns_string_t *value;
} jdns_packet_label_t;

static void jdns_packet_label_delete(jdns_packet_label_t *a);
static jdns_packet_label_t *jdns_packet_label_copy(const jdns_packet_label_t *a);
JDNS_OBJECT_ADAPTERS(jdns_packet_label)

static jdns_packet_label_t *jdns_packet_label_new()
{
    jdns_packet_label_t *a = JDNS_OBJECT_NEW(jdns_packet_label);
    a->offset = 0;
    a->value = 0;
    return a;
}

jdns_packet_label_t *jdns_packet_label_copy(const jdns_packet_label_t *a)
{
    jdns_packet_label_t *c = jdns_packet_label_new();
    c->offset = a->offset;
    if(a->value)
        c->value = jdns_string_copy(a->value);
    return c;
}

void jdns_packet_label_delete(jdns_packet_label_t *a)
{
    if(!a)
        return;
    jdns_string_delete(a->value);
    jdns_object_free(a);
}

// gets an offset for decompression.  does range and hop count checking also
static int getoffset(const unsigned char *str, int refsize, int *hopsleft)
{
    unsigned short int x;
    // RFC 1035 section 4.1.4: only 11xxxxxx starts a pointer.
    // Both readlabel and matchlabel route every non-ordinary label here.
    if((str[0] & 0xc0) != 0xc0 || *hopsleft <= 0)
        return -1;
    --(*hopsleft);
    x = str[0] & 0x3f;
    x <<= 8;
    x |= str[1];
    // stay in bounds
    if(x >= refsize)
        return -1;
    return x;
}

static int readlabel_checked(const unsigned char *in, int insize, const unsigned char *ref, int refsize,
                             int *_at, jdns_string_t **name, unsigned char *known)
{
    int at;
    // string format is one character smaller than dns format.  e.g.:
    //   dns:    [7] affinix [3] com [0] = 13 bytes
    //   string: "affinix.com."          = 12 bytes
    // only exception is '.' itself, but that won't influence the max.
    unsigned char out[4 * MAX_LABEL_LENGTH];
    int out_size, wire_size = 1;
    const unsigned char *label, *last;
    int hopped_yet;
    int hopsleft;
    int label_size;

    at = *_at;

    // stay in range
    if(at < 0 || at >= insize)
        return 0;

    out_size = 0;
    label = in + at;
    hopped_yet = 0;
    last = in + insize;
    while(1)
    {
        // need a byte
        if(label >= last)
            goto error;

        // we make this a while loop instead of an 'if', in case
        //   there's a pointer to a pointer.  as a precaution,
        //   we will hop no more than 8 times
        hopsleft = 8;
        while(*label & 0xc0)
        {
            int offset;

            // need the next byte, too
            if(last - label < 2)
                goto error;

            offset = getoffset(label, refsize, &hopsleft);
            if(offset == -1)
                goto error;

            // PUSH pointers must start at a previously decoded suffix.
            if(known && (!known[offset] || ref + offset >= label))
                goto error;
            if(known)
                known[label - ref] = 1;
            label = ref + offset;
            if(!hopped_yet)
            {
                at += 2;
                hopped_yet = 1;
                last = ref + refsize;
            }

            // need a byte
            if(label >= last)
                goto error;
        }

        if(known)
            known[label - ref] = 1;
        label_size = *label & 0x3f;

        // null label?  then we're done
        if(label_size == 0)
        {
            if(!hopped_yet)
                ++at;
            break;
        }

        // enough source bytes? (length byte + length)
        if(last - label < label_size + 1)
            goto error;

        // Presentation escaping can be longer than the wire name. Keep
        // the RFC 1035 255-octet wire limit independent of the output size.
        wire_size += label_size + 1;
        if(wire_size > 255)
            goto error;
        {
            int n;
            for(n = 1; n <= label_size; ++n)
            {
                unsigned char c = label[n];
                if(c == '.' || c == '\\')
                {
                    out[out_size++] = '\\';
                    out[out_size++] = c;
                }
                else if(c < 32 || c == 127)
                {
                    out[out_size++] = '\\';
                    out[out_size++] = '0' + c / 100;
                    out[out_size++] = '0' + (c / 10) % 10;
                    out[out_size++] = '0' + c % 10;
                }
                else
                    out[out_size++] = c;
            }
        }
        out[out_size++] = '.';

        if(!hopped_yet)
            at += label_size + 1;

        label += label_size + 1;
    }

    *_at = at;
    *name = jdns_string_new();
    if(out_size == 0)
        out[out_size++] = '.'; // the root name has one presentation separator
    jdns_string_set(*name, out, out_size);
    return 1;

error:
    return 0;
}

static int readlabel(const unsigned char *in, int insize, const unsigned char *ref, int refsize,
                     int *at, jdns_string_t **name)
{
    return readlabel_checked(in, insize, ref, refsize, at, name, NULL);
}

int jdns_packet_push_owner(const jdns_packet_t *p, int *at, jdns_string_t **name)
{
    return readlabel_checked(p->raw_data, p->raw_size, p->raw_data, p->raw_size, at, name, p->push_labels);
}


// this function compares labels in label format:
//   [length] [value ...] [length] [value ...] [0]
static int matchlabel(const unsigned char *a, int asize, const unsigned char *b, int bsize, const unsigned char *ref, int refsize, int ahopsleft, int bhopsleft)
{
    int n, alen, blen, offset;

    if(asize < 1 || bsize < 1)
        return 0;

    // always ensure we get called without a pointer
    if(*a & 0xc0)
    {
        if(asize < 2)
            return 0;
        offset = getoffset(a, refsize, &ahopsleft);
        if(offset == -1)
            return 0;
        return matchlabel(ref + offset, refsize - offset, b, bsize, ref, refsize, ahopsleft, bhopsleft);
    }
    if(*b & 0xc0)
    {
        if(bsize < 2)
            return 0;
        offset = getoffset(b, refsize, &bhopsleft);
        if(offset == -1)
            return 0;
        return matchlabel(a, asize, ref + offset, refsize - offset, ref, refsize, ahopsleft, bhopsleft);
    }

    alen = *a & 0x3f;
    blen = *b & 0x3f;

    // must be same length
    if(alen != blen)
        return 0;

    // done?
    if(alen == 0)
        return 1;

    // length byte + length + first byte of next label
    if(asize < alen + 2)
        return 0;
    if(bsize < blen + 2)
        return 0;

    // compare the value
    for(n = 1; n < alen + 1; ++n)
    {
        if(a[n] != b[n])
            return 0;
    }

    // try next labels
    n = alen + 1;
    return matchlabel(a + n, asize - n, b + n, bsize - n, ref, refsize, ahopsleft, bhopsleft);
}

// Convert an absolute DNS presentation name, including RFC 1035 escapes.
// DNS-SD instance labels may contain literal dots and backslashes (RFC 6763).
static int presentation_to_label(const unsigned char *name, int size, unsigned char *label)
{
    int at = 0, out = 1, start = 0, len = 0;
    if(size == 1 && name[0] == '.')
    {
        label[0] = 0;
        return 1;
    }
    if(size < 2 || size > 4 * 255 || name[size - 1] != '.')
        return -1;
    while(at < size)
    {
        unsigned char c = name[at++];
        if(c == '.')
        {
            if(len == 0)
                return -1;
            label[start] = (unsigned char)len;
            if(out >= 255)
                return -1;
            if(at == size)
            {
                label[out++] = 0;
                return out;
            }
            start = out++;
            len = 0;
            continue;
        }
        if(c == '\\')
        {
            if(at >= size)
                return -1;
            c = name[at++];
            if(c >= '0' && c <= '9')
            {
                int value;
                if(at + 1 >= size || name[at] < '0' || name[at] > '9'
                   || name[at + 1] < '0' || name[at + 1] > '9')
                    return -1;
                value = (c - '0') * 100 + (name[at] - '0') * 10 + name[at + 1] - '0';
                if(value > 255)
                    return -1;
                c = (unsigned char)value;
                at += 2;
            }
        }
        else if(c == 0)
            return -1;
        if(++len > MAX_SUBLABEL_LENGTH || out >= 254)
            return -1;
        label[out++] = c;
    }
    return -1; // missing the final, unescaped root separator
}

/* Normalize the user's spelling once, using the same wire size checks
 * and escaping as imported questions. An escaped final dot is label data. */
jdns_string_t *jdns_packet_query_name(const unsigned char *name)
{
    unsigned char absolute[4 * 255 + 1], wire[MAX_LABEL_LENGTH];
    jdns_string_t *result;
    size_t size = _ustrlen(name);
    int length, at = 0;
    if(size > 4 * 255)
        return 0;
    length = presentation_to_label(name, (int)size, wire);
    if(length < 0)
    {
        memcpy(absolute, name, size);
        absolute[size] = '.';
        length = presentation_to_label(absolute, (int)size + 1, wire);
    }
    if(length < 0 || !readlabel(wire, length, wire, length, &at, &result))
        return 0;
    return result;
}

int jdns_packet_name_isvalid(const unsigned char *name, size_t size)
{
    unsigned char label[MAX_LABEL_LENGTH];
    // Only protect the size_t-to-int conversion here. The parser below
    // already enforces DNS presentation and wire-format length limits.
    if(size > INT_MAX)
        return 0;
    return presentation_to_label(name, (int)size, label) > 0;
}

// label points to a MAX_LABEL_LENGTH-byte buffer.
int jdns_packet_encode_name(const jdns_string_t *name, unsigned char *label)
{
    return presentation_to_label(name->data, name->size, label);
}

// lookup list is made of jdns_packet_labels
static int writelabel(const jdns_string_t *name, int at, int left, unsigned char **bufp, jdns_list_t *lookup)
{
    unsigned char label[MAX_LABEL_LENGTH];
    int n, i, len;
    unsigned char *l;
    unsigned char *ref;
    int refsize;

    len = jdns_packet_encode_name(name, label);
    if(len == -1)
        return 0;

    ref = *bufp - at;
    refsize = at + left;
    for(n = 0; lookup && label[n]; n += label[n] + 1)
    {
        for(i = 0; i < lookup->count; ++i)
        {
            jdns_packet_label_t *pl = (jdns_packet_label_t *)lookup->item[i];

            if(matchlabel(label + n, len - n, pl->value->data, pl->value->size, ref, refsize, 8, 8))
            {
                // set up a pointer right here, overwriting
                //   the length byte and the first content
                //   byte of this section within 'label'.
                //   this is safe, because the length value
                //   will always be greater than zero,
                //   ensuring we have two bytes available to
                //   use.
                l = label + n;
                short2net((unsigned short int)pl->offset, &l);
                label[n] |= 0xc0;
                len = n + 2; // cut things short
                break;
            }
        }
        if(label[n] & 0xc0) // double loop, so break again
            break;
    }

    if(left < len)
        return 0;

    // copy into buffer, point there now
    memcpy(*bufp, label, len);
    l = *bufp;
    *bufp += len;

    // for each new label, store its location for future compression
    for(n = 0; lookup && l[n]; n += l[n] + 1)
    {
        jdns_string_t *str;
        jdns_packet_label_t *pl;
        if(l[n] & 0xc0)
            break;

        pl = jdns_packet_label_new();
        str = jdns_string_new();
        jdns_string_set(str, l + n, len - n);
        pl->offset = (int)(l + n - ref);
        pl->value = str;
        jdns_list_insert(lookup, pl, -1);
    }

    return 1;
}

//----------------------------------------------------------------------------
// jdns_packet_write
//----------------------------------------------------------------------------
#define JDNS_PACKET_WRITE_RAW  0
#define JDNS_PACKET_WRITE_NAME 1

struct jdns_packet_write
{
    JDNS_OBJECT
    int type;
    jdns_string_t *value;
};

void jdns_packet_write_delete(jdns_packet_write_t *a);
jdns_packet_write_t *jdns_packet_write_copy(const jdns_packet_write_t *a);
JDNS_OBJECT_ADAPTERS(jdns_packet_write)

jdns_packet_write_t *jdns_packet_write_new()
{
    jdns_packet_write_t *a = JDNS_OBJECT_NEW(jdns_packet_write);
    a->type = 0;
    a->value = 0;
    return a;
}

jdns_packet_write_t *jdns_packet_write_copy(const jdns_packet_write_t *a)
{
    jdns_packet_write_t *c = jdns_packet_write_new();
    c->type = a->type;
    if(a->value)
        c->value = jdns_string_copy(a->value);
    return c;
}

void jdns_packet_write_delete(jdns_packet_write_t *a)
{
    if(!a)
        return;
    jdns_string_delete(a->value);
    jdns_object_free(a);
}

//----------------------------------------------------------------------------
// jdns_packet_question
//----------------------------------------------------------------------------
JDNS_OBJECT_ADAPTERS(jdns_packet_question)

jdns_packet_question_t *jdns_packet_question_new()
{
    jdns_packet_question_t *a = JDNS_OBJECT_NEW(jdns_packet_question);
    a->qname = 0;
    a->qtype = 0;
    a->qclass = 0;
    return a;
}

jdns_packet_question_t *jdns_packet_question_copy(const jdns_packet_question_t *a)
{
    jdns_packet_question_t *c = jdns_packet_question_new();
    if(a->qname)
        c->qname = jdns_string_copy(a->qname);
    c->qtype = a->qtype;
    c->qclass = a->qclass;
    return c;
}

void jdns_packet_question_delete(jdns_packet_question_t *a)
{
    if(!a)
        return;
    jdns_string_delete(a->qname);
    jdns_object_free(a);
}

//----------------------------------------------------------------------------
// jdns_packet_resource
//----------------------------------------------------------------------------
JDNS_OBJECT_ADAPTERS(jdns_packet_resource)

jdns_packet_resource_t *jdns_packet_resource_new()
{
    jdns_packet_resource_t *a = JDNS_OBJECT_NEW(jdns_packet_resource);
    a->qname = 0;
    a->qtype = 0;
    a->qclass = 0;
    a->ttl = 0;
    a->rdlength = 0;
    a->rdata = 0;

    a->writelog = jdns_list_new();
    a->writelog->valueList = 1;
    return a;
}

jdns_packet_resource_t *jdns_packet_resource_copy(const jdns_packet_resource_t *a)
{
    jdns_packet_resource_t *c = jdns_packet_resource_new();
    if(a->qname)
        c->qname = jdns_string_copy(a->qname);
    c->qtype = a->qtype;
    c->qclass = a->qclass;
    c->ttl = a->ttl;
    c->rdlength = a->rdlength;
    c->rdata = jdns_copy_array(a->rdata, a->rdlength);

    jdns_list_delete(c->writelog);
    c->writelog = jdns_list_copy(a->writelog);
    return c;
}

void jdns_packet_resource_delete(jdns_packet_resource_t *a)
{
    if(!a)
        return;
    jdns_string_delete(a->qname);
    if(a->rdata)
        jdns_free(a->rdata);
    jdns_list_delete(a->writelog);
    jdns_object_free(a);
}

void jdns_packet_resource_add_bytes(jdns_packet_resource_t *a, const unsigned char *data, int size)
{
    jdns_packet_write_t *write = jdns_packet_write_new();
    write->type = JDNS_PACKET_WRITE_RAW;
    write->value = jdns_string_new();
    jdns_string_set(write->value, data, size);
    jdns_list_insert_value(a->writelog, write, -1);
    jdns_packet_write_delete(write);
}

void jdns_packet_resource_add_name(jdns_packet_resource_t *a, const jdns_string_t *name)
{
    jdns_packet_write_t *write = jdns_packet_write_new();
    write->type = JDNS_PACKET_WRITE_NAME;
    write->value = jdns_string_copy(name);
    jdns_list_insert_value(a->writelog, write, -1);
    jdns_packet_write_delete(write);
}

int jdns_packet_resource_read_name(const jdns_packet_resource_t *a, const jdns_packet_t *p, int *at, jdns_string_t **name)
{
    return readlabel_checked(a->rdata, a->rdlength, p->raw_data, p->raw_size, at, name, p->push_labels);
}

//----------------------------------------------------------------------------
// jdns_packet
//----------------------------------------------------------------------------

// note: both process_qsection and process_rrsection modify the 'dest' list,
//   even if later items cause an error.  this turns out to be convenient
//   for handling truncated dns packets

static int process_qsection(jdns_list_t *dest, int count, const unsigned char *data, int size, const unsigned char **bufp)
{
    int n;
    int offset, at;
    jdns_string_t *name = 0;
    const unsigned char *buf;

    buf = *bufp;
    for(n = 0; n < count; ++n)
    {
        jdns_packet_question_t *q;

        offset = (int)(buf - data);
        at = 0;

        if(!readlabel(data + offset, size - offset, data, size, &at, &name))
            goto error;

        offset += at;

        // need 4 more bytes
        if(size - offset < 4)
            goto error;

        buf = data + offset;

        q = jdns_packet_question_new();
        q->qname = name;
        name = 0;
        q->qtype = net2short(&buf);
        q->qclass = net2short(&buf);

        jdns_list_insert_value(dest, q, -1);
        jdns_packet_question_delete(q);
    }

    *bufp = buf;
    return 1;

error:
    jdns_string_delete(name);
    return 0;
}

static int process_rrsection(jdns_list_t *dest, int count, const unsigned char *data, int size, const unsigned char **bufp)
{
    int n;
    int offset, at;
    jdns_string_t *name = 0;
    const unsigned char *buf;

    buf = *bufp;
    for(n = 0; n < count; ++n)
    {
        jdns_packet_resource_t *r;

        offset = (int)(buf - data);
        at = 0;

        if(!readlabel(data + offset, size - offset, data, size, &at, &name))
            goto error;

        offset += at;

        // need 10 more bytes
        if(offset + 10 > size)
            goto error;

        buf = data + offset;

        r = jdns_packet_resource_new();
        r->qname = name;
        name = 0;
        r->qtype = net2short(&buf);
        r->qclass = net2short(&buf);
        r->ttl = net2long(&buf);

        // per RFC 2181, ttl is supposed to be a 31 bit number.  if
        //   the top bit of the 32 bit field is 1, then entire ttl is
        //   to be considered 0.
        if(r->ttl & 0x80000000)
            r->ttl = 0;

        r->rdlength = net2short(&buf);

        offset = (int)(buf - data);

        // make sure we have enough for the rdata
        if(size - offset < r->rdlength)
        {
            jdns_packet_resource_delete(r);
            goto error;
        }

        r->rdata = jdns_copy_array(buf, r->rdlength);
        buf += r->rdlength;

        jdns_list_insert_value(dest, r, -1);
        jdns_packet_resource_delete(r);
    }

    *bufp = buf;
    return 1;

error:
    jdns_string_delete(name);
    return 0;
}

static int append_qsection(const jdns_list_t *src, int at, int left, unsigned char **bufp, jdns_list_t *lookup)
{
    unsigned char *buf, *start, *last;
    int n;

    buf = *bufp;
    start = buf - at;
    last = buf + left;
    for(n = 0; n < src->count; ++n)
    {
        jdns_packet_question_t *q = (jdns_packet_question_t *)src->item[n];

        if(!writelabel(q->qname, (int)(buf - start), (int)(last - buf), &buf, lookup))
            goto error;

        if(buf + 4 > last)
            goto error;

        short2net(q->qtype, &buf);
        short2net(q->qclass, &buf);
    }

    *bufp = buf;
    return 1;

error:
    return 0;
}

static int write_rdata(const jdns_packet_resource_t *r, unsigned char *start,
                       unsigned char *last, unsigned char **bufp, jdns_list_t *lookup)
{
    unsigned char *buf = *bufp;
    int i;
    for(i = 0; i < r->writelog->count; ++i)
    {
        const jdns_packet_write_t *write = (const jdns_packet_write_t *)r->writelog->item[i];
        if(write->type == JDNS_PACKET_WRITE_RAW)
        {
            if(write->value->size > last - buf)
                return 0;
            memcpy(buf, write->value->data, write->value->size);
            buf += write->value->size;
        }
        else if(!writelabel(write->value, (int)(buf - start), (int)(last - buf), &buf, lookup))
            return 0;
    }
    *bufp = buf;
    return 1;
}

/* RFC 6762 sections 8.2 and 18.14. Expand only the name fields for which
 * compression is allowed. Copy all other bytes verbatim, including case. */
jdns_string_t *jdns_packet_resource_data(const jdns_packet_resource_t *r, const jdns_packet_t *packet)
{
    int at = 0, names = 0, tail = 0;
    jdns_string_t *result = jdns_string_new();
    unsigned char *buf;
    if(!packet)
    {
        int i, size = 0;
        for(i = 0; i < r->writelog->count; ++i)
        {
            const jdns_packet_write_t *w = (const jdns_packet_write_t *)r->writelog->item[i];
            int len = w->type == JDNS_PACKET_WRITE_RAW ? w->value->size : MAX_LABEL_LENGTH;
            if(len > 65535 - size)
                goto error;
            size += len;
        }
        buf = result->data = (unsigned char *)jdns_alloc(size + 1);
        if(!write_rdata(r, buf, buf + size, &buf, NULL))
            goto error;
    }
    else
    {
        switch(r->qtype)
        {
            case JDNS_RTYPE_NS:
            case JDNS_RTYPE_CNAME:
            case JDNS_RTYPE_PTR:
            case 39: // DNAME
                names = 1;
                break;
            case JDNS_RTYPE_MX:
            case 18: // AFSDB
            case 21: // RT
            case 36: // KX
                at = 2;
                names = 1;
                break;
            case JDNS_RTYPE_SRV:
                at = 6;
                names = 1;
                break;
            case 6: // SOA
                names = 2;
                tail = 20;
                break;
            case 17: // RP
            case 26: // PX
                at = r->qtype == 26 ? 2 : 0;
                names = 2;
                break;
            case 47: // NSEC
                names = 1;
                tail = -1;
                break;
            default:
                tail = r->rdlength;
                break;
        }
        if(at > r->rdlength)
            goto error;
        buf = result->data = (unsigned char *)jdns_alloc(r->rdlength + names * MAX_LABEL_LENGTH + 1);
        if(at)
        {
            memcpy(buf, r->rdata, at);
            buf += at;
        }
        while(names--)
        {
            jdns_string_t *name;
            int length;
            if(!jdns_packet_resource_read_name(r, packet, &at, &name))
                goto error;
            length = jdns_packet_encode_name(name, buf);
            jdns_string_delete(name);
            if(length < 0)
                goto error;
            buf += length;
        }
        if(tail >= 0 && tail != r->rdlength - at)
            goto error;
        if(at < r->rdlength)
        {
            memcpy(buf, r->rdata + at, r->rdlength - at);
            buf += r->rdlength - at;
        }
    }
    *buf = 0;
    result->size = (int)(buf - result->data);
    return result;

error:
    jdns_string_delete(result);
    return NULL;
}

static int append_rrsection(const jdns_list_t *src, int at, int left, unsigned char **bufp,
                            jdns_list_t *lookup, int legacy)
{
    unsigned char *buf, *start, *last, *rdlengthp;
    int n, i;

    buf = *bufp;
    start = buf - at;
    last = buf + left;
    for(n = 0; n < src->count; ++n)
    {
        jdns_packet_resource_t *r = (jdns_packet_resource_t *)src->item[n];

        if(!writelabel(r->qname, (int)(buf - start), (int)(last - buf), &buf, lookup))
            goto error;

        if(buf + 10 > last)
            goto error;

        short2net(r->qtype, &buf);
        short2net(r->qclass, &buf);
        long2net(r->ttl, &buf);

        // skip over rdlength
        rdlengthp = buf;
        buf += 2;

        // Legacy SRV targets must be written without compression (RFC 6762 section 18.14).
        if(!write_rdata(r, start, last, &buf, legacy && r->qtype == JDNS_RTYPE_SRV ? NULL : lookup))
            goto error;

        i = (int)(buf - rdlengthp); // should be rdata size + 2
        if(i - 2 > 0xffff)
            goto error; // the wire rdlength is 16-bit
        short2net((unsigned short int)(i - 2), &rdlengthp);
    }

    *bufp = buf;
    return 1;

error:
    return 0;
}

JDNS_OBJECT_ADAPTERS(jdns_packet)

jdns_packet_t *jdns_packet_new()
{
    jdns_packet_t *a = JDNS_OBJECT_NEW(jdns_packet);
    a->id = 0;
    a->opts.qr = 0;
    a->opts.opcode = 0;
    a->opts.aa = 0;
    a->opts.tc = 0;
    a->opts.rd = 0;
    a->opts.ra = 0;
    a->opts.z = 0;
    a->opts.ad = 0;
    a->opts.cd = 0;
    a->opts.rcode = 0;

    a->questions = jdns_list_new();
    a->answerRecords = jdns_list_new();
    a->authorityRecords = jdns_list_new();
    a->additionalRecords = jdns_list_new();

    a->questions->valueList = 1;
    a->answerRecords->valueList = 1;
    a->authorityRecords->valueList = 1;
    a->additionalRecords->valueList = 1;

    a->fully_parsed = 0;

    a->raw_size = 0;
    a->raw_data = 0;
    a->push_labels = NULL;
    return a;
}

jdns_packet_t *jdns_packet_copy(const jdns_packet_t *a)
{
    jdns_packet_t *c = jdns_packet_new();
    c->id = a->id;
    c->opts.qr = a->opts.qr;
    c->opts.opcode = a->opts.opcode;
    c->opts.aa = a->opts.aa;
    c->opts.tc = a->opts.tc;
    c->opts.rd = a->opts.rd;
    c->opts.ra = a->opts.ra;
    c->opts.z = a->opts.z;
    c->opts.ad = a->opts.ad;
    c->opts.cd = a->opts.cd;
    c->opts.rcode = a->opts.rcode;

    jdns_list_delete(c->questions);
    jdns_list_delete(c->answerRecords);
    jdns_list_delete(c->authorityRecords);
    jdns_list_delete(c->additionalRecords);
    c->questions = jdns_list_copy(a->questions);
    c->answerRecords = jdns_list_copy(a->answerRecords);
    c->authorityRecords = jdns_list_copy(a->authorityRecords);
    c->additionalRecords = jdns_list_copy(a->additionalRecords);

    c->fully_parsed = a->fully_parsed;

    c->raw_size = a->raw_size;
    c->raw_data = jdns_copy_array(a->raw_data, a->raw_size);

    return c;
}

void jdns_packet_delete(jdns_packet_t *a)
{
    if(!a)
        return;
    jdns_list_delete(a->questions);
    jdns_list_delete(a->answerRecords);
    jdns_list_delete(a->authorityRecords);
    jdns_list_delete(a->additionalRecords);
    if(a->raw_data)
        jdns_free(a->raw_data);
    jdns_object_free(a);
}

int jdns_packet_import(jdns_packet_t **a, const unsigned char *data, int size)
{
    jdns_packet_t *tmp = 0;
    const unsigned char *buf;

    // need at least some data
    if(!data || size == 0)
        return 0;

    // header (id + options + item counts) is 12 bytes
    if(size < 12)
        goto error;

    tmp = jdns_packet_new();
    buf = data;

    // id
    tmp->id = net2short(&buf);

    // options
    if(buf[0] & 0x80)                        // qr is bit 7
        tmp->opts.qr = 1;
    tmp->opts.opcode = (buf[0] & 0x78) >> 3; // opcode is bits 6,5,4,3
    if(buf[0] & 0x04)                        // aa is bit 2
        tmp->opts.aa = 1;
    if(buf[0] & 0x02)                        // tc is bit 1
        tmp->opts.tc = 1;
    if(buf[0] & 0x01)                        // rd is bit 0
        tmp->opts.rd = 1;
    if(buf[1] & 0x80)                        // ra is bit 7 (second byte)
        tmp->opts.ra = 1;
    if(buf[1] & 0x40)                        // z is bits 6 (second byte)
        tmp->opts.z = 1;
    // See RFC 4035 DNSSEC for AD and CD flags meaning.
    // See RFC 6895 for AD and CD flags.
    if(buf[1] & 0x20)                        // ad is bits 5 (second byte)
        tmp->opts.ad = 1;
    if(buf[1] & 0x10)                        // cd is bits 4 (second byte)
        tmp->opts.cd = 1;
    tmp->opts.rcode = buf[1] & 0x0f;         // rcode is bits 3,2,1,0
    buf += 2;

    // item counts
    tmp->qdcount = net2short(&buf);
    tmp->ancount = net2short(&buf);
    tmp->nscount = net2short(&buf);
    tmp->arcount = net2short(&buf);

    // if these fail, we don't count them as errors, since the packet
    //   might have been truncated
    if(!process_qsection(tmp->questions, tmp->qdcount, data, size, &buf))
        goto skip;
    if(!process_rrsection(tmp->answerRecords, tmp->ancount, data, size, &buf))
        goto skip;
    if(!process_rrsection(tmp->authorityRecords, tmp->nscount, data, size, &buf))
        goto skip;
    if(!process_rrsection(tmp->additionalRecords, tmp->arcount, data, size, &buf))
        goto skip;

    tmp->fully_parsed = 1;

skip:
    // keep the raw data for reference during rdata parsing
    tmp->raw_size = size;
    tmp->raw_data = jdns_copy_array(data, size);

    *a = tmp;
    return 1;

error:
    jdns_packet_delete(tmp);
    return 0;
}

// Only deliver complete declared sections to the resolver. TC may be set
// on a well-formed packet, e.g. a multipacket mDNS known-answer list.
int jdns_packet_import_complete(jdns_packet_t **a, const unsigned char *data, int size)
{
    jdns_packet_t *packet;
    if(!jdns_packet_import(&packet, data, size))
        return 0;
    if(!packet->fully_parsed)
    {
        jdns_packet_delete(packet);
        return 0;
    }
    *a = packet;
    return 1;
}

int jdns_packet_export(jdns_packet_t *a, int maxsize)
{
    unsigned char *block = 0;
    unsigned char *buf, *last;
    unsigned char c;
    int size;
    jdns_list_t *lookup = 0; // to hold jdns_packet_label_t
    // mDNS replies have an empty question section. Legacy replies echo it.
    int legacy = a->opts.qr && a->questions->count;

    // clear out any existing raw data before we begin
    if(a->raw_data)
    {
        jdns_free(a->raw_data);
        a->raw_data = 0;
        a->raw_size = 0;
    }

    // preallocate
    size = maxsize;
    block = (unsigned char *)jdns_alloc(size);
    memset(block, 0, size);

    buf = block;
    last = block + size;

    if(size < 12)
        goto error;

    short2net(a->id, &buf);
    if(a->opts.qr)
        buf[0] |= 0x80;
    c = (unsigned char)a->opts.opcode;
    buf[0] |= c << 3;
    if(a->opts.aa)
        buf[0] |= 0x04;
    if(a->opts.tc)
        buf[0] |= 0x02;
    if(a->opts.rd)
        buf[0] |= 0x01;
    if(a->opts.ra)
        buf[1] |= 0x80;
    if (a->opts.z)
        buf[1] |= 0x40;
    if (a->opts.ad)
        buf[1] |= 0x20;
    if (a->opts.cd)
        buf[1] |= 0x10;
    c = (unsigned char)a->opts.rcode;
    buf[1] |= c;
    buf += 2;
    short2net((unsigned short int)a->questions->count, &buf);
    short2net((unsigned short int)a->answerRecords->count, &buf);
    short2net((unsigned short int)a->authorityRecords->count, &buf);
    short2net((unsigned short int)a->additionalRecords->count, &buf);

    // All offsets and remaining capacities below are bounded by maxsize
    // (an int), so their pointer differences fit in int.
    // append sections
    lookup = jdns_list_new();
    lookup->autoDelete = 1;

    if(!append_qsection(a->questions, (int)(buf - block), (int)(last - buf), &buf, lookup))
        goto error;
    if(!append_rrsection(a->answerRecords, (int)(buf - block), (int)(last - buf), &buf, lookup, legacy))
        goto error;
    if(!append_rrsection(a->authorityRecords, (int)(buf - block), (int)(last - buf), &buf, lookup, legacy))
        goto error;
    if(!append_rrsection(a->additionalRecords, (int)(buf - block), (int)(last - buf), &buf, lookup, legacy))
        goto error;

    // done with all sections
    jdns_list_delete(lookup);

    // condense
    size = (int)(buf - block);
    block = (unsigned char *)jdns_realloc(block, size);

    // finalize
    a->qdcount = a->questions->count;
    a->ancount = a->answerRecords->count;
    a->nscount = a->authorityRecords->count;
    a->arcount = a->additionalRecords->count;
    a->raw_data = block;
    a->raw_size = size;

    return 1;

error:
    jdns_list_delete(lookup);
    if(block)
        jdns_free(block);
    return 0;
}
