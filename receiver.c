/* RECEIVER — Dual overlapping XOR FEC (K=2) recovery + NACK feedback.
 *
 * Strategy:
 *   - Receives DATA and PARITY packets from the relay.
 *   - DATA packets are immediately forwarded to the harness player.
 *   - Each data frame belongs to up to TWO FEC groups:
 *       Regular: (0,1), (2,3), (4,5), ...
 *       Shifted: (1,2), (3,4), (5,6), ...
 *   - On each data/parity arrival, attempts FEC recovery on all
 *     affected groups.
 *   - Sends NACKs for detected gaps as a backup mechanism.
 *
 * Wire format (same as sender):
 *   DATA:   [0x00][4B seq BE][160B payload]              = 165 bytes
 *   PARITY: [0x01][4B group_base BE][1B K][160B XOR]     = 166 bytes
 *   NACK:   [0x02][4B missing_seq BE]                    = 5   bytes
 */
#include <arpa/inet.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>

/* ---- constants ---- */
#define PAYLOAD     160
#define FEC_K       2
#define MAX_FRAMES  8192
#define MAX_GROUPS  MAX_FRAMES       /* groups indexed by base seq */
#define NACK_GAP    2                /* frames behind highest before NACKing */
#define NACK_WINDOW 30               /* how far back to scan for gaps */

#define T_DATA      0x00
#define T_PARITY    0x01
#define T_NACK      0x02

/* ---- FEC group (one per base seq) ---- */
struct grp {
    int     has[FEC_K];
    uint8_t pay[FEC_K][PAYLOAD];
    int     has_par;
    uint8_t par[PAYLOAD];
};

/* ---- globals (static = zero-init) ---- */
static int        delivered[MAX_FRAMES];
static int        nack_sent[MAX_FRAMES];
static struct grp groups[MAX_GROUPS];
static uint32_t   hi = 0;                   /* highest seq seen + 1 */

static int out_fd;
static struct sockaddr_in player_addr;
static int nack_fd;
static struct sockaddr_in nack_dest;

/* ---- deliver a frame to the harness player ---- */
static void deliver(uint32_t seq, const uint8_t *payload)
{
    if (seq >= MAX_FRAMES || delivered[seq]) return;
    delivered[seq] = 1;

    uint8_t pkt[4 + PAYLOAD];
    uint32_t sn = htonl(seq);
    memcpy(pkt, &sn, 4);
    memcpy(pkt + 4, payload, PAYLOAD);
    sendto(out_fd, pkt, sizeof pkt, 0,
           (struct sockaddr *)&player_addr, sizeof player_addr);
}

/* ---- try FEC recovery for a group identified by base ---- */
static void try_recover(uint32_t base)
{
    if (base >= MAX_GROUPS) return;
    struct grp *g = &groups[base];
    if (!g->has_par) return;

    int miss = -1, mc = 0;
    for (int p = 0; p < FEC_K; p++) {
        uint32_t s = base + (uint32_t)p;
        if (s >= MAX_FRAMES) break;
        if (!g->has[p]) { mc++; miss = p; }
    }
    if (mc != 1) return;

    uint32_t ms = base + (uint32_t)miss;
    if (delivered[ms]) return;

    /* XOR parity with all received payloads to get the missing one */
    uint8_t rec[PAYLOAD];
    memcpy(rec, g->par, PAYLOAD);
    for (int p = 0; p < FEC_K; p++) {
        if (p == miss) continue;
        uint32_t s = base + (uint32_t)p;
        if (s >= MAX_FRAMES) continue;
        for (int j = 0; j < PAYLOAD; j++)
            rec[j] ^= g->pay[p][j];
    }

    deliver(ms, rec);
    g->has[miss] = 1;
    memcpy(g->pay[miss], rec, PAYLOAD);
}

/* ---- send a NACK for a missing frame ---- */
static void do_nack(uint32_t seq)
{
    if (seq >= MAX_FRAMES || nack_sent[seq]) return;
    nack_sent[seq] = 1;

    uint8_t pkt[5];
    pkt[0] = T_NACK;
    uint32_t sn = htonl(seq);
    memcpy(pkt + 1, &sn, 4);
    sendto(nack_fd, pkt, sizeof pkt, 0,
           (struct sockaddr *)&nack_dest, sizeof nack_dest);
}

