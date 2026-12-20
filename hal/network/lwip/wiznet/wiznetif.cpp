/*
 * Copyright (c) 2018 Particle Industries, Inc.  All rights reserved.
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

#include "logging.h"
LOG_SOURCE_CATEGORY("net.en")

#include "wiznetif.h"
#include "wiznetif_config.h"
#include <lwip/opt.h>
#include <lwip/mem.h>
#include <lwip/pbuf.h>
#include <lwip/ethip6.h>
#include <lwip/etharp.h>
#include "delay_hal.h"
#include "timer_hal.h"
#include "gpio_hal.h"
#include "service_debug.h"
#undef SOCK_STREAM
#undef SOCK_DGRAM
#include "wizchip_conf.h"
#include <netif/ethernet.h>
#include <lwip/netifapi.h>
#include <lwip/dhcp.h>
#include <lwip/dns.h>
#include <algorithm>
#include "lwiplock.h"
#include "interrupts_hal.h"
#include "deviceid_hal.h"
#include "bytes2hexbuf.h"
#include "system_error.h"
#include "concurrent_hal.h"

#include "platform_config.h"
#include "spi_lock.h"
#include "check.h"

#if WIZNET_RXFIX
#include <cstddef>
#include <cstring>
#endif /* WIZNET_RXFIX */

#ifndef WIZNET_SPI_MODE
#define WIZNET_SPI_MODE SPI_MODE3
#endif /* WIZNET_SPI_MODE */

#ifndef WIZNET_SPI_BITORDER
#define WIZNET_SPI_BITORDER MSBFIRST
#endif /* WIZNET_SPI_BITORDER */

#ifndef WIZNET_SPI_CLOCK
#define WIZNET_SPI_CLOCK (HAL_PLATFORM_ETHERNET_FEATHERWING_SPI_CLOCK)
#endif /* WIZNET_SPI_CLOCK */

#if WIZNET_RXFIX
/*
 * W5500 receive-path recovery, compiled only with WIZNET_RXFIX=1.
 *
 * The code without WIZNET_RXFIX treats a frame length of 1522 or more in input() as fatal: it moves the read
 * pointer by that length, then runs closeRaw() and openRaw(). closeRaw() drops the link flag of
 * the interface, on which the network manager releases the DHCP lease, and openRaw() writes a
 * constant socket mode over the one the application had set. One bad length costs the Ethernet
 * connection for seconds.
 *
 * With WIZNET_RXFIX:
 *  - Receive: Sn_RX_RSR is read until two reads agree (bounded). The length header is checked
 *    against the frame bounds and against Sn_RX_RSR, and nothing is written to the chip before
 *    that. A header that fails is read once more before it counts as a fault. Per frame there
 *    is one absolute write of Sn_RX_RD and one RECV.
 *  - Recovery in tiers, none of which touches the link flag: read again, realign
 *    (Sn_RX_RD = Sn_RX_WR), CLOSE/OPEN in place with the last known good socket mode, register
 *    reset of the chip in place, reset pin. See chipFault().
 *  - pollState() is the only place that changes the link flag while the interface is
 *    administratively up. It follows PHYCFGR, with a confirmation time before "down".
 *  - Every wait on the chip is bounded and every event is counted (if_wiznet_stats, read with
 *    the driver-specific request IF_REQ_DRIVER_SPECIFIC_WIZNET_STATS).
 *
 * Administrative up and down behave as before: up(), openRaw() and closeRaw() do the same
 * register sequence with the same 500 ms waits as the stock code, and closeRaw() still drops the link
 * flag. They are rewritten on the helpers below only to make room: the system part has about
 * 1 KB of flash left on the Boron.
 *
 * Locks. The SPI bus lock is taken inside each register access and is never held across a
 * call into lwIP. Where the lwIP core lock and the bus are both needed, the core lock is taken
 * first, which is the order up(), down(), openRaw() and closeRaw() always had. The receive
 * path and the realign take no core lock while they talk to the chip, and pollState() reads
 * the chip before it takes the core lock for the flag. The re-open and the chip
 * re-initialisation take the core lock, as the the stock code recovery did, so they cannot
 * interleave with an administrative up or down run by another thread.
 *
 * The values below can each be set from the build (GLOBAL_DEFINES).
 */
#ifndef WIZNET_POLL_MS
#define WIZNET_POLL_MS (20)                     /* wait for work in polling mode (no interrupt pin) */
#endif
#ifndef WIZNET_RX_FRAMES_PER_PASS
#define WIZNET_RX_FRAMES_PER_PASS (16)          /* receive budget of one pass: frames ... */
#endif
#ifndef WIZNET_RX_MS_PER_PASS
#define WIZNET_RX_MS_PER_PASS (15)              /* ... and time */
#endif
#ifndef WIZNET_RX_PASS_PAUSE_MS
#define WIZNET_RX_PASS_PAUSE_MS (2)             /* budget used up: pause for the lower threads */
#endif
#ifndef WIZNET_NOPBUF_BACKOFF_MS
#define WIZNET_NOPBUF_BACKOFF_MS (20)           /* no pbuf: time for the stack to free some */
#endif
#ifndef WIZNET_RX_HIGH_WATER
#define WIZNET_RX_HIGH_WATER (12 * 1024)        /* no pbuf and the chip holds this many bytes: drop */
#endif
#ifndef WIZNET_FRAME_MIN
#define WIZNET_FRAME_MIN (60)                   /* shortest frame: the chip passes on no runts */
#endif
#ifndef WIZNET_FRAME_MAX
#define WIZNET_FRAME_MAX (1518)                 /* longest frame: with VLAN tag, without FCS */
#endif
#ifndef WIZNET_CMD_TIMEOUT_MS
#define WIZNET_CMD_TIMEOUT_MS (20)              /* Sn_CR to clear, Sn_SR to reach a state (receive and recovery) */
#endif
#ifndef WIZNET_SPI_XFER_TIMEOUT_MS
#define WIZNET_SPI_XFER_TIMEOUT_MS (200)        /* end of one DMA transfer */
#endif
#ifndef WIZNET_TX_SPACE_TIMEOUT_MS
#define WIZNET_TX_SPACE_TIMEOUT_MS (50)         /* room in the TX memory */
#endif
#ifndef WIZNET_TX_DONE_TIMEOUT_MS
#define WIZNET_TX_DONE_TIMEOUT_MS (100)         /* SEND completed */
#endif
#ifndef WIZNET_LINK_POLL_MS
#define WIZNET_LINK_POLL_MS (500)               /* state poll, as the stock code */
#endif
#ifndef WIZNET_LINK_RECHECK_MS
#define WIZNET_LINK_RECHECK_MS (100)            /* state poll while something is being confirmed */
#endif
#ifndef WIZNET_LINK_DOWN_CONFIRM_MS
#define WIZNET_LINK_DOWN_CONFIRM_MS (300)       /* "no link" must last this long before the flag drops */
#endif
#ifndef WIZNET_LINK_HOLD_MS
#define WIZNET_LINK_HOLD_MS (4000)              /* no flag drop this long after the driver's own chip reset */
#endif
#ifndef WIZNET_FAULT_LOG_MIN_MS
#define WIZNET_FAULT_LOG_MIN_MS (1000)          /* at most one error line per this time */
#endif
#endif /* WIZNET_RXFIX */

#define WAIT_TIMED(timeout, expr) ({                                            \
    uint32_t _millis = HAL_Timer_Get_Milli_Seconds();                           \
    bool res = true;                                                            \
    while((expr))                                                               \
    {                                                                           \
        int32_t dt = (HAL_Timer_Get_Milli_Seconds() - _millis);                 \
        bool nok = ((timeout < dt)                                              \
                   && (expr))                                                   \
                   || (dt < 0);                                                 \
        if (nok)                                                                \
        {                                                                       \
            res = false;                                                        \
            break;                                                              \
        }                                                                       \
        /* I'd really love to get rid of this */                                \
        HAL_Delay_Milliseconds(1);                                              \
    }                                                                           \
    res;                                                                        \
})

using namespace particle::net;

