#ifndef PARENDB_STORAGE_RECORD_H
#define PARENDB_STORAGE_RECORD_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum {
    RV_NULL = 0,
    RV_INT = 1,
    RV_REAL = 2,
    RV_TEXT = 3
} RecType;

typedef struct {
    RecType type;
    int64_t i;
    double r;
    const char *s;
    size_t len;
} RecValue;

size_t record_encoded_size(const RecValue *vals, size_t n);
bool record_encode(const RecValue *vals, size_t n, uint8_t *out, size_t cap, size_t *written);
bool record_decode(const uint8_t *data, size_t len, RecValue *vals, size_t max_vals, size_t *n_out);

#endif
