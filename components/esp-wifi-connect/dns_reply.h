#pragma once
// The captive portal's DNS answer, kept apart from the socket code so it can be tested on a PC
// (lumi-esp32/host/wifi/dns-test.sh).
//
// The old answer was the query with an A record stuck on its end. Two things broke that:
//  - a query with EDNS (an OPT record in the additional section) got the A record after the OPT record,
//    which resolvers reject as malformed ("OPT record somewhere other than the additional section");
//  - AAAA and HTTPS (type 65) queries got an A record as their answer, a type they did not ask for.
// Now: header + the one question, then one A record only for A/ANY questions, an empty NOERROR otherwise.
#include <stdint.h>
#include <string.h>

// buf holds the query of length len and has room for cap bytes; ip is the address in network order.
// Returns the length of the answer written into buf, or 0 for packets not worth answering.
static inline int DnsCaptiveReply(uint8_t* buf, int len, int cap, const uint8_t ip[4]) {
    if (len < 12 || (buf[2] & 0x80)) return 0;                    // too short, or already a response
    if (buf[4] != 0 || buf[5] != 1) return 0;                     // exactly one question
    int p = 12;
    while (p < len && buf[p] != 0) {
        if ((buf[p] & 0xc0) != 0) return 0;                       // no compression in a question
        p += 1 + buf[p];
    }
    if (p + 5 > len) return 0;                                    // root label + type + class
    p += 1;
    const int qtype = (buf[p] << 8) | buf[p + 1];
    p += 4;                                                       // end of the question
    const bool a = qtype == 1 || qtype == 255;                    // A or ANY
    if (a && p + 16 > cap) return 0;
    buf[2] = (buf[2] & 0x01) | 0x84;                              // response, authoritative, keep RD
    buf[3] = 0x80;                                                // recursion available, NOERROR
    buf[6] = 0; buf[7] = a ? 1 : 0;                               // answers
    buf[8] = buf[9] = buf[10] = buf[11] = 0;                      // no authority, no additional
    if (a) {
        static const uint8_t rr[12] = {0xc0, 0x0c, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00, 0x00, 0x1c, 0x00, 0x04};
        memcpy(buf + p, rr, 12);                                  // name -> question, A, IN, TTL 28, 4 bytes
        memcpy(buf + p + 12, ip, 4);
        p += 16;
    }
    return p;
}
