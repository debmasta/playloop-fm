/* SPDX-License-Identifier: GPL-3.0-only OR MPL-2.0 */
/* RFCOMM, the responder's least (Core spec RFCOMM 1.2 on ETSI TS 07.10): a phone opens the multiplexer and one serial
 * channel (server channel 1, as our SDP record says) and talks through it: a page in Chrome on Android (the Web
 * Serial API over Bluetooth, Chrome 138) to NUAGE (bt_ser_rx, the platform's). Credit-based flow control when the
 * phone asks (it does: Android); the modem status answered and our own sent; other control commands answered as
 * asked, or "not supported". One channel at a time.
 *
 * In: brf_in(an L2CAP payload on the RFCOMM channel). Out: brf_out(frame, len), the L2CAP payload to send (bt_acl.c).
 * Host-tested in tests/bt_rfc_test.c. Written from the specifications, no vendor code. */

#define BRF_SABM 0x2Fu
#define BRF_UA 0x63u
#define BRF_DM 0x0Fu
#define BRF_DISC 0x43u
#define BRF_UIH 0xEFu
#define BRF_PF 0x10u
#define BRF_MAXDATA 600u                           /* our frame's most bytes (N1): L2CAP's 672 with room to spare */
#define BRF_CREDITS 7u                             /* what we give: the most a PN can say */

/* multiplexer control commands (TS 07.10 §5.4.6.3), their type byte without the C/R and EA bits */
#define BRF_PN 0x80u
#define BRF_MSC 0xE0u
#define BRF_RPN 0x90u
#define BRF_RLS 0x50u
#define BRF_TEST 0x20u
#define BRF_FCON 0xA0u
#define BRF_FCOFF 0x60u
#define BRF_NSC 0x10u

static void brf_out(const uint8_t *p, uint32_t n);   /* (bt_acl.c: on the RFCOMM L2CAP channel) */
static void bt_ser_rx(const uint8_t *p, uint32_t n);  /* (the platform: what the phone sent) */
static void bt_ser_open(int open);                     /* (the platform: the channel opened / closed) */

static struct {
    uint8_t mux;                                   /* the multiplexer is up (DLCI 0) */
    uint8_t dlci;                                  /* our serial channel's DLCI, 0 none */
    uint8_t open;                                  /* its SABM answered */
    uint8_t cfc;                                   /* credit-based flow control agreed */
    uint8_t tx_credits;                            /* frames we may still send */
    uint8_t rx_given;                              /* frames it may still send us (credits we gave, unused) */
    uint16_t mtu;                                  /* the frame size agreed (N1) */
} brf;

static void brf_log(const char *w, uint32_t a, uint32_t b, uint32_t c)   /* (a line: the Bluetooth page's log) */
{
    con_puts(w);
    con_puts(" ");
    con_hex(a, 2);
    con_puts(" ");
    con_hex(b, 2);
    con_puts(" ");
    con_hex(c, 3);
    con_puts("\r\n");
}

static void brf_reset(void)
{
    if (brf.open)
        bt_ser_open(0);
    brf.mux = brf.dlci = brf.open = brf.cfc = brf.tx_credits = brf.rx_given = 0;
    brf.mtu = 127;
}

static uint8_t brf_fcs(const uint8_t *p, uint32_t n)   /* TS 07.10 §5.2.1.6: CRC-8, polynomial x^8+x^2+x+1, reversed */
{
    uint32_t c = 0xFFu, i;
    while (n--) {
        c ^= *p++;
        for (i = 0; i < 8u; i++)
            c = c & 1u ? (c >> 1) ^ 0xE0u : c >> 1;
    }
    return (uint8_t)(0xFFu - c);
}