namespace {

#if !WIZNET_RXFIX
// Copy-paste from w5500.c
void wiz_recv_data_ext(uint8_t sn, uint8_t *wizdata, uint16_t len, bool increase = true)
{
    uint16_t ptr = 0;
    uint32_t addrsel = 0;

    if(len == 0) return;
    ptr = getSn_RX_RD(sn);
    //M20140501 : implict type casting -> explict type casting
    //addrsel = ((ptr << 8) + (WIZCHIP_RXBUF_BLOCK(sn) << 3);
    addrsel = ((uint32_t)ptr << 8) + (WIZCHIP_RXBUF_BLOCK(sn) << 3);
    //
    WIZCHIP_READ_BUF(addrsel, wizdata, len);
    ptr += len;

    if (increase) {
        setSn_RX_RD(sn,ptr);
    }
}
#endif /* !WIZNET_RXFIX */

const hal_spi_info_t WIZNET_DEFAULT_CONFIG = {
    .version = HAL_SPI_INFO_VERSION,
    .system_clock = 0,
    .default_settings = 0,
    .enabled = true,
    .mode = SPI_MODE_MASTER,
    .clock = WIZNET_SPI_CLOCK,
    .bit_order = WIZNET_SPI_BITORDER,
    .data_mode = WIZNET_SPI_MODE,
    .ss_pin = PIN_INVALID
};

const int WIZNET_DEFAULT_TIMEOUT = 500;
const int WIZNET_DEFAULT_TIMEOUT_POLL = 100;
/* FIXME */
const unsigned int WIZNET_INRECV_NEXT_BACKOFF = 50;
const unsigned int WIZNET_DEFAULT_RX_FRAMES_PER_ITERATION = PBUF_POOL_SIZE / 2;

#if WIZNET_RXFIX

namespace rxcfg {

const int pollMs = WIZNET_POLL_MS;
const unsigned int rxFramesPerPass = WIZNET_RX_FRAMES_PER_PASS;
const system_tick_t rxMsPerPass = WIZNET_RX_MS_PER_PASS;
const int rxPassPauseMs = WIZNET_RX_PASS_PAUSE_MS;
const int noPbufBackoffMs = WIZNET_NOPBUF_BACKOFF_MS;
const uint16_t rxHighWater = WIZNET_RX_HIGH_WATER;
const uint16_t frameMin = WIZNET_FRAME_MIN;
const uint16_t frameMax = WIZNET_FRAME_MAX;
const system_tick_t cmdTimeoutMs = WIZNET_CMD_TIMEOUT_MS;
const system_tick_t spiXferTimeoutMs = WIZNET_SPI_XFER_TIMEOUT_MS;
const system_tick_t txSpaceTimeoutMs = WIZNET_TX_SPACE_TIMEOUT_MS;
const system_tick_t txDoneTimeoutMs = WIZNET_TX_DONE_TIMEOUT_MS;
const system_tick_t linkPollMs = WIZNET_LINK_POLL_MS;
const system_tick_t linkRecheckMs = WIZNET_LINK_RECHECK_MS;
const uint32_t linkDownConfirmMs = WIZNET_LINK_DOWN_CONFIRM_MS;
const uint32_t linkHoldMs = WIZNET_LINK_HOLD_MS;
const system_tick_t faultLogMinMs = WIZNET_FAULT_LOG_MIN_MS;

/* Not meant to be tuned */
const unsigned int regReadTries = 4;        /* reads of a 16-bit register until two agree */
const uint8_t rxRegBadPasses = 5;           /* passes with unusable RX registers before it is a fault */
const system_tick_t chipStartMs = 300;      /* time for the chip to answer after the reset pin, as isPresent() */
const uint16_t txMemBytes = 16 * 1024;

} /* rxcfg */

/* VERSIONR of a W5500 */
const uint8_t WIZNET_VERSION_W5500 = 0x04;
/* Socket mode of the stock code: MACRAW, MAC filter, IPv6 blocked */
const uint8_t WIZNET_SOCK_MR_DEFAULT = Sn_MR_MACRAW | Sn_MR_MFEN | Sn_MR_MIP6B;
/* PHYCFGR: bit 7 low holds the PHY in reset; bits 6 to 3 select the operation mode */
const uint8_t WIZNET_PHYCFGR_NRST = 0x80;
const uint8_t WIZNET_PHYCFGR_MODE = PHYCFGR_OPMD | PHYCFGR_OPMDC_ALLA;

/* Register access, one SPI frame per register, through the burst callbacks, whose wait for the
 * end of a transfer is bounded (WizNetif::spiXfer). The vendor getters read a 16-bit register
 * as two frames of one byte each, and getSn_RX_RSR() and getSn_TX_FSR() loop without a bound
 * until two reads agree. */
uint8_t rd8(uint32_t addrSel) {
    uint8_t b = 0;
    WIZCHIP_READ_BUF(addrSel, &b, sizeof(b));
    return b;
}

uint16_t rd16(uint32_t addrSel) {
    uint8_t b[2] = {};
    WIZCHIP_READ_BUF(addrSel, b, sizeof(b));
    return (uint16_t)(((uint16_t)b[0] << 8) | b[1]);
}

void wr16(uint32_t addrSel, uint16_t v) {
    uint8_t b[2] = { (uint8_t)(v >> 8), (uint8_t)v };
    WIZCHIP_WRITE_BUF(addrSel, b, sizeof(b));
}

/* v: in, a first read of the register; out, the last value read. true when two consecutive
 * reads agreed. */
bool rd16Stable(uint32_t addrSel, uint16_t& v) {
    for (unsigned int i = 0; i < rxcfg::regReadTries; i++) {
        const uint16_t again = rd16(addrSel);
        if (again == v) {
            return true;
        }
        v = again;
    }
    return false;
}

#endif /* WIZNET_RXFIX */

} /* anonymous */

WizNetif* WizNetif::instance_ = nullptr;

#if WIZNET_RXFIX

WizNetif::WizNetif(hal_spi_interface_t spi, const uint8_t mac[6])
        : BaseNetif(),
          spi_(spi),
          pwrState_(IF_POWER_STATE_NONE),
          spiLock_(spi, WIZNET_DEFAULT_CONFIG) {

    LOG(INFO, "Creating Wiznet LwIP interface");

    instance_ = this;

    SPARK_ASSERT(os_semaphore_create(&spiSem_, 1, 0) == 0);

    reg_wizchip_cris_cbfunc(
        [](void) -> void {
            auto self = instance();
            self->spiLock_.lock();
        },
        [](void) -> void {
            auto self = instance();
            self->spiLock_.unlock();
        }
    );
    reg_wizchip_cs_cbfunc(
        [](void) -> void {
            auto self = instance();
            hal_gpio_write(self->cs_, 0);
        },
        [](void) -> void {
            auto self = instance();
            hal_gpio_write(self->cs_, 1);
        }
    );
    reg_wizchip_spi_cbfunc(
        [](void) -> uint8_t {
            auto self = instance();
            return hal_spi_transfer(self->spi_, 0xff);
        },
        [](uint8_t wb) -> void {
            auto self = instance();
            hal_spi_transfer(self->spi_, wb);
        }
    );
    /* The stock code ignores the result of its wait for the end of a transfer. spiXfer() bounds
     * and counts it. */
    reg_wizchip_spiburst_cbfunc(
        [](uint8_t* pBuf, uint16_t len) -> void {
            auto self = instance();
            self->spiXfer(nullptr, pBuf, len);
        },
        [](uint8_t* pBuf, uint16_t len) -> void {
            auto self = instance();
            self->spiXfer(pBuf, nullptr, len);
        }
    );

    netif_.hwaddr_len = ETHARP_HWADDR_LEN;
    memcpy(netif_.hwaddr, mac, ETHARP_HWADDR_LEN);

    exit_ = false;
    down_ = true;
    if (!netifapi_netif_add(interface(), nullptr, nullptr, nullptr, this, initCb, ethernet_input)) {
        SPARK_ASSERT(os_queue_create(&queue_, sizeof(void*), 256, nullptr) == 0);
        registerHandlers();
    }
}

#else /* WIZNET_RXFIX */

