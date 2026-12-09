/*
 * Internal interface between hw/ccr/v850/v850fake.c (link layer, routing
 * table, dispatcher, outgoing FIFO) and the per-module files
 * (v850fake_mod_*.c). Not installed -- only the v850fake*.c files in
 * this directory include it.
 *
 * A "module" here is one V850-internal module that answers type-1
 * messages addressed to one dst key (see v850fake.c's header comment).
 * It is described by a V850FakeModule: a name, its dst key, which
 * P[3] convention its messages use, and an on_msg() handler. The
 * handler gets each received message already parsed into a V850Msg and
 * answers with v850fake_reply()/v850fake_send(); it never touches
 * frames, seq numbers or checksums.
 */
#ifndef HW_MISC_V850FAKE_PRIV_H
#define HW_MISC_V850FAKE_PRIV_H

struct V850FakeState;

/* Max data bytes in one type-1 message (128-byte payload - 4 header). */
#define V850FAKE_MSG_MAX_DATA 124

/* One received type-1 message. Pointers are valid only during on_msg(). */
typedef struct V850Msg {
    uint8_t src;            /* payload byte 0: source key */
    uint8_t dst;            /* payload byte 1: destination key */
    uint8_t id;             /* payload byte 2: message id / opcode */
    uint8_t p3;             /* payload byte 3: "length" (data or total --
                             * module convention, see p3_is_total) */
    const uint8_t *data;    /* payload bytes 4.. (zero-padded to 128) */
    uint16_t frame_len;     /* frame header length field (payload bytes) */
    uint16_t data_len;      /* frame_len - 4 */
} V850Msg;

typedef struct V850FakeModule V850FakeModule;
struct V850FakeModule {
    const char *name;       /* for logging */
    uint8_t dst_key;        /* messages to this key are offered to on_msg */
    uint8_t module_id;      /* V850-internal module id, informational */
    bool p3_is_total;       /* replies write P[3] = 4 + data length (true)
                             * or just the data length (false) */
    /* Return true if handled (even if "handled" means "deliberately no
     * reply"), false to let the generic log-only handling run. */
    bool (*on_msg)(struct V850FakeState *s, const V850FakeModule *self,
                   const V850Msg *m);
    /* Optional: called once when the link comes up, so a module can
     * send its own unsolicited startup messages. */
    void (*on_link_up)(struct V850FakeState *s, const V850FakeModule *self);
    /* Optional: called each time the link arms an idle frame (nothing queued),
     * so a module can feed one unsolicited message per idle slot. */
    void (*on_idle)(struct V850FakeState *s, const V850FakeModule *self);
};

/* Queue a type-1 message src->dst/id with `len` data bytes. */
void v850fake_send(struct V850FakeState *s, const V850FakeModule *mod,
                   uint8_t src, uint8_t dst, uint8_t id,
                   const uint8_t *data, uint8_t len);

/* Queue a reply to `m` (src/dst swapped) with message id `id`. */
void v850fake_reply(struct V850FakeState *s, const V850FakeModule *mod,
                    const V850Msg *m, uint8_t id,
                    const uint8_t *data, uint8_t len);

/* Log "v850fake: wire1 src=.. dst=.. msg=.. [module] -- <text>". */
void v850fake_log(const V850FakeModule *mod, const V850Msg *m,
                  const char *fmt, ...) G_GNUC_PRINTF(3, 4);

/*
 * CAL module (0x11) per-category "have I already queued this
 * category's burst" state, owned by v850fake.c (reset at device
 * reset) but used only by v850fake_mod_cal.c -- see its GROUP
 * handler's comment for why this exists. `category_idx` must be < 9.
 */
uint8_t v850fake_cal_next_chunk(struct V850FakeState *s, uint8_t category_idx);
void v850fake_cal_set_next_chunk(struct V850FakeState *s,
                                  uint8_t category_idx, uint8_t next_chunk);
/* Drops any still-queued CAL GROUP chunk replies tagged `stale_echo_tag`. */
void v850fake_cal_flush_stale(struct V850FakeState *s, uint8_t stale_echo_tag);
/* 0xff = none serviced yet. */
uint8_t v850fake_cal_last_category(struct V850FakeState *s);
void v850fake_cal_set_last_category(struct V850FakeState *s, uint8_t category_idx);

/* The modeled modules, one per v850fake_mod_*.c. */
extern const V850FakeModule v850fake_mod_cal;
extern const V850FakeModule v850fake_mod_pm;
extern const V850FakeModule v850fake_mod_hmi;
void v850fake_hmi_pm_level(unsigned level);
void v850fake_pm_power(bool on);     /* SHUTDOWN_REQ (screen-off view) / wakeup (v850fake_mod_pm.c) */
void v850fake_hmi_power_key(void);   /* power key pressed (see v850fake_mod_hmi.c) */
extern const V850FakeModule v850fake_mod_aqa;
extern const V850FakeModule v850fake_mod_aqa_play;

/* Byte helpers shared by the link layer and the modules. */
static inline uint16_t rd_be16(const uint8_t *p)
{
    return (p[0] << 8) | p[1];
}

static inline uint32_t rd_be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | p[3];
}

static inline void wr_be16(uint8_t *p, uint16_t v)
{
    p[0] = v >> 8;
    p[1] = v & 0xff;
}

static inline void wr_be32(uint8_t *p, uint32_t v)
{
    p[0] = v >> 24;
    p[1] = (v >> 16) & 0xff;
    p[2] = (v >> 8) & 0xff;
    p[3] = v & 0xff;
}

static inline uint16_t rd_le16(const uint8_t *p)
{
    return p[0] | (p[1] << 8);
}

static inline void wr_le16(uint8_t *p, uint16_t v)
{
    p[0] = v & 0xff;
    p[1] = v >> 8;
}

#endif
