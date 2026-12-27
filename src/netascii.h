/*
 * netascii conversion (RFC 764). Line ends are sent as CR LF, a lone CR as CR NUL.
 * A pair can be split between two blocks, so the state is kept across calls.
 */
#ifndef TFTP_NETASCII_H
#define TFTP_NETASCII_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

struct netascii {
    bool has_pending; /* Reading: second byte of a pair did not fit in the block */
    uint8_t pending;
    bool after_cr; /* Writing: the last byte was a CR */
};

/* Reads from file and converts to netascii. Returns the number of bytes in buffer. */
size_t netascii_read(struct netascii *state, FILE *file, uint8_t *buffer, size_t capacity);

/* Converts netascii data to local format and writes it to file. */
void netascii_write(struct netascii *state, FILE *file, const uint8_t *data, size_t length);

/* Writes the pending CR if the data ended with one. */
void netascii_finish(struct netascii *state, FILE *file);

#endif