WizNetif::WizNetif(hal_spi_interface_t spi, const uint8_t mac[6])
        : BaseNetif(),
          spi_(spi),
          pwrState_(IF_POWER_STATE_NONE),
          spiLock_(spi, WIZNET_DEFAULT_CONFIG) {

    LOG(INFO, "Creating Wiznet LwIP interface");

    instance_ = this;

    SPARK_ASSERT(os_semaphore_create(&spiSem_, 1, 0) == 0);

    reg_wizchip_cris_cbfunc(
        [](void) -> void {
            auto self = instance();
            self->spiLock_.lock();
        },
        [](void) -> void {
            auto self = instance();
            self->spiLock_.unlock();
        }
    );
    reg_wizchip_cs_cbfunc(
        [](void) -> void {
            auto self = instance();
            hal_gpio_write(self->cs_, 0);
        },
        [](void) -> void {
            auto self = instance();
            hal_gpio_write(self->cs_, 1);
        }
    );
    reg_wizchip_spi_cbfunc(
        [](void) -> uint8_t {
            auto self = instance();
            return hal_spi_transfer(self->spi_, 0xff);
        },
        [](uint8_t wb) -> void {
            auto self = instance();
            hal_spi_transfer(self->spi_, wb);
        }
    );
    reg_wizchip_spiburst_cbfunc(
        [](uint8_t* pBuf, uint16_t len) -> void {
            auto self = instance();
            size_t r = 0;
            while (r < len) {
                /* FIXME: maximum DMA transfer size should be correctly handled by HAL */
                size_t t = std::min((len - r), (size_t)65535);
                hal_spi_transfer_dma(self->spi_, nullptr, pBuf + r, t, [](void) -> void {
                    auto self = instance();
                    os_semaphore_give(self->spiSem_, true);
                });
                auto self = instance();
                os_semaphore_take(self->spiSem_, WIZNET_DEFAULT_TIMEOUT, true);
                r += t;
            }
        },
        [](uint8_t* pBuf, uint16_t len) -> void {
            auto self = instance();
            size_t r = 0;
            while (r < len) {
                /* FIXME: maximum DMA transfer size should be correctly handled by HAL */
                size_t t = std::min((len - r), (size_t)65535);
                hal_spi_transfer_dma(self->spi_, pBuf + r, nullptr, t, [](void) -> void {
                    auto self = instance();
                    os_semaphore_give(self->spiSem_, true);
                });
                auto self = instance();
                os_semaphore_take(self->spiSem_, WIZNET_DEFAULT_TIMEOUT, true);
                r += t;
            }
        }
    );

    netif_.hwaddr_len = ETHARP_HWADDR_LEN;
    memcpy(netif_.hwaddr, mac, ETHARP_HWADDR_LEN);

    exit_ = false;
    down_ = true;
    if (!netifapi_netif_add(interface(), nullptr, nullptr, nullptr, this, initCb, ethernet_input)) {
        SPARK_ASSERT(os_queue_create(&queue_, sizeof(void*), 256, nullptr) == 0);
        registerHandlers();
    }
}

#endif /* WIZNET_RXFIX */

WizNetif::~WizNetif() {
    exit_ = true;
    if (queue_) {
        const void* dummy = nullptr;
        os_queue_put(queue_, &dummy, 1000, nullptr);
    }

    if (thread_) {
        os_thread_join(thread_);
        os_queue_destroy(queue_, nullptr);
    }

    if (spiSem_) {
        os_semaphore_destroy(spiSem_);
    }

    hal_spi_acquire(spi_, nullptr);
    hal_spi_end(spi_);
    hal_spi_release(spi_, nullptr);

    hal_gpio_mode(reset_, INPUT);
    hal_gpio_mode(cs_, INPUT);
    hal_gpio_mode(interrupt_, INPUT);
}

err_t WizNetif::initCb(netif* netif) {
    WizNetif* self = static_cast<WizNetif*>(netif->state);

    return self->initInterface();
}

err_t WizNetif::initInterface() {
    netif_.name[0] = 'e';
    netif_.name[1] = 'n';

    netif_.mtu = 1500;
    netif_.flags = NETIF_FLAG_BROADCAST | NETIF_FLAG_ETHARP | NETIF_FLAG_IGMP;
    /* FIXME: Remove once we enable IPv6 */
    netif_.flags |= NETIF_FLAG_NO_ND6;
    /* netif_.flags |= NETIF_FLAG_MLD6 */

    netif_.output = etharp_output;
#if LWIP_IPV6
    netif_.output_ip6 = ethip6_output;
#endif // LWIP_IPV6
    netif_.linkoutput = &WizNetif::linkOutputCb;

    uint8_t deviceId[HAL_DEVICE_ID_SIZE] = {};
    uint8_t deviceIdLen = hal_get_device_id(deviceId, sizeof(deviceId));
    hostname_ = std::make_unique<char[]>(deviceIdLen * 2 + 1);
    if (hostname_) {
        bytes2hexbuf_lower_case(deviceId, deviceIdLen, hostname_.get());
        hostname_[deviceIdLen * 2] = '\0';
    }
    netif_set_hostname(&netif_, hostname_.get());

    return ERR_OK;
}

void WizNetif::hwReset() {
    if (reset_ != PIN_INVALID) {
        hal_gpio_write(reset_, 0);
        HAL_Delay_Milliseconds(1);
        hal_gpio_write(reset_, 1);
        HAL_Delay_Milliseconds(1);
    }
}

void WizNetif::swReset() {
    wizchip_sw_reset();
}

int WizNetif::init(const WizNetifConfigData& config) {
    if (thread_) {
        // Just in case
        return SYSTEM_ERROR_INVALID_STATE;
    }
    interrupt_ = config.int_pin;
    reset_ = config.reset_pin;
    cs_ = config.cs_pin;

    hal_gpio_config_t conf = {
        .size = sizeof(conf),
        .version = HAL_GPIO_VERSION,
        .mode = OUTPUT,
        .set_value = true,
        .value = 1,
        .drive_strength = HAL_GPIO_DRIVE_DEFAULT
    };
    hal_gpio_configure(reset_, &conf, nullptr);
    hal_gpio_configure(cs_, &conf, nullptr);
    /* There should be an external 10k pull-up, but if there isn't one activate internal one
     * to prevent interrupt line from floating. Worst case it's (13k + 10k) on Gen 3 and (50k + 10k) on Gen 4.
     */
    hal_gpio_mode(interrupt_, INPUT_PULLUP);

    hwReset();
    if (!isPresent(true)) {
        pwrState_ = IF_POWER_STATE_DOWN;
        return SYSTEM_ERROR_NOT_FOUND;
    }
    if (reset_ == PIN_INVALID) {
        swReset();
    }
    pwrState_ = IF_POWER_STATE_UP;

    SPARK_ASSERT(os_thread_create(&thread_, "wiz", OS_THREAD_PRIORITY_NETWORK, &WizNetif::loop, this, OS_THREAD_STACK_SIZE_DEFAULT_HIGH) == 0);

    return 0;
}

bool WizNetif::isPresent(bool retry) {
    const auto RETRY_DELAY = 10;
    // It takes about 250ms for W5500 to startup usually
    const auto MAX_STARTUP_TIME = 300;
    uint8_t retries = retry ? MAX_STARTUP_TIME / RETRY_DELAY : 1;
    uint8_t cv = 0;
    for (uint8_t i = 0; i < retries; i++) {
        cv = getVERSIONR();
        /* VERSIONR always indicates the W5500 version as 0x04 */
        if (cv != 0x04 && retry) {
            HAL_Delay_Milliseconds(RETRY_DELAY);
            continue;
        }
        break;
    }
    if (cv != 0x04) {
        LOG(INFO, "No W5500 present");
        return false;
    }

    auto pwr = pwrState_.load();
    pwrState_ = IF_POWER_STATE_UP;
    if (pwr != IF_POWER_STATE_UP) {
        notifyPowerState(IF_POWER_STATE_UP);
    }

    return true;
}

void WizNetif::interruptCb(void* arg) {
    WizNetif* self = static_cast<WizNetif*>(arg);
    if (self && !self->inRecv_) {
        self->inRecv_ = true;
        const void* dummy = nullptr;
        os_queue_put(self->queue_, &dummy, 0, nullptr);
    }
}

#if WIZNET_RXFIX