/* ---- update a group with a received data frame ---- */
static void update_group(uint32_t base, int pos, const uint8_t *payload)
{
    if (base >= MAX_GROUPS || pos < 0 || pos >= FEC_K) return;
    groups[base].has[pos] = 1;
    memcpy(groups[base].pay[pos], payload, PAYLOAD);
    try_recover(base);
}

int main(void)
{
    /* === sockets === */

    int in_fd = socket(AF_INET, SOCK_DGRAM, 0);
    struct sockaddr_in a_in;
    memset(&a_in, 0, sizeof a_in);
    a_in.sin_family      = AF_INET;
    a_in.sin_port        = htons(47002);
    a_in.sin_addr.s_addr = inet_addr("127.0.0.1");
    if (bind(in_fd, (struct sockaddr *)&a_in, sizeof a_in) < 0) {
        perror("bind 47002"); return 1;
    }

    out_fd = socket(AF_INET, SOCK_DGRAM, 0);
    memset(&player_addr, 0, sizeof player_addr);
    player_addr.sin_family      = AF_INET;
    player_addr.sin_port        = htons(47020);
    player_addr.sin_addr.s_addr = inet_addr("127.0.0.1");

    nack_fd = socket(AF_INET, SOCK_DGRAM, 0);
    memset(&nack_dest, 0, sizeof nack_dest);
    nack_dest.sin_family      = AF_INET;
    nack_dest.sin_port        = htons(47003);
    nack_dest.sin_addr.s_addr = inet_addr("127.0.0.1");

    uint8_t buf[2048];

    for (;;) {
        fd_set rd;
        FD_ZERO(&rd);
        FD_SET(in_fd, &rd);
        struct timeval tv = {0, 5000};

        int nr = select(in_fd + 1, &rd, NULL, NULL, &tv);
        if (nr <= 0) continue;

        ssize_t n = recvfrom(in_fd, buf, sizeof buf, 0, NULL, NULL);
        if (n <= 0) continue;

        /* ---- DATA packet ---- */
        if (buf[0] == T_DATA && n >= (ssize_t)(1 + 4 + PAYLOAD)) {
            uint32_t sn;
            memcpy(&sn, buf + 1, 4);
            uint32_t seq = ntohl(sn);
            if (seq >= MAX_FRAMES) continue;

            /* deliver to player (duplicate-safe) */
            deliver(seq, buf + 5);

            /* update REGULAR group: base = even floor of seq */
            {
                uint32_t reg_base = (seq / FEC_K) * FEC_K;
                int      reg_pos  = (int)(seq - reg_base);
                update_group(reg_base, reg_pos, buf + 5);
            }

            /* update SHIFTED group: base = odd, covers (seq-1, seq) or
             *   (seq, seq+1) depending on position */
            if (seq >= 1) {
                uint32_t shift_base = ((seq - 1) / FEC_K) * FEC_K + 1;
                int      shift_pos  = (int)(seq - shift_base);
                if (shift_pos >= 0 && shift_pos < FEC_K)
                    update_group(shift_base, shift_pos, buf + 5);
            }

            /* advance high-water mark and NACK gaps */
            if (seq + 1 > hi) hi = seq + 1;
            uint32_t lo = hi > NACK_WINDOW ? hi - NACK_WINDOW : 0;
            for (uint32_t s = lo; s < hi; s++) {
                if (!delivered[s] && !nack_sent[s] && hi - s > NACK_GAP)
                    do_nack(s);
            }
        }
        /* ---- PARITY packet ---- */
        else if (buf[0] == T_PARITY && n >= (ssize_t)(1 + 4 + 1 + PAYLOAD)) {
            uint32_t gbn;
            memcpy(&gbn, buf + 1, 4);
            uint32_t gbase = ntohl(gbn);
            uint8_t  k     = buf[5];
            if (k != FEC_K) continue;
            if (gbase >= MAX_GROUPS) continue;

            groups[gbase].has_par = 1;
            memcpy(groups[gbase].par, buf + 6, PAYLOAD);
            try_recover(gbase);
        }
    }
    return 0;
}
