/* SENDER — Dual overlapping XOR FEC (K=2) with NACK retransmit.
 *
 * Strategy:
 *   - Primary (regular) FEC: parity over pairs (0,1), (2,3), (4,5), ...
 *   - Secondary (shifted) FEC: parity over pairs (1,2), (3,4), (5,6), ...
 *   - Each frame is covered by TWO independent parity groups, so even if
 *     one parity+partner is lost, the other can still recover the frame.
 *   - Shifted parities are capped to stay within the 2× bandwidth budget.
 *   - NACK-based retransmit from circular history as a backup.
 *
 * Wire format (sender -> relay -> receiver):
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
#define HIST_SZ     4096

#define T_DATA      0x00
#define T_PARITY    0x01
#define T_NACK      0x02

/* ---- retransmit history (static = zero-init) ---- */
static uint8_t  h_pay[HIST_SZ][PAYLOAD];
static uint32_t h_seq[HIST_SZ];
static int      h_ok[HIST_SZ];

int main(void)
{
    /* === sockets === */

    int in_fd = socket(AF_INET, SOCK_DGRAM, 0);
    struct sockaddr_in a_in;
    memset(&a_in, 0, sizeof a_in);
    a_in.sin_family      = AF_INET;
    a_in.sin_port        = htons(47010);
    a_in.sin_addr.s_addr = inet_addr("127.0.0.1");
    if (bind(in_fd, (struct sockaddr *)&a_in, sizeof a_in) < 0) {
        perror("bind 47010"); return 1;
    }

    int fb_fd = socket(AF_INET, SOCK_DGRAM, 0);
    struct sockaddr_in a_fb;
    memset(&a_fb, 0, sizeof a_fb);
    a_fb.sin_family      = AF_INET;
    a_fb.sin_port        = htons(47004);
    a_fb.sin_addr.s_addr = inet_addr("127.0.0.1");
    if (bind(fb_fd, (struct sockaddr *)&a_fb, sizeof a_fb) < 0) {
        perror("bind 47004"); return 1;
    }

    int out_fd = socket(AF_INET, SOCK_DGRAM, 0);
    struct sockaddr_in relay;
    memset(&relay, 0, sizeof relay);
    relay.sin_family      = AF_INET;
    relay.sin_port        = htons(47001);
    relay.sin_addr.s_addr = inet_addr("127.0.0.1");

    /* === compute shifted parity budget === */
    const char *dur_str = getenv("DURATION_S");
    double duration_s = dur_str ? atof(dur_str) : 30.0;
    int n_frames = (int)(duration_s * 1000.0 / 20.0);
    /* Budget: 2× raw = 2 * n * 160 bytes total.
     * Regular: n*165 (data) + n/2*166 (parity).
     * Remaining ≈ 0.4*n packets → cap shifted at 40% of n/2 groups. */
    int max_shifted = (int)(n_frames * 0.3);  /* conservative: ~30% */

    /* === regular FEC state === */
    uint8_t par_reg[PAYLOAD];
    memset(par_reg, 0, sizeof par_reg);
    int      gc_reg   = 0;
    uint32_t gbase_reg = 0;

    /* === shifted FEC state === */
    uint8_t par_shift[PAYLOAD];
    memset(par_shift, 0, sizeof par_shift);
    int      gc_shift     = 0;
    uint32_t gbase_shift  = 0;
    int      shifted_sent = 0;
    int      frame_num    = 0;     /* sequential frame counter */

    uint8_t buf[2048];

    for (;;) {
        fd_set rd;
        FD_ZERO(&rd);
        FD_SET(in_fd, &rd);
        FD_SET(fb_fd, &rd);
        int mx = in_fd > fb_fd ? in_fd : fb_fd;
        struct timeval tv = {0, 5000};

        int nr = select(mx + 1, &rd, NULL, NULL, &tv);
        if (nr <= 0) continue;

        /* ---- harness frame ---- */
        if (FD_ISSET(in_fd, &rd)) {
            ssize_t n = recvfrom(in_fd, buf, sizeof buf, 0, NULL, NULL);
            if (n < (ssize_t)(4 + PAYLOAD)) continue;

            uint32_t sn;
            memcpy(&sn, buf, 4);
            uint32_t seq = ntohl(sn);
            uint8_t *pay = buf + 4;

            /* store in history */
            int idx = (int)(seq % HIST_SZ);
            memcpy(h_pay[idx], pay, PAYLOAD);
            h_seq[idx] = seq;
            h_ok[idx]  = 1;

            /* send DATA packet */
            uint8_t dp[1 + 4 + PAYLOAD];
            dp[0] = T_DATA;
            memcpy(dp + 1, &sn, 4);
            memcpy(dp + 5, pay, PAYLOAD);
            sendto(out_fd, dp, sizeof dp, 0,
                   (struct sockaddr *)&relay, sizeof relay);

            /* --- regular FEC (groups: 0-1, 2-3, 4-5, ...) --- */
            if (gc_reg == 0) {
                gbase_reg = seq;
                memcpy(par_reg, pay, PAYLOAD);
                gc_reg = 1;
            } else {
                for (int j = 0; j < PAYLOAD; j++)
                    par_reg[j] ^= pay[j];
                /* emit regular parity */
                uint8_t pp[1 + 4 + 1 + PAYLOAD];
                pp[0] = T_PARITY;
                uint32_t gbn = htonl(gbase_reg);
                memcpy(pp + 1, &gbn, 4);
                pp[5] = (uint8_t)FEC_K;
                memcpy(pp + 6, par_reg, PAYLOAD);
                sendto(out_fd, pp, sizeof pp, 0,
                       (struct sockaddr *)&relay, sizeof relay);
                gc_reg = 0;
                memset(par_reg, 0, sizeof par_reg);
            }

            /* --- shifted FEC (groups: 1-2, 3-4, 5-6, ...) --- */
            if (frame_num >= 1 && shifted_sent < max_shifted) {
                if (gc_shift == 0) {
                    gbase_shift = seq;
                    memcpy(par_shift, pay, PAYLOAD);
                    gc_shift = 1;
                } else {
                    for (int j = 0; j < PAYLOAD; j++)
                        par_shift[j] ^= pay[j];
                    /* emit shifted parity */
                    uint8_t pp[1 + 4 + 1 + PAYLOAD];
                    pp[0] = T_PARITY;
                    uint32_t gbn = htonl(gbase_shift);
                    memcpy(pp + 1, &gbn, 4);
                    pp[5] = (uint8_t)FEC_K;
                    memcpy(pp + 6, par_shift, PAYLOAD);
                    sendto(out_fd, pp, sizeof pp, 0,
                           (struct sockaddr *)&relay, sizeof relay);
                    gc_shift = 0;
                    memset(par_shift, 0, sizeof par_shift);
                    shifted_sent++;
                }
            }

            frame_num++;
        }

        /* ---- NACK from receiver ---- */
        if (FD_ISSET(fb_fd, &rd)) {
            ssize_t n = recvfrom(fb_fd, buf, sizeof buf, 0, NULL, NULL);
            if (n >= 5 && buf[0] == T_NACK) {
                uint32_t mn;
                memcpy(&mn, buf + 1, 4);
                uint32_t ms = ntohl(mn);
                int idx = (int)(ms % HIST_SZ);
                if (h_ok[idx] && h_seq[idx] == ms) {
                    uint8_t rp[1 + 4 + PAYLOAD];
                    rp[0] = T_DATA;
                    memcpy(rp + 1, &mn, 4);
                    memcpy(rp + 5, h_pay[idx], PAYLOAD);
                    sendto(out_fd, rp, sizeof rp, 0,
                           (struct sockaddr *)&relay, sizeof relay);
                }
            }
        }
    }
    return 0;
}