void WizNetif::loop(void* arg) {
    WizNetif* self = static_cast<WizNetif*>(arg);
    unsigned int timeout = WIZNET_DEFAULT_TIMEOUT;
    while(!self->exit_) {
        pbuf* p = nullptr;
        os_queue_take(self->queue_, (void*)&p, timeout, nullptr);
        timeout = (self->interrupt_ == PIN_INVALID) ? rxcfg::pollMs : WIZNET_DEFAULT_TIMEOUT;
        if (p) {
            self->output(p);
        }
        /* The receive side has its turn in every pass, also in one that sent a frame
         * (the stock code skips it there). input() tells how soon it wants the next pass. */
        if (self->inRecv_ || self->interrupt_ == PIN_INVALID) {
            const int next = self->input();
            if (next) {
                timeout = next;
            }
        }
        self->pollState();
    }

    self->down();

    os_thread_exit(nullptr);
}

#else /* WIZNET_RXFIX */

void WizNetif::loop(void* arg) {
    WizNetif* self = static_cast<WizNetif*>(arg);
    unsigned int timeout = WIZNET_DEFAULT_TIMEOUT;
    while(!self->exit_) {
        pbuf* p = nullptr;
        os_queue_take(self->queue_, (void*)&p, timeout, nullptr);
        timeout = (self->interrupt_ == PIN_INVALID) ? WIZNET_DEFAULT_TIMEOUT_POLL : WIZNET_DEFAULT_TIMEOUT;
        if (p) {
            self->output(p);
        }
        if (self->inRecv_ || self->interrupt_ == PIN_INVALID) {
            int r = 1;
            if (!p) {
                r = self->input();
            }
            if (r) {
                timeout = WIZNET_INRECV_NEXT_BACKOFF;
            }
        }
        self->pollState();
    }

    self->down();

    os_thread_exit(nullptr);
}

#endif /* WIZNET_RXFIX */

#if WIZNET_RXFIX

int WizNetif::up() {
    LwipTcpIpCoreLock lk;

    // We are not yet properly initialized!
    CHECK_TRUE(thread_, SYSTEM_ERROR_INVALID_STATE);

    /* An administrative up starts from the socket mode of the stock code and from the PHY mode of
     * the pins. The application writes its own modes after it, as before; pollState() then
     * takes them over for the recoveries in place. */
    stats_.sock_mr = WIZNET_SOCK_MR_DEFAULT;
    phyCfg_ = 0;

    chipSetup();

    int r = openRaw();
    if (!r) {
        /* Attach interrupt handler */
        hal_interrupt_attach(interrupt_, &WizNetif::interruptCb, this, FALLING, nullptr);
        down_ = false;
    }

    // Just in case. We might call up() directly after powerDown().
    if (pwrState_ != IF_POWER_STATE_UP) {
        notifyPowerState(IF_POWER_STATE_UP);
    }

    return r;
}

#else /* WIZNET_RXFIX */

int WizNetif::up() {
    LwipTcpIpCoreLock lk;

    // We are not yet properly initialized!
    CHECK_TRUE(thread_, SYSTEM_ERROR_INVALID_STATE);

    uint8_t bufSizes[_WIZCHIP_SOCK_NUM_] = {16};
    wizchip_init(bufSizes, bufSizes);

    wiz_NetInfo inf = {};
    memcpy(inf.mac, netif_.hwaddr, netif_.hwaddr_len);

    wizchip_setnetinfo(&inf);

    /* Disable all interrupts */
    setIMR(0x00);
    /* Clear all interrupts */
    setIR(0xff);

    int r = openRaw();
    if (!r) {
        /* Attach interrupt handler */
        hal_interrupt_attach(interrupt_, &WizNetif::interruptCb, this, FALLING, nullptr);
        down_ = false;
    }

    // Just in case. We might call up() directly after powerDown().
    if (pwrState_ != IF_POWER_STATE_UP) {
        notifyPowerState(IF_POWER_STATE_UP);
    }

    return r;
}

#endif /* WIZNET_RXFIX */

int WizNetif::down() {
    LwipTcpIpCoreLock lk;
    down_ = true;
    /* Detach interrupt handler */
    hal_interrupt_detach(interrupt_);

    return closeRaw();
}

int WizNetif::powerUp() {
    // FIXME: As long as the interface is initialized,
    // it must have been powered up as of right now.
    // The system network manager transit the interface to powering up,
    // we should always notify the event to transit the interface to powered up.
    notifyPowerState(IF_POWER_STATE_UP);
    return SYSTEM_ERROR_NONE;
}

int WizNetif::powerDown() {
    int ret = down();
    // FIXME: This don't really power off the module.
    // Notify the system network manager that the module is powered down
    // to bypass waitInterfaceOff() as required by system sleep.
    // The system network manager transit the interface to powering down,
    // we should always notify the event to transit the interface to powered down.
    notifyPowerState(IF_POWER_STATE_DOWN);
    return ret;
}

void WizNetif::notifyPowerState(if_power_state_t state) {
    pwrState_ = state;
    if_event evt = {};
    struct if_event_power_state ev_if_power_state = {};
    evt.ev_len = sizeof(if_event);
    evt.ev_type = IF_EVENT_POWER_STATE;
    evt.ev_power_state = &ev_if_power_state;
    evt.ev_power_state->state = pwrState_;
    if_notify_event(interface(), &evt, nullptr);
}

int WizNetif::getPowerState(if_power_state_t* state) const {
    *state = pwrState_;
    return SYSTEM_ERROR_NONE;
}

int WizNetif::getNcpState(unsigned int* state) const {
    // TODO: implement it
    return SYSTEM_ERROR_NOT_SUPPORTED;
}

#if WIZNET_RXFIX

static_assert(sizeof(if_wiznet_stats) == 124, "if_wiznet_stats version 1 is 124 bytes: it may only grow at its end");

/* One DMA transfer for the WIZnet library, with a bounded and counted wait for its end.
 * The stock code ignores the result of that wait. */
void WizNetif::spiXfer(const uint8_t* tx, uint8_t* rx, size_t len) {
    if (len == 0) {
        return;
    }
    /* A completion that came after an earlier wait had given up leaves a token in the
     * semaphore. With it this wait would return before the data is in, and so would every
     * wait after it. */
    if (os_semaphore_take(spiSem_, 0, true) == 0) {
        stats_.spi_stale++;
    }
    hal_spi_transfer_dma(spi_, tx, rx, len, [](void) -> void {
        auto self = instance();
        os_semaphore_give(self->spiSem_, true);
    });
    if (os_semaphore_take(spiSem_, rxcfg::spiXferTimeoutMs, true) != 0) {
        stats_.spi_timeout++;
        /* The HAL waits without a bound for a transfer in progress before it starts the next
         * one: end this one here. */
        hal_spi_transfer_dma_cancel(spi_);
    }
}

/* Waits until (register & mask) == value, at most timeoutMs. A wait that runs out is counted. */
bool WizNetif::waitReg(uint32_t addrSel, uint8_t mask, uint8_t value, system_tick_t timeoutMs) {
    const system_tick_t start = HAL_Timer_Get_Milli_Seconds();
    while ((rd8(addrSel) & mask) != value) {
        if (HAL_Timer_Get_Milli_Seconds() - start >= timeoutMs) {
            stats_.wait_timeout++;
            return false;
        }
        HAL_Delay_Milliseconds(1);
    }
    return true;
}

bool WizNetif::sockCmd(uint8_t cmd, system_tick_t timeoutMs) {
    setSn_CR(0, cmd);
    /* After W5500 accepts the command, the Sn_CR register is automatically cleared to 0x00. */
    return waitReg(Sn_CR(0), 0xff, 0x00, timeoutMs);
}

/* CLOSE of socket 0: the chip side of closeRaw(). The link flag is not touched here. */
void WizNetif::sockClose(system_tick_t timeoutMs) {
    sockCmd(Sn_CR_CLOSE, timeoutMs);
    /* Clear interrupts */
    setSn_IR(0, 0xff);
    /* Disable all interrupts */
    setSIMR(0x00);
    /* Waiting for it to get closed */
    waitReg(Sn_SR(0), 0xff, SOCK_CLOSED, timeoutMs);
}