/* a frame from us: the phone opened the multiplexer, so our commands carry C/R 0 and our answers C/R 1 */
static void brf_frame(uint32_t dlci, int answer, uint32_t ctl, const uint8_t *info, uint32_t n, int credits)
{
    uint8_t f[6 + BRF_MAXDATA];
    uint32_t k = 0, i, hl;
    if (n > BRF_MAXDATA)
        n = BRF_MAXDATA;
    f[k++] = (uint8_t)(dlci << 2 | (answer ? 2u : 0u) | 1u);
    f[k++] = (uint8_t)(ctl | (credits >= 0 && ctl == BRF_UIH ? BRF_PF : 0u));
    if (n < 128u)
        f[k++] = (uint8_t)(n << 1 | 1u);
    else
        f[k++] = (uint8_t)(n << 1), f[k++] = (uint8_t)(n >> 7);
    hl = k;
    if (credits >= 0 && ctl == BRF_UIH)
        f[k++] = (uint8_t)credits;
    for (i = 0; i < n; i++)
        f[k++] = info[i];
    f[k++] = brf_fcs(f, ctl == BRF_UIH ? 2u : hl);
    if (dlci || ctl != BRF_UIH || n < 2u || info[0] != (BRF_MSC | 3u))
        brf_log("RFC out", f[0], f[1], n);
    else
        brf_log("RFC out MSC", f[0], f[1], n);
    brf_out(f, k);
}

static void brf_mcc(uint32_t type, int cmd, const uint8_t *v, uint32_t n)   /* a control command (or its answer) on DLCI 0 */
{
    uint8_t m[16];
    uint32_t i;
    m[0] = (uint8_t)(type | (cmd ? 2u : 0u) | 1u);
    m[1] = (uint8_t)(n << 1 | 1u);
    for (i = 0; i < n && i < 14u; i++)
        m[2 + i] = v[i];
    brf_frame(0, 0, BRF_UIH, m, 2u + n, -1);
}

static void brf_msc_ours(void)                     /* our modem status: ready (RTC, RTR, DV) */
{
    uint8_t v[2];
    v[0] = (uint8_t)(brf.dlci << 2 | 3u);
    v[1] = 0x8Du;
    brf_mcc(BRF_MSC, 1, v, 2);
}

static void brf_credit_back(void)                  /* its credits topped up, when they run low */
{
    if (!brf.cfc || brf.rx_given > 2u)
        return;
    brf_frame(brf.dlci, 0, BRF_UIH, 0, 0, (int)(BRF_CREDITS - brf.rx_given));
    brf.rx_given = BRF_CREDITS;
}

static void brf_control(const uint8_t *p, uint32_t n)   /* a UIH on DLCI 0: control commands */
{
    while (n >= 2u) {
        uint32_t type = p[0] & 0xFCu, cmd = p[0] & 2u, len = p[1] >> 1, at = 2;
        const uint8_t *v;
        if (!(p[1] & 1u)) {                        /* (a two-byte length: none of ours is that long) */
            if (n < 3u)
                return;
            len |= (uint32_t)p[2] << 7, at = 3;
        }
        if (at + len > n)
            return;
        v = p + at;
        if (type == BRF_PN && len >= 8u && cmd) {   /* its parameters for a channel: our answer */
            uint8_t r[8];
            uint32_t i, mtu = v[4] | (uint32_t)v[5] << 8;
            for (i = 0; i < 8u; i++)
                r[i] = v[i];
            brf.dlci = v[0] & 0x3Fu;
            brf.cfc = (v[1] & 0xF0u) == 0xF0u;
            r[1] = brf.cfc ? 0xE0u : 0u;
            if (mtu > BRF_MAXDATA || !mtu)
                mtu = BRF_MAXDATA;
            brf.mtu = (uint16_t)mtu;
            r[4] = (uint8_t)mtu, r[5] = (uint8_t)(mtu >> 8);
            r[7] = brf.cfc ? (uint8_t)BRF_CREDITS : 0u;
            if (brf.cfc) {
                brf.tx_credits = v[7] & 7u;
                brf.rx_given = BRF_CREDITS;
            }
            brf_mcc(BRF_PN, 0, r, 8);
        } else if (type == BRF_MSC && cmd) {       /* its modem status: echoed as the answer */
            brf_mcc(BRF_MSC, 0, v, len);
        } else if ((type == BRF_RPN || type == BRF_RLS || type == BRF_TEST) && cmd) {
            brf_mcc(type, 0, v, len);              /* (the port's settings, its line status, a test: as asked) */
        } else if ((type == BRF_FCON || type == BRF_FCOFF) && cmd) {
            brf_mcc(type, 0, v, 0);
        } else if (cmd) {
            uint8_t t = p[0];
            brf_mcc(BRF_NSC, 0, &t, 1);
        }
        p += at + len, n -= at + len;
    }
}

