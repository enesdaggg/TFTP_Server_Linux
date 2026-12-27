#include "netascii.h"

size_t netascii_read(struct netascii *state, FILE *file, uint8_t *buffer, size_t capacity)
{
    size_t length = 0;

    while (length < capacity) {
        if (state->has_pending) {
            buffer[length++] = state->pending;
            state->has_pending = false;
            continue;
        }

        int c = getc(file);
        if (c == EOF)
            break;

        if (c == '\n' || c == '\r') {
            buffer[length++] = '\r';
            state->pending = c == '\n' ? '\n' : '\0';
            state->has_pending = true;
        } else {
            buffer[length++] = (uint8_t)c;
        }
    }
    return length;
}

void netascii_write(struct netascii *state, FILE *file, const uint8_t *data, size_t length)
{
    for (size_t i = 0; i < length; i++) {
        uint8_t c = data[i];

        if (state->after_cr) {
            state->after_cr = false;
            if (c == '\n') {
                putc('\n', file);
                continue;
            }
            putc('\r', file);
            if (c == '\0')
                continue;
        }

        if (c == '\r')
            state->after_cr = true;
        else
            putc(c, file);
    }
}

void netascii_finish(struct netascii *state, FILE *file)
{
    if (state->after_cr)
        putc('\r', file);
    state->after_cr = false;
}