/* OPEN of socket 0 in MACRAW mode: the chip side of openRaw(). The stock code writes a constant
 * socket mode here. This writes stats_.sock_mr: the same constant after an administrative up,
 * and from then on the mode last seen in use, so a recovery keeps what the application has
 * set (multicast blocking). */
int WizNetif::sockOpen(system_tick_t timeoutMs) {
    // Use maximum buffer sizes for MACRAW socket 0
    // This should happen in wizchip_init() but just in case doing it again
    setSn_RXBUF_SIZE(0, 16);
    setSn_TXBUF_SIZE(0, 16);
    setSn_MR(0, stats_.sock_mr);
    /* Set interrupt mask to input only */
    setSn_IMR(0, Sn_IR_RECV);
    /* Enable interrupts on socket 0 */
    setSIMR(0x01);
    /* Open socket */
    sockCmd(Sn_CR_OPEN, timeoutMs);
    /* OPEN initialises the pointers of the socket */
    rxRdValid_ = false;
    /* Waiting for it to get opened */
    return waitReg(Sn_SR(0), 0xff, SOCK_MACRAW, timeoutMs) ? 0 : 1;
}

int WizNetif::openRaw() {
    LwipTcpIpCoreLock lk;

    closeRaw();

    return sockOpen(WIZNET_DEFAULT_TIMEOUT);
}

int WizNetif::closeRaw() {
    LwipTcpIpCoreLock lk;

    sockClose(WIZNET_DEFAULT_TIMEOUT);

    netif_set_link_down(interface());

    return 0;
}

/* Register reset of the chip and its basic set-up, as up() always did it */
void WizNetif::chipSetup() {
    uint8_t bufSizes[_WIZCHIP_SOCK_NUM_] = {16};
    wizchip_init(bufSizes, bufSizes);

    wiz_NetInfo inf = {};
    memcpy(inf.mac, netif_.hwaddr, netif_.hwaddr_len);

    wizchip_setnetinfo(&inf);

    /* Disable all interrupts */
    setIMR(0x00);
    /* Clear all interrupts */
    setIR(0xff);
}

/* Recovery tiers 3 and 4: the chip is set up again in place, with the reset pin first when hw
 * is set, and the socket mode and PHY mode that were in use are put back. The link flag is
 * not touched: pollState() owns it. */
void WizNetif::reinitChip(bool hw) {
    if (hw && reset_ != PIN_INVALID) {
        stats_.hw_reset++;
        hwReset();
        /* The chip needs time before it answers. This wait is outside the core lock. */
        waitReg(VERSIONR, 0xff, WIZNET_VERSION_W5500, rxcfg::chipStartMs);
    }

    LwipTcpIpCoreLock lk;
    if (down_ || rd8(VERSIONR) != WIZNET_VERSION_W5500) {
        /* An administrative down came first, or the chip does not answer: nothing to set up */
        return;
    }
    stats_.chip_reinit++;
    chipSetup();

    if (phyCfg_ & PHYCFGR_OPMD) {
        /* The PHY mode had been set by software (PHYCFGR.OPMD). If the reset handed it back
         * to the mode pins, write it again and reset the PHY so that it takes effect. */
        const uint8_t mode = phyCfg_ & WIZNET_PHYCFGR_MODE;
        if ((rd8(PHYCFGR) & WIZNET_PHYCFGR_MODE) != mode) {
            setPHYCFGR(mode | WIZNET_PHYCFGR_NRST);
            setPHYCFGR(mode);
            HAL_Delay_Milliseconds(1);
            setPHYCFGR(mode | WIZNET_PHYCFGR_NRST);
        }
    }
    /* The PHY may negotiate again after this reset. That is not a cable pull: pollState()
     * does not drop the link flag for it while the hold runs. */
    wizrx::linkHold(link_, HAL_Timer_Get_Milli_Seconds(), rxcfg::linkHoldMs);

    sockOpen(rxcfg::cmdTimeoutMs);
}

/* A fault of the chip or of the access to it, found by input(), output() or pollState().
 * Records what the chip holds, then runs one recovery tier.
 *
 * minTier is the mildest tier that fits the kind of fault. The tier rises when faults follow
 * each other without a valid frame in between, or come often (wizrx::escOnFault). The heavy
 * tiers (register reset, reset pin) are spaced by a back-off that doubles. No tier touches the
 * link flag. */
void WizNetif::chipFault(uint8_t cause, wizrx::Tier minTier, uint16_t hdr, uint16_t rsr, uint16_t rd) {
    const system_tick_t now = HAL_Timer_Get_Milli_Seconds();

    /* The record first, before anything is changed in the chip */
    uint16_t wr = rd16(Sn_RX_WR(0));
    /* Frames may be coming in. If no two reads agree the last one is used: when it is wrong
     * the next header fails its check and the next tier follows. */
    rd16Stable(Sn_RX_WR(0), wr);
    stats_.faults++;
    stats_.last_fault_ms = now;
    stats_.last_fault_cause = cause;
    stats_.last_fault_hdr = hdr;
    stats_.last_fault_rsr = rsr;
    stats_.last_fault_rd = rd;
    stats_.last_fault_wr = wr;
    stats_.last_fault_sr = rd8(Sn_SR(0));
    stats_.last_fault_mr = rd8(Sn_MR(0));
    stats_.last_fault_ver = rd8(VERSIONR);
    if (stats_.last_fault_ver != WIZNET_VERSION_W5500) {
        /* The chip does not answer as a W5500: none of its registers can be trusted or set,
         * so the tiers that work through registers are pointless. */
        minTier = wizrx::TIER_HWRESET;
    }

    bool held = false;
    const wizrx::Tier tier = wizrx::escOnFault(esc_, now, minTier, held);
    if (held) {
        stats_.recovery_held++;
    }
    stats_.last_fault_tier = (uint8_t)tier;

    if (now - lastFaultLog_ >= rxcfg::faultLogMinMs) {
        lastFaultLog_ = now;
        /* cause/tier, then length header, Sn_RX_RSR, Sn_RX_RD, Sn_RX_WR, Sn_SR, Sn_MR */
        LOG(ERROR, "W5500 fault %u/%u %04x %04x %04x %04x %02x %02x",
                (unsigned)cause, (unsigned)tier, (unsigned)hdr, (unsigned)rsr, (unsigned)rd, (unsigned)wr,
                (unsigned)stats_.last_fault_sr, (unsigned)stats_.last_fault_mr);
    }

    if (tier == wizrx::TIER_REALIGN) {
        /* Tier 1: drop what the chip has stored and put the read pointer on the write
         * pointer, where the next frame will start. Socket, socket mode and link stay. */
        if (!down_) {
            stats_.realign++;
            wr16(Sn_RX_RD(0), wr);
            sockCmd(Sn_CR_RECV, rxcfg::cmdTimeoutMs);
            rxRd_ = wr;
            rxRdValid_ = true;
        }
    } else if (tier == wizrx::TIER_REOPEN) {
        /* Tier 2: CLOSE and OPEN in place. The MAC address is written again: with it and what
         * sockOpen() writes, the socket also works after a chip reset the driver did not do. */
        LwipTcpIpCoreLock lk;
        if (!down_) {
            stats_.reopen++;
            sockClose(rxcfg::cmdTimeoutMs);
            setSHAR(netif_.hwaddr);
            sockOpen(rxcfg::cmdTimeoutMs);
        }
    } else if (tier >= wizrx::TIER_REINIT) {
        reinitChip(tier == wizrx::TIER_HWRESET);
    }
}

/* Reads Sn_RX_RSR and, when something is stored, Sn_RX_RD. false: a value could not be read
 * twice the same or is out of range, and nothing may be done with either. */
bool WizNetif::rxPointers(uint16_t& rsr, uint16_t& rd) {
    rsr = rd16(Sn_RX_RSR(0));
    if (rsr == 0) {
        /* Nothing stored: an idle poll costs one SPI frame */
        return true;
    }
    /* The chip may change Sn_RX_RSR while it is being read: the datasheet asks for two reads
     * that agree. */
    if (!rd16Stable(Sn_RX_RSR(0), rsr) || !wizrx::rsrPlausible(rsr)) {
        stats_.rsr_unstable++;
        return false;
    }
    rd = rd16(Sn_RX_RD(0));
    if (!rd16Stable(Sn_RX_RD(0), rd)) {
        /* Only the driver changes Sn_RX_RD: two reads that differ are read faults */
        stats_.reg_unstable++;
        return false;
    }
    return true;
}

