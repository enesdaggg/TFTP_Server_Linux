/*
 * TFTP packet parsing and building (RFC 1350, section 5).
 *
 *   RRQ/WRQ : | opcode (2) | file name | 0 | mode | 0 |
 *   DATA    : | opcode (2) | block (2) | data (0-512) |
 *   ACK     : | opcode (2) | block (2) |
 *   ERROR   : | opcode (2) | code (2) | message | 0 |
 *
 * Two-byte fields are big-endian.
 */
#ifndef TFTP_PACKET_H
#define TFTP_PACKET_H

#include <stddef.h>
#include <stdint.h>

#define TFTP_HEADER_SIZE 4   /* Header of DATA, ACK and ERROR packets */
#define TFTP_BLOCK_SIZE  512 /* A shorter block ends the transfer */
#define TFTP_PACKET_MAX  (TFTP_HEADER_SIZE + TFTP_BLOCK_SIZE)
#define TFTP_REQUEST_MAX 512 /* RFC 2347, section 2 */

enum tftp_opcode {
    TFTP_RRQ = 1, /* Read request */
    TFTP_WRQ,     /* Write request */
    TFTP_DATA,
    TFTP_ACK,
    TFTP_ERROR,
};

enum tftp_error_code {
    TFTP_ERR_UNDEFINED = 0,
    TFTP_ERR_NOT_FOUND = 1,
    TFTP_ERR_ACCESS = 2,
    TFTP_ERR_DISK_FULL = 3,
    TFTP_ERR_ILLEGAL_OPERATION = 4,
    TFTP_ERR_FILE_EXISTS = 6,
};

enum tftp_mode {
    TFTP_MODE_NETASCII,
    TFTP_MODE_OCTET,
};

struct tftp_request {
    enum tftp_opcode opcode; /* TFTP_RRQ or TFTP_WRQ */
    enum tftp_mode mode;
    const char *filename; /* Points into the parsed packet */
};

/* Returns 0 if the packet is shorter than a header. */
unsigned tftp_packet_opcode(const uint8_t *packet, size_t length);

/* Block number of a DATA/ACK packet, or error code of an ERROR packet. */
uint16_t tftp_packet_number(const uint8_t *packet);

/* Parses an RRQ/WRQ packet. Returns NULL on success, or an error message for the client. */
const char *tftp_parse_request(const uint8_t *packet, size_t length, struct tftp_request *request);

/* number: block number or error code */
void tftp_write_header(uint8_t *packet, enum tftp_opcode opcode, uint16_t number);

/* Returns the packet length. Long messages are cut. */
size_t tftp_build_error(uint8_t packet[TFTP_PACKET_MAX], enum tftp_error_code code,
                        const char *message);

#endif