static void brf_in(const uint8_t *p, uint32_t n)   /* an RFCOMM frame from the phone */
{
    uint32_t dlci, ctl, len, at, pf;
    if (n < 4u)
        return;
    dlci = p[0] >> 2, ctl = p[1] & ~BRF_PF, pf = p[1] & BRF_PF;
    len = p[2] >> 1, at = 3;
    if (!(p[2] & 1u)) {
        len |= (uint32_t)p[3] << 7, at = 4;
    }
    brf_log(dlci == 0 && ctl == BRF_UIH && at < n ? "RFC in ctl" : "RFC in", p[0], p[1], dlci == 0 && ctl == BRF_UIH && at < n ? p[at] : len);
    if (ctl == BRF_SABM) {
        if (dlci == 0) {
            brf_reset();
            brf.mux = 1;
            brf_frame(0, 1, BRF_UA | BRF_PF, 0, 0, -1);
        } else if (brf.mux && (!brf.dlci || brf.dlci == dlci)) {
            brf.dlci = (uint8_t)dlci;
            brf.open = 1;
            brf_frame(dlci, 1, BRF_UA | BRF_PF, 0, 0, -1);
            brf_msc_ours();
            bt_ser_open(1);
        } else
            brf_frame(dlci, 1, BRF_DM | BRF_PF, 0, 0, -1);
        return;
    }
    if (ctl == BRF_DISC) {
        brf_frame(dlci, 1, BRF_UA | BRF_PF, 0, 0, -1);
        if (dlci == 0)
            brf_reset();
        else if (dlci == brf.dlci) {
            if (brf.open)
                bt_ser_open(0);
            brf.open = 0, brf.dlci = 0;
        }
        return;
    }
    if (ctl != BRF_UIH)
        return;                                    /* (UA, DM: answers to commands we never send) */
    if (dlci == 0) {
        brf_control(p + at, at + len <= n ? len : 0);
        return;
    }
    if (dlci != brf.dlci || !brf.open)
        return;
    if (pf && brf.cfc) {                           /* credits for us first */
        if (at >= n)
            return;
        brf.tx_credits = (uint8_t)(brf.tx_credits + p[at] > 255u ? 255u : brf.tx_credits + p[at]);
        at++;
    }
    if (len && at + len + 1u <= n) {
        if (brf.cfc && brf.rx_given)
            brf.rx_given--;
        brf_log("RFC data", brf.tx_credits, brf.rx_given, len);
        bt_ser_rx(p + at, len);
        brf_credit_back();
    }
}

/* main loop: bytes to the phone, as many frames as they need, as its credits allow -> the bytes sent */
static uint32_t brf_send(const uint8_t *p, uint32_t n)
{
    uint32_t sent = 0;
    if (!brf.open)
        return 0;
    if (brf.cfc && !brf.tx_credits)
        brf_log("RFC no credit", brf.dlci, 0, n);
    while (sent < n) {
        uint32_t k = n - sent > brf.mtu ? brf.mtu : n - sent;
        if (brf.cfc && !brf.tx_credits)
            break;
        if (brf.cfc)
            brf.tx_credits--;
        brf_frame(brf.dlci, 0, BRF_UIH, p + sent, k, -1);
        sent += k;
    }
    return sent;
}