/* Reads len bytes of the RX memory at offset ptr. Nothing is changed in the chip. */
void WizNetif::rxRead(uint16_t ptr, uint8_t* buf, uint16_t len) {
    while (len > 0) {
        /* No SPI frame runs across the end of the RX memory */
        const uint16_t n = wizrx::firstChunk(ptr, len);
        WIZCHIP_READ_BUF(((uint32_t)ptr << 8) + (WIZCHIP_RXBUF_BLOCK(0) << 3), buf, n);
        ptr = wizrx::ptrAdd(ptr, n);
        buf += n;
        len = (uint16_t)(len - n);
    }
}

/* The only place that changes the link flag while the interface is administratively up.
 *
 * Up: as soon as PHYCFGR shows link. Down: only when "no link" was read for the confirmation
 * time, and not during the hold after the driver's own chip reset. A chip that does not answer
 * (VERSIONR not 04) counts as "no link". While something is being confirmed the poll runs at
 * the short interval, so a cable pull is reported within about a second.
 *
 * It also checks that socket 0 is still open in MACRAW mode, which nothing else would notice
 * (Sn_RX_RSR of a closed socket reads 0 for ever), and remembers the socket mode and PHY mode
 * in use for the recoveries. */
void WizNetif::pollState() {
    if (!netif_is_up(interface()) || down_) {
        return;
    }

    const system_tick_t now = HAL_Timer_Get_Milli_Seconds();
    const bool confirming = link_.lowSeen || sockBad_ || !netif_is_link_up(&netif_);
    if (now - lastStatePoll_ < (confirming ? rxcfg::linkRecheckMs : rxcfg::linkPollMs)) {
        return;
    }
    lastStatePoll_ = now;

    /* The chip is read first, without the core lock */
    const bool answers = rd8(VERSIONR) == WIZNET_VERSION_W5500;
    const uint8_t phy = rd8(PHYCFGR);
    const uint8_t mr = rd8(Sn_MR(0));
    const bool lnk = answers && (phy & PHYCFGR_LNK_ON) != 0;

    if (!answers) {
        stats_.ver_bad++;
    }
    if (!answers || rd8(Sn_SR(0)) != SOCK_MACRAW || (mr & 0x0f) != Sn_MR_MACRAW) {
        /* Twice in a row, so that one bad read does not count */
        if (sockBad_) {
            chipFault(IF_WIZNET_FAULT_SOCKET, wizrx::TIER_REOPEN, 0, 0, 0);
        }
        sockBad_ = !sockBad_;
    } else {
        sockBad_ = false;
        if (lnk) {
            phyCfg_ = phy;
            /* The application may set its own socket mode. It is taken over once two polls
             * have read the same. */
            if (mr == sockMrSeen_) {
                stats_.sock_mr = mr;
            }
            sockMrSeen_ = mr;
        }
    }
    phyLink_ = lnk;

    LwipTcpIpCoreLock lk;
    if (down_) {
        /* An administrative down came first: the flag is its business */
        return;
    }
    const wizrx::LinkAction action = wizrx::linkPoll(link_, now, lnk, netif_is_link_up(&netif_),
            rxcfg::linkDownConfirmMs);
    if (action == wizrx::LINK_RAISE) {
        LOG(INFO, "Link up");
        stats_.link_up++;
        stats_.link_up_phy = phy;
        netif_set_link_up(&netif_);
    } else if (action == wizrx::LINK_DROP) {
        LOG(INFO, "Link down");
        stats_.link_down++;
        stats_.link_down_phy = phy;
        netif_set_link_down(&netif_);
    }
}

/* One receive pass. Returns the time to wait for work before the next pass, in ms; 0 for the
 * normal poll interval. */
int WizNetif::input() {
    if (down_) {
        return 0;
    }

    const system_tick_t start = HAL_Timer_Get_Milli_Seconds();
    unsigned int count = 0;
    bool retried = false;
    bool fresh = true;
    uint16_t rsr = 0;
    uint16_t rd = 0;

    for (;;) {
        if (fresh) {
            if (!rxPointers(rsr, rd)) {
                /* Nothing was written to the chip: the next pass reads again. Only when this
                 * goes on is it a fault. */
                if (++rxRegBad_ >= rxcfg::rxRegBadPasses) {
                    rxRegBad_ = 0;
                    chipFault(IF_WIZNET_FAULT_RX_REGS, wizrx::TIER_REALIGN, 0, rsr, rd);
                }
                return rxcfg::pollMs;
            }
            rxRegBad_ = 0;
            if (rsr == 0) {
                break;
            }
            if (rsr > stats_.max_rsr) {
                stats_.max_rsr = rsr;
            }
            if (rxRdValid_ && rd != rxRd_) {
                /* Not where the driver left it: the chip is believed, the event is counted */
                stats_.rd_mismatch++;
            }
            rxRdValid_ = false;
            fresh = false;
        }

        if (count >= rxcfg::rxFramesPerPass || HAL_Timer_Get_Milli_Seconds() - start >= rxcfg::rxMsPerPass) {
            /* More is waiting in the chip: a short pause for the lower threads, then on */
            return rxcfg::rxPassPauseMs;
        }

        uint8_t h[2] = {};
        rxRead(rd, h, sizeof(h));
        /* Length of the frame plus the 2 bytes of the header itself */
        const uint16_t len = (uint16_t)(((uint16_t)h[0] << 8) | h[1]);

        if (wizrx::checkHeader(len, rsr, rxcfg::frameMin, rxcfg::frameMax) != wizrx::HDR_VALID) {
            if (!retried) {
                /* No pointer write and no RECV have happened for this frame, so everything
                 * can be read again for free. A read fault on the bus ends here. */
                retried = true;
                fresh = true;
                stats_.hdr_bad++;
                continue;
            }
            chipFault(IF_WIZNET_FAULT_HDR, wizrx::TIER_REALIGN, len, rsr, rd);
            return rxcfg::pollMs;
        }
        if (retried) {
            retried = false;
            stats_.hdr_retry_ok++;
        }

        pbuf* p = pbuf_alloc(PBUF_RAW, (u16_t)(len - wizrx::HDR_BYTES + ETH_PAD_SIZE), PBUF_POOL);
        if (p != nullptr) {
#if ETH_PAD_SIZE
            /* drop the padding word */
            pbuf_remove_header(p, ETH_PAD_SIZE);
#endif /* ETH_PAD_SIZE */
            uint16_t off = wizrx::ptrAdd(rd, wizrx::HDR_BYTES);
            for (pbuf* q = p; q != nullptr; q = q->next) {
                rxRead(off, (uint8_t*)q->payload, q->len);
                off = wizrx::ptrAdd(off, q->len);
            }
#if ETH_PAD_SIZE
            /* reclaim the padding word */
            pbuf_add_header(p, ETH_PAD_SIZE);
#endif /* ETH_PAD_SIZE */
        } else {
            stats_.rx_no_pbuf++;
            if (rsr < rxcfg::rxHighWater) {
                /* As the stock code: giving a chance to free up some pbufs, NOT dropping packet
                 * here, keeping it inside W5500 RAM */
                return rxcfg::noPbufBackoffMs;
            }
            /* The chip is filling up: this frame is dropped so that the RX memory does not
             * run full */
        }

        if (down_) {
            /* An administrative down ran meanwhile: the socket is closed, leave it alone */
            if (p != nullptr) {
                pbuf_free(p);
            }
            return 0;
        }

        /* The frame is taken out of the chip: ONE absolute write of the read pointer, then
         * ONE RECV. Nothing was written before the header had passed its check. */
        rd = wizrx::ptrAdd(rd, len);
        wr16(Sn_RX_RD(0), rd);
        sockCmd(Sn_CR_RECV, rxcfg::cmdTimeoutMs);
        rxRd_ = rd;
        rxRdValid_ = true;
        rsr = (uint16_t)(rsr - len);
        if (rsr < wizrx::HDR_BYTES) {
            fresh = true;
        }
        ++count;
        wizrx::escGoodFrame(esc_);

        if (p != nullptr) {
            LwipTcpIpCoreLock lk;
            if (netif_.input(p, &netif_) == ERR_OK) {
                stats_.rx_frames++;
                continue;
            }
            pbuf_free(p);
        }
        stats_.rx_dropped++;
    }

    /* The chip is empty */
    inRecv_ = false;
    if (interrupt_ != PIN_INVALID) {
        setSn_IR(0, Sn_IR_RECV);
        /* A frame may have come in between the last look at Sn_RX_RSR and the clear */
        if (rd16(Sn_RX_RSR(0)) != 0) {
            inRecv_ = true;
            return rxcfg::rxPassPauseMs;
        }
    } else if (count > 0) {
        /* Polling mode: nothing waits for the interrupt. The flag is cleared after frames
         * were taken, not in every idle poll. */
        setSn_IR(0, Sn_IR_RECV);
    }
    return 0;
}

