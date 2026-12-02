#include "storage/record.h"

#include <string.h>

#include "storage/bytes.h"

size_t record_encoded_size(const RecValue *vals, size_t n) {
    size_t size = 2;
    for (size_t i = 0; i < n; i++) {
        size += 1;
        switch (vals[i].type) {
        case RV_INT:
        case RV_REAL:
            size += 8;
            break;
        case RV_TEXT:
            size += 4 + vals[i].len;
            break;
        case RV_NULL:
            break;
        }
    }
    return size;
}

bool record_encode(const RecValue *vals, size_t n, uint8_t *out, size_t cap, size_t *written) {
    if (n > 65535 || record_encoded_size(vals, n) > cap) {
        return false;
    }
    put_u16(out, (uint16_t)n);
    size_t pos = 2;
    for (size_t i = 0; i < n; i++) {
        const RecValue *v = &vals[i];
        out[pos++] = (uint8_t)v->type;
        switch (v->type) {
        case RV_INT:
            put_i64(out + pos, v->i);
            pos += 8;
            break;
        case RV_REAL:
            put_f64(out + pos, v->r);
            pos += 8;
            break;
        case RV_TEXT:
            put_u32(out + pos, (uint32_t)v->len);
            pos += 4;
            if (v->len) {
                memcpy(out + pos, v->s, v->len);
            }
            pos += v->len;
            break;
        case RV_NULL:
            break;
        }
    }
    *written = pos;
    return true;
}

bool record_decode(const uint8_t *data, size_t len, RecValue *vals, size_t max_vals, size_t *n_out) {
    if (len < 2) {
        return false;
    }
    size_t n = get_u16(data);
    if (n > max_vals) {
        return false;
    }
    size_t pos = 2;
    for (size_t i = 0; i < n; i++) {
        if (pos >= len) {
            return false;
        }
        uint8_t tag = data[pos++];
        RecValue *v = &vals[i];
        memset(v, 0, sizeof *v);
        switch (tag) {
        case RV_NULL:
            v->type = RV_NULL;
            break;
        case RV_INT:
            if (len - pos < 8) {
                return false;
            }
            v->type = RV_INT;
            v->i = get_i64(data + pos);
            pos += 8;
            break;
        case RV_REAL:
            if (len - pos < 8) {
                return false;
            }
            v->type = RV_REAL;
            v->r = get_f64(data + pos);
            pos += 8;
            break;
        case RV_TEXT: {
            if (len - pos < 4) {
                return false;
            }
            size_t tl = get_u32(data + pos);
            pos += 4;
            if (len - pos < tl) {
                return false;
            }
            v->type = RV_TEXT;
            v->s = (const char *)(data + pos);
            v->len = tl;
            pos += tl;
            break;
        }
        default:
            return false;
        }
    }
    if (pos != len) {
        return false;
    }
    *n_out = n;
    return true;
}
