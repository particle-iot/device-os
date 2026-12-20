#ifndef LWIP_WIZNET_RXLOGIC_H
#define LWIP_WIZNET_RXLOGIC_H

#include <stdint.h>

namespace particle { namespace net { namespace wizrx {

/* Every frame in the RX memory of a MACRAW socket is preceded by a 2-byte length in network
 * byte order. The length counts the frame and these 2 bytes. */
const uint16_t HDR_BYTES = 2;

/* RX memory of the chip, all of it given to socket 0 by the driver */
const uint32_t RX_MEM_BYTES = 16384;

/*
 * Length header
 */

enum HdrCheck {
    HDR_VALID = 0,
    HDR_TOO_SHORT = 1,      /* shorter than the shortest frame the chip passes on */
    HDR_TOO_LONG = 2,       /* longer than the longest frame */
    HDR_BEYOND_RSR = 3      /* longer than what the chip says it holds */
};

/* hdr: the length header as read. rsr: Sn_RX_RSR read just before. frameMin and frameMax:
 * shortest and longest frame, without the header. Only a header that passes may be used to
 * move the read pointer. */
inline HdrCheck checkHeader(uint16_t hdr, uint16_t rsr, uint16_t frameMin, uint16_t frameMax) {
    const uint32_t h = hdr;
    if (h < (uint32_t)frameMin + HDR_BYTES) {
        return HDR_TOO_SHORT;
    }
    if (h > (uint32_t)frameMax + HDR_BYTES) {
        return HDR_TOO_LONG;
    }
    if (h > rsr) {
        return HDR_BEYOND_RSR;
    }
    return HDR_VALID;
}

/* Sn_RX_RSR never exceeds the memory of the socket */
inline bool rsrPlausible(uint16_t rsr) {
    return rsr <= RX_MEM_BYTES;
}

/*
 * Receive pointers. Sn_RX_RD and Sn_RX_WR count modulo 65536 whatever the size of the memory;
 * the chip maps the 16-bit offset onto its 16 KB.
 */

inline uint16_t ptrAdd(uint16_t ptr, uint32_t n) {
    return (uint16_t)(((uint32_t)ptr + n) & 0xffffu);
}

/* Bytes from 'from' up to 'to', modulo 65536 */
inline uint16_t ptrDiff(uint16_t to, uint16_t from) {
    return (uint16_t)(((uint32_t)to - (uint32_t)from) & 0xffffu);
}

/* How many of the len bytes at offset ptr lie before the end of the RX memory. A read is done
 * in pieces of this size, so no SPI frame runs across the end of the memory, which is also
 * where the 16-bit offset wraps (65536 is a multiple of 16384). Never 0 for len > 0. */
inline uint16_t firstChunk(uint16_t ptr, uint16_t len) {
    const uint32_t room = RX_MEM_BYTES - ((uint32_t)ptr & (RX_MEM_BYTES - 1));
    return (len <= room) ? len : (uint16_t)room;
}

/*
 * Recovery tiers, mildest first. None of them touches the link flag of the interface.
 */

enum Tier {
    TIER_NONE = 0,          /* count only: a heavy tier is wanted but held off by the back-off */
    TIER_REALIGN = 1,       /* Sn_RX_RD = Sn_RX_WR and one RECV: drops what is stored */
    TIER_REOPEN = 2,        /* CLOSE and OPEN of socket 0 in place, socket mode kept */
    TIER_REINIT = 3,        /* register reset of the chip and re-open in place */
    TIER_HWRESET = 4        /* reset pin, then as TIER_REINIT */
};

/* Consecutive faults (no valid frame between) from which each tier is used ... */
const uint8_t ESC_STREAK_REOPEN = 2;
const uint8_t ESC_STREAK_REINIT = 3;
const uint8_t ESC_STREAK_HWRESET = 5;
/* ... and faults inside one window, valid frames between or not */
const uint8_t ESC_WINDOW_REOPEN = 4;
const uint8_t ESC_WINDOW_REINIT = 8;
const uint8_t ESC_WINDOW_HWRESET = 16;
const uint32_t ESC_WINDOW_MS = 10000;
/* Pause after a heavy tier (REINIT, HWRESET) before the next one: doubled each time */
const uint32_t ESC_HEAVY_BACKOFF_MIN_MS = 1000;
const uint32_t ESC_HEAVY_BACKOFF_MAX_MS = 60000;
/* This long without a fault: start again from the mildest tier */
const uint32_t ESC_QUIET_MS = 60000;

struct Escalation {
    uint8_t streak;             /* consecutive faults, cleared by a valid frame */
    uint8_t inWindow;           /* faults in the running window */
    uint32_t windowStartMs;
    uint32_t lastFaultMs;
    uint32_t heavyBackoffMs;    /* 0: no heavy tier was run since the last quiet period */
    uint32_t heavyNotBeforeMs;  /* valid when heavyBackoffMs is not 0 */
};

/* A frame with a valid header was taken out of the chip */
inline void escGoodFrame(Escalation& e) {
    e.streak = 0;
}

/* One fault. minTier is the mildest tier that makes sense for this kind of fault (a bad length
 * header: REALIGN; a socket that is not open: REOPEN; a chip that does not answer: HWRESET).
 * Returns the tier to run now.
 *
 * The tier rises with the number of consecutive faults and with the number of faults in the
 * window. The heavy tiers are spaced by a back-off that doubles, so a chip that no reset cures
 * costs one reset per back-off period and not one per fault. While they are held off, a fault
 * gets minTier if that is a light tier and nothing otherwise; held tells that this happened. */
inline Tier escOnFault(Escalation& e, uint32_t nowMs, Tier minTier, bool& held) {
    held = false;
    if ((uint32_t)(nowMs - e.lastFaultMs) > ESC_QUIET_MS) {
        e.streak = 0;
        e.inWindow = 0;
        e.windowStartMs = nowMs;
        e.heavyBackoffMs = 0;
    } else if ((uint32_t)(nowMs - e.windowStartMs) > ESC_WINDOW_MS) {
        e.inWindow = 0;
        e.windowStartMs = nowMs;
    }
    e.lastFaultMs = nowMs;
    if (e.streak < 255) {
        e.streak++;
    }
    if (e.inWindow < 255) {
        e.inWindow++;
    }

    Tier want = TIER_REALIGN;
    if (e.streak >= ESC_STREAK_HWRESET || e.inWindow >= ESC_WINDOW_HWRESET) {
        want = TIER_HWRESET;
    } else if (e.streak >= ESC_STREAK_REINIT || e.inWindow >= ESC_WINDOW_REINIT) {
        want = TIER_REINIT;
    } else if (e.streak >= ESC_STREAK_REOPEN || e.inWindow >= ESC_WINDOW_REOPEN) {
        want = TIER_REOPEN;
    }
    if (want < minTier) {
        want = minTier;
    }
    if (want >= TIER_REINIT) {
        if (e.heavyBackoffMs != 0 && (int32_t)(nowMs - e.heavyNotBeforeMs) < 0) {
            held = true;
            return (minTier < TIER_REINIT) ? minTier : TIER_NONE;
        }
        uint32_t backoff = e.heavyBackoffMs ? e.heavyBackoffMs * 2 : ESC_HEAVY_BACKOFF_MIN_MS;
        if (backoff > ESC_HEAVY_BACKOFF_MAX_MS) {
            backoff = ESC_HEAVY_BACKOFF_MAX_MS;
        }
        e.heavyBackoffMs = backoff;
        e.heavyNotBeforeMs = nowMs + backoff;
    }
    return want;
}

/*
 * Link flag. The flag follows the link bit of the PHY: up at once, down only when "no link"
 * was read for confirmMs, and not while a hold runs. The driver starts a hold after its own
 * chip reset, because the PHY may negotiate again and that is not a cable pull.
 */

enum LinkAction {
    LINK_KEEP = 0,
    LINK_RAISE = 1,
    LINK_DROP = 2
};

struct LinkFilter {
    bool lowSeen;               /* flag up and the PHY read "no link"; lowSinceMs is valid */
    bool holdArmed;             /* holdUntilMs is valid */
    uint32_t lowSinceMs;
    uint32_t holdUntilMs;
};

inline void linkHold(LinkFilter& f, uint32_t nowMs, uint32_t holdMs) {
    f.holdUntilMs = nowMs + holdMs;
    f.holdArmed = true;
}

/* One reading of the PHY link bit. phyLink: the bit. flagUp: the link flag of the interface
 * now. While lowSeen is set the PHY has to be read at the short interval. */
inline LinkAction linkPoll(LinkFilter& f, uint32_t nowMs, bool phyLink, bool flagUp, uint32_t confirmMs) {
    if (f.holdArmed && (int32_t)(nowMs - f.holdUntilMs) >= 0) {
        f.holdArmed = false;
    }
    if (phyLink || !flagUp) {
        f.lowSeen = false;
        return (phyLink && !flagUp) ? LINK_RAISE : LINK_KEEP;
    }
    if (!f.lowSeen) {
        f.lowSeen = true;
        f.lowSinceMs = nowMs;
        return LINK_KEEP;
    }
    if (f.holdArmed || (uint32_t)(nowMs - f.lowSinceMs) < confirmMs) {
        return LINK_KEEP;
    }
    f.lowSeen = false;
    return LINK_DROP;
}

} } } /* particle::net::wizrx */

#endif /* LWIP_WIZNET_RXLOGIC_H */