#else /* WIZNET_RXFIX */

int WizNetif::openRaw() {
    LwipTcpIpCoreLock lk;

    closeRaw();

    // Use maximum buffer sizes for MACRAW socket 0
    // This should happen in wizchip_init() but just in case doing it again
    setSn_RXBUF_SIZE(0, 16);
    setSn_TXBUF_SIZE(0, 16);
    /* Set mode to MACRAW, enable MAC filtering and IPv6 packet filtering (not supported right now anyway) */
    setSn_MR(0, Sn_MR_MACRAW | Sn_MR_MFEN | Sn_MR_MIP6B);
    /* Set interrupt mask to input only */
    setSn_IMR(0, Sn_IR_RECV);
    /* Enable interrupts on socket 0 */
    setSIMR(0x01);
    /* Open socket */
    setSn_CR(0, Sn_CR_OPEN);
    /* After W5500 accepts the command, the Sn_CR register is automatically cleared to 0x00. */
    WAIT_TIMED(WIZNET_DEFAULT_TIMEOUT, getSn_CR(0));
    /* Waiting for it to get opened */
    WAIT_TIMED(WIZNET_DEFAULT_TIMEOUT, getSn_SR(0) == SOCK_CLOSED);

    int st = !(getSn_SR(0) == SOCK_MACRAW);

    LOG(TRACE, "Opened MACRAW socket, err = %d", st);

    return st;
}

int WizNetif::closeRaw() {
    LwipTcpIpCoreLock lk;

    setSn_CR(0, Sn_CR_CLOSE);
    /* After W5500 accepts the command, the Sn_CR register is automatically cleared to 0x00. */
    WAIT_TIMED(WIZNET_DEFAULT_TIMEOUT, getSn_CR(0));
    /* Clear interrupts */
    setSn_IR(0, 0xff);
    /* Disable all interrupts */
    setSIMR(0x00);
    /* Waiting for it to get closed */
    WAIT_TIMED(WIZNET_DEFAULT_TIMEOUT, getSn_SR(0) != SOCK_CLOSED);

    LOG(TRACE, "Closed MACRAW socket");

    netif_set_link_down(interface());

    return 0;
}

void WizNetif::pollState() {
    if (!netif_is_up(interface()) || down_) {
        return;
    }

    if (HAL_Timer_Get_Milli_Seconds() - lastStatePoll_ < 500) {
        return;
    }

    /* Poll link state and update if necessary */
    auto linkState = wizphy_getphylink() == PHY_LINK_ON;

    LwipTcpIpCoreLock lk;
    if (netif_is_link_up(&netif_) != linkState) {
        if (linkState) {
            LOG(INFO, "Link up");
            netif_set_link_up(&netif_);
        } else {
            LOG(INFO, "Link down");
            netif_set_link_down(&netif_);
        }
    }

    lastStatePoll_ = HAL_Timer_Get_Milli_Seconds();
}

int WizNetif::input() {
    if (down_) {
        return 0;
    }

    uint16_t size = 0;
    unsigned int count = 0;

    int r = 0;

    while ((size = getSn_RX_RSR(0)) > 0 && size != 0xffff && count < WIZNET_DEFAULT_RX_FRAMES_PER_ITERATION) {
        uint16_t pktSize = 0;
        {
            uint8_t tmp[2] = {};
            wiz_recv_data_ext(0, tmp, sizeof(tmp), false /* do not increase rx pointer */);
            setSn_CR(0, Sn_CR_RECV);
            WAIT_TIMED(WIZNET_DEFAULT_TIMEOUT, getSn_CR(0));
            pktSize = (tmp[0] << 8 | tmp[1]) - 2;
        }

        if (pktSize >= 1522 /* IEEE 802.3ac max size */) {
            // Attempt to recover
            LOG_DEBUG(WARN, "invalid packet size %u, attempting to recover the RX buffer", pktSize);
            wiz_recv_ignore(0, pktSize + 2);
            closeRaw();
            openRaw();
            break;
        }

#if ETH_PAD_SIZE
        /* allow room for Ethernet padding */
        pktSize += ETH_PAD_SIZE;
#endif /* ETH_PAD_SIZE */

        pbuf* p = pbuf_alloc(PBUF_RAW, pktSize, PBUF_POOL);
        if (p != nullptr) {
#if ETH_PAD_SIZE
            /* drop the padding word */
            pbuf_remove_header(p, ETH_PAD_SIZE);
#endif /* ETH_PAD_SIZE */
            wiz_recv_ignore(0, 2); // Skip size
            setSn_CR(0, Sn_CR_RECV);
            WAIT_TIMED(WIZNET_DEFAULT_TIMEOUT, getSn_CR(0));
            for (pbuf* q = p; q != nullptr; q = q->next) {
                wiz_recv_data(0, (uint8_t*)q->payload, q->len);
                setSn_CR(0, Sn_CR_RECV);
                WAIT_TIMED(WIZNET_DEFAULT_TIMEOUT, getSn_CR(0));
            }
#if ETH_PAD_SIZE
            /* reclaim the padding word */
            pbuf_add_header(p, ETH_PAD_SIZE);
#endif /* ETH_PAD_SIZE */
            {
                LwipTcpIpCoreLock lk;
                if (netif_.input(p, &netif_) != ERR_OK) {
                    LOG(ERROR, "Error inputing packet");
                    pbuf_free(p);
                }
            }
        } else {
            LOG(ERROR, "Failed to allocate pbuf");
#if ETH_PAD_SIZE
            pktSize -= ETH_PAD_SIZE;
#endif /* ETH_PAD_SIZE */
   
            /* Giving a chance to free up some pbufs */
            /* NOT dropping packet here, keeping it inside W5500 RAM */
            r = 1;
            break;
        }

        ++count;
    }

    auto rxr = getSn_RX_RSR(0);

    if (rxr == 0 || rxr == 0xffff) {
        inRecv_ = false;
        setSn_IR(0, Sn_IR_RECV);
    } else {
        // back-off
        r = 1;
    }

    return r;
}

#endif /* WIZNET_RXFIX */

err_t WizNetif::linkOutput(pbuf* p) {
    if (!(netif_is_up(interface()) && netif_is_link_up(interface()))) {
        return ERR_RTE;
    }

    pbuf* q = pbuf_clone(PBUF_LINK, PBUF_RAM, p);
    if (!q) {
        LOG(ERROR, "no memory to clone pbuf");
        return ERR_MEM;
    }

    if (os_queue_put(queue_, &q, 0, nullptr)) {
        LOG_DEBUG(ERROR, "Dropping packet %x, not enough space in event queue", q);
        pbuf_free(q);
        return ERR_MEM;
    }
    return ERR_OK;
}

#if WIZNET_RXFIX

/* Sends one frame. As the stock code, except: every wait is bounded and counted, a frame is dropped
 * at once while the PHY has no link, and a transmitter that is stuck is recovered in place
 * (chipFault) instead of with down() and up(), which dropped the link flag. */
