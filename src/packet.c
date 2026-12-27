#include "packet.h"

#include <string.h>
#include <strings.h>

static uint16_t read_u16(const uint8_t *p)
{
    return (uint16_t)((p[0] << 8) | p[1]);
}

static void write_u16(uint8_t *p, uint16_t value)
{
    p[0] = (uint8_t)(value >> 8);
    p[1] = (uint8_t)(value & 0xff);
}

unsigned tftp_packet_opcode(const uint8_t *packet, size_t length)
{
    return length < TFTP_HEADER_SIZE ? 0 : read_u16(packet);
}

uint16_t tftp_packet_number(const uint8_t *packet)
{
    return read_u16(packet + 2);
}

const char *tftp_parse_request(const uint8_t *packet, size_t length, struct tftp_request *request)
{
    unsigned opcode = tftp_packet_opcode(packet, length);
    if (opcode != TFTP_RRQ && opcode != TFTP_WRQ)
        return "Illegal TFTP operation";
    if (length > TFTP_REQUEST_MAX)
        return "Request is too long";

    /* Both strings must end inside the packet. */
    const char *filename = (const char *)packet + 2;
    const char *end = (const char *)packet + length;

    const char *filename_end = memchr(filename, '\0', (size_t)(end - filename));
    if (filename_end == NULL || filename_end == filename)
        return "Missing file name";

    const char *mode = filename_end + 1;
    if (memchr(mode, '\0', (size_t)(end - mode)) == NULL)
        return "Missing transfer mode";

    /*
     * RFC 2347 options may follow the mode. We ignore them, so the client falls
     * back to standard 512-byte blocks.
     */
    if (strcasecmp(mode, "octet") == 0)
        request->mode = TFTP_MODE_OCTET;
    else if (strcasecmp(mode, "netascii") == 0)
        request->mode = TFTP_MODE_NETASCII;
    else
        return "Unsupported transfer mode"; /* Includes the obsolete "mail" mode */

    request->opcode = (enum tftp_opcode)opcode;
    request->filename = filename;
    return NULL;
}

void tftp_write_header(uint8_t *packet, enum tftp_opcode opcode, uint16_t number)
{
    write_u16(packet, (uint16_t)opcode);
    write_u16(packet + 2, number);
}

size_t tftp_build_error(uint8_t packet[TFTP_PACKET_MAX], enum tftp_error_code code,
                        const char *message)
{
    size_t length = strnlen(message, TFTP_BLOCK_SIZE - 1);

    tftp_write_header(packet, TFTP_ERROR, (uint16_t)code);
    memcpy(packet + TFTP_HEADER_SIZE, message, length);
    packet[TFTP_HEADER_SIZE + length] = '\0';
    return TFTP_HEADER_SIZE + length + 1;
}
