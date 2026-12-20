/*
 * Copyright (c) 2024 Particle Industries, Inc.  All rights reserved.
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation, either
 * version 3 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, see <http://www.gnu.org/licenses/>.
 */

#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif /* __cplusplus */

typedef struct if_req_driver_specific {
    uint32_t type;
} if_req_driver_specific;

typedef enum if_req_driver_specific_type {
    IF_REQ_DRIVER_SPECIFIC_NONE = 0,
    IF_REQ_DRIVER_SPECIFIC_WIZNET_PIN_REMAP = 1,
    // FIXME: for compatibility
    IF_WIZNET_DRIVER_SPECIFIC_PIN_REMAP = IF_REQ_DRIVER_SPECIFIC_WIZNET_PIN_REMAP,
    IF_REQ_DRIVER_SPECIFIC_PPP_SERVER_UART_SETTINGS = 2,
    IF_REQ_DRIVER_SPECIFIC_PPP_SERVER_SERIAL_SETTINGS = 2
} if_req_driver_specific_type;

typedef struct if_wiznet_pin_remap {
    if_req_driver_specific base;
    uint16_t cs_pin;
    uint16_t reset_pin;
    uint16_t int_pin;
} if_wiznet_pin_remap;

typedef struct if_req_ppp_server_serial_settings {
    if_req_driver_specific base;
    uint8_t serial;
    uint8_t usbserial;
    uint8_t reserved[2];
    uint32_t baud;
    uint32_t config;
    uint32_t reserved1;
} __attribute__((__packed__)) if_req_ppp_server_serial_settings;

#define IF_REQ_INVALID_SERIAL_INTERFACE (0xFF)

typedef if_req_ppp_server_serial_settings if_req_ppp_server_uart_settings;

#if defined(WIZNET_RXFIX) && WIZNET_RXFIX

/* W5500 receive-path recovery: counters of the driver, read with
 * if_request(iface, IF_REQ_DRIVER_SPECIFIC, &stats, sizeof(stats), NULL) on the Ethernet
 * interface, with stats.base.type = IF_REQ_DRIVER_SPECIFIC_WIZNET_STATS.
 *
 * A system part built without WIZNET_RXFIX does not know the request and returns an error, so an
 * application can tell which system part is installed.
 *
 * The struct only grows at its end. The driver fills min(request size, its own size) bytes and
 * reports that number in 'size', with its 'version'. A request must hold at least the fields
 * up to and including 'version'. All counters are uint32_t and wrap. */
#define IF_REQ_DRIVER_SPECIFIC_WIZNET_STATS (0x57495A01u)
#define IF_WIZNET_STATS_VERSION (1)

/* if_wiznet_stats.last_fault_cause */
#define IF_WIZNET_FAULT_NONE (0)
#define IF_WIZNET_FAULT_HDR (1)         /* length header failed its check twice: last_fault_hdr and last_fault_rsr tell how */
#define IF_WIZNET_FAULT_RX_REGS (2)     /* Sn_RX_RSR or Sn_RX_RD not readable or out of range for several passes */
#define IF_WIZNET_FAULT_SOCKET (3)      /* state poll: socket 0 not open in MACRAW mode, or VERSIONR not 04 (see last_fault_ver) */
#define IF_WIZNET_FAULT_TX_STALL (4)    /* no room in the TX memory in time */

/* if_wiznet_stats.last_fault_tier: what the driver did about the fault */
#define IF_WIZNET_TIER_NONE (0)         /* nothing: a heavy tier was wanted but is held off (back-off) */
#define IF_WIZNET_TIER_REALIGN (1)      /* Sn_RX_RD = Sn_RX_WR, RECV */
#define IF_WIZNET_TIER_REOPEN (2)       /* CLOSE, OPEN in place */
#define IF_WIZNET_TIER_REINIT (3)       /* register reset of the chip, re-open in place */
#define IF_WIZNET_TIER_HWRESET (4)      /* reset pin, then as REINIT */

typedef struct if_wiznet_stats {
    if_req_driver_specific base;
    uint16_t size;              /* out: bytes of this struct filled by the driver */
    uint16_t version;           /* out: IF_WIZNET_STATS_VERSION of the driver */
    uint32_t now_ms;            /* out: millisecond clock of the driver when it answered */

    /* receive */
    uint32_t rx_frames;         /* frames handed to the stack */
    uint32_t rx_dropped;        /* frames taken out of the chip and not handed to the stack */
    uint32_t rx_no_pbuf;        /* pbuf_alloc failed (the frame stays in the chip unless the chip is filling up) */
    uint32_t rsr_unstable;      /* Sn_RX_RSR not read twice the same in 4 tries, or above 16384 */
    uint32_t reg_unstable;      /* Sn_RX_RD or Sn_TX_WR, which only the driver changes, not read twice the same */
    uint32_t rd_mismatch;       /* Sn_RX_RD read from the chip is not what the driver wrote last */
    uint32_t hdr_bad;           /* length header failed its check at the first read ... */
    uint32_t hdr_retry_ok;      /* ... and passed when everything was read again: a transient read fault */

    /* recovery */
    uint32_t faults;            /* faults that reached the recovery */
    uint32_t realign;           /* tier 1 */
    uint32_t reopen;            /* tier 2 */
    uint32_t chip_reinit;       /* tiers 3 and 4 */
    uint32_t hw_reset;          /* tier 4: reset pin pulsed */
    uint32_t recovery_held;     /* a heavy tier (3, 4) was wanted but held off by the back-off */

    /* host side: these separate "the driver cannot read" from "the chip holds something bad" */
    uint32_t spi_timeout;       /* end of a DMA transfer not signalled in time */
    uint32_t spi_stale;         /* a completion signal left over from an earlier transfer was discarded */
    uint32_t wait_timeout;      /* a bounded wait on the chip ran out (Sn_CR, Sn_SR, SEND done, VERSIONR after reset) */
    uint32_t ver_bad;           /* VERSIONR did not read 04 at a state poll */

    /* transmit */
    uint32_t tx_stall;          /* frame dropped: no room in the TX memory in time */
    uint32_t tx_no_link;        /* frame dropped: the PHY has no link */

    /* link flag, as decided by the state poll from PHYCFGR */
    uint32_t link_up;
    uint32_t link_down;

    /* last fault that reached the recovery */
    uint32_t last_fault_ms;
    uint16_t last_fault_hdr;    /* length header as read (IF_WIZNET_FAULT_HDR) */
    uint16_t last_fault_rsr;    /* Sn_RX_RSR */
    uint16_t last_fault_rd;     /* Sn_RX_RD */
    uint16_t last_fault_wr;     /* Sn_RX_WR */
    uint8_t last_fault_cause;   /* IF_WIZNET_FAULT_xxx */
    uint8_t last_fault_tier;    /* IF_WIZNET_TIER_xxx */
    uint8_t last_fault_sr;      /* Sn_SR */
    uint8_t last_fault_mr;      /* Sn_MR */
    uint8_t last_fault_ver;     /* VERSIONR */

    uint8_t sock_mr;            /* Sn_MR the driver keeps and writes at every OPEN */
    uint8_t link_up_phy;        /* PHYCFGR at the last link_up */
    uint8_t link_down_phy;      /* PHYCFGR at the last link_down */
    uint16_t max_rsr;           /* highest Sn_RX_RSR seen: how full the chip got */
    uint16_t reserved;
} if_wiznet_stats;

#endif /* WIZNET_RXFIX */

#ifdef __cplusplus
}
#endif /* __cplusplus */