void WizNetif::output(pbuf* p) {
    uint16_t txAvailable = 0;
    uint16_t ptr;
    system_tick_t start;

    if (down_) {
        goto cleanup;
    }
    if (!phyLink_) {
        /* The chip would keep the frame and SEND would not complete. The link flag can still
         * be up at this moment: confirmation time, or the hold after the driver's own chip
         * reset. */
        stats_.tx_no_link++;
        goto cleanup;
    }

#if ETH_PAD_SIZE
    pbuf_remove_header(p, ETH_PAD_SIZE); /* drop the padding word */
#endif

    start = HAL_Timer_Get_Milli_Seconds();
    for (;;) {
        /* As Sn_RX_RSR: two reads that agree. A value that cannot be had counts as no room. */
        txAvailable = rd16(Sn_TX_FSR(0));
        if (rd16Stable(Sn_TX_FSR(0), txAvailable) && txAvailable >= p->tot_len && txAvailable <= rxcfg::txMemBytes) {
            break;
        }
        if (HAL_Timer_Get_Milli_Seconds() - start >= rxcfg::txSpaceTimeoutMs) {
            /* Drop packet. This should normally not happen: with one frame sent at a time
             * the TX memory is empty here. */
            stats_.tx_stall++;
            chipFault(IF_WIZNET_FAULT_TX_STALL, wizrx::TIER_REOPEN, 0, 0, 0);
            goto cleanup;
        }
        HAL_Delay_Milliseconds(1);
    }

#if HAL_PLATFORM_SPI_DMA_SOURCE_RAM_ONLY
    // For platforms that require the DMA source address to be in RAM (as opposed to in ROM/flash)
    // we need to copy the whole pbuf queue into a single PBUF_RAM
    {
        bool copyToRam = false;
        for (pbuf* q = p; q != nullptr; q = q->next) {
            if (pbuf_match_type(q, PBUF_ROM)) {
                copyToRam = true;
                break;
            }
        }
        if (copyToRam) {
            auto pRam = pbuf_clone(PBUF_RAW, PBUF_RAM, p);
            if (!pRam) {
                LOG_DEBUG(ERROR, "Dropping packet, cannot copy to RAM");
                goto cleanup;
            }
            pbuf_free(p);
            p = pRam;
        }
    }
#endif // HAL_PLATFORM_SPI_DMA_SOURCE_RAM_ONLY

    ptr = rd16(Sn_TX_WR(0));
    if (!rd16Stable(Sn_TX_WR(0), ptr)) {
        /* Only the driver changes Sn_TX_WR: two reads that differ are read faults. A frame
         * written at a wrong offset would send whatever lies in between, so it is not sent. */
        stats_.reg_unstable++;
        goto cleanup;
    }

    for (pbuf* q = p; q != nullptr; q = q->next) {
        uint32_t addr = ((uint32_t)ptr << 8) + (WIZCHIP_TXBUF_BLOCK(0) << 3);
        WIZCHIP_WRITE_BUF(addr, (uint8_t*)q->payload, q->len);
        ptr += q->len;
    }

    wr16(Sn_TX_WR(0), ptr);

    sockCmd(Sn_CR_SEND, rxcfg::cmdTimeoutMs);
    if (!waitReg(Sn_IR(0), Sn_IR_SENDOK, Sn_IR_SENDOK, rxcfg::txDoneTimeoutMs)) {
        /* Without link SEND does not complete: have the state poll look at the PHY in this
         * pass, so that the next frames are dropped at the door. */
        lastStatePoll_ = start - rxcfg::linkPollMs;
    }
    setSn_IR(0, (Sn_IR_SENDOK | Sn_IR_TIMEOUT));

#if ETH_PAD_SIZE
    pbuf_add_header(p, ETH_PAD_SIZE); /* reclaim the padding word */
#endif

cleanup:
    pbuf_free(p);
}

#else /* WIZNET_RXFIX */

void WizNetif::output(pbuf* p) {
    uint16_t txAvailable = 0;
    uint16_t ptr;

    if (down_) {
        goto cleanup;
    }

#if ETH_PAD_SIZE
    pbuf_remove_header(p, ETH_PAD_SIZE); /* drop the padding word */
#endif

    WAIT_TIMED(WIZNET_DEFAULT_TIMEOUT, (((txAvailable = getSn_TX_FSR(0)) < p->tot_len) && txAvailable != 0xffff));

    if (p->tot_len > txAvailable || txAvailable == 0xffff) {
        /* Drop packet */
        LOG(ERROR, "Dropping packet, not enough space in TX buffer %u", txAvailable);
        // FIXME: this should normally not happen, attempt to recover
        setSn_TX_WR(0, 0);
        setSn_CR(0, Sn_CR_SEND);
        if (getSn_TX_FSR(0) < p->tot_len) {
            down();
            up();
        }
        goto cleanup;
    }

#if HAL_PLATFORM_SPI_DMA_SOURCE_RAM_ONLY
    // For platforms that require the DMA source address to be in RAM (as opposed to in ROM/flash)
    // we need to copy the whole pbuf queue into a single PBUF_RAM
    {
        bool copyToRam = false;
        for (pbuf* q = p; q != nullptr; q = q->next) {
            if (pbuf_match_type(q, PBUF_ROM)) {
                copyToRam = true;
                break;
            }
        }
        if (copyToRam) {
            auto pRam = pbuf_clone(PBUF_RAW, PBUF_RAM, p);
            if (!pRam) {
                LOG_DEBUG(ERROR, "Dropping packet, cannot copy to RAM");
                goto cleanup;
            }
            pbuf_free(p);
            p = pRam;
        }
    }
#endif // HAL_PLATFORM_SPI_DMA_SOURCE_RAM_ONLY

    ptr = getSn_TX_WR(0);

    for (pbuf* q = p; q != nullptr; q = q->next) {
        uint32_t addr = ((uint32_t)ptr << 8) + (WIZCHIP_TXBUF_BLOCK(0) << 3);
        WIZCHIP_WRITE_BUF(addr, (uint8_t*)q->payload, q->len);
        ptr += q->len;
    }

    setSn_TX_WR(0, ptr);

    setSn_CR(0, Sn_CR_SEND);
    /* After W5500 accepts the command, the Sn_CR register is automatically cleared to 0x00. */
    WAIT_TIMED(WIZNET_DEFAULT_TIMEOUT, getSn_CR(0));
    WAIT_TIMED(WIZNET_DEFAULT_TIMEOUT, ((getSn_IR(0) & (Sn_IR_SENDOK | Sn_IR_TIMEOUT)) == 0));
    setSn_IR(0, (Sn_IR_SENDOK | Sn_IR_TIMEOUT));

#if ETH_PAD_SIZE
    pbuf_add_header(p, ETH_PAD_SIZE); /* reclaim the padding word */
#endif

cleanup:
    pbuf_free(p);
}

#endif /* WIZNET_RXFIX */

err_t WizNetif::linkOutputCb(netif* netif, pbuf* p) {
    WizNetif* self = static_cast<WizNetif*>(netif->state);

    return self->linkOutput(p);
}

void WizNetif::ifEventHandler(const if_event* ev) {
    if (ev->ev_type == IF_EVENT_STATE) {
        if (ev->ev_if_state->state) {
            up();
        } else {
            down();
        }
    }
}

void WizNetif::netifEventHandler(netif_nsc_reason_t reason, const netif_ext_callback_args_t* args) {
    /* Nothing to do here */
}

#if WIZNET_RXFIX

int WizNetif::request(if_req_driver_specific* req, size_t size) {
    if (req->type == IF_REQ_DRIVER_SPECIFIC_WIZNET_STATS && size >= offsetof(if_wiznet_stats, now_ms)) {
        /* Plain words, copied on the thread of the caller: a counter caught in the middle of
         * an update is off by one, which does no harm. The chip is not touched. */
        stats_.base.type = req->type;
        stats_.version = IF_WIZNET_STATS_VERSION;
        stats_.size = (uint16_t)std::min(size, sizeof(stats_));
        stats_.now_ms = HAL_Timer_Get_Milli_Seconds();
        memcpy(req, &stats_, stats_.size);
        return 0;
    }
    /* Anything else, and a stats request too short to hold a version: as the stock code */
    return WizNetifConfig::instance()->request(req, size);
}

#else /* WIZNET_RXFIX */

int WizNetif::request(if_req_driver_specific* req, size_t size) {
    return WizNetifConfig::instance()->request(req, size);
}

#endif /* WIZNET_RXFIX */
