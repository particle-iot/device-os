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

#ifndef LWIP_WIZNET_IF_H
#define LWIP_WIZNET_IF_H

#include "basenetif.h"
#include "interrupts_hal.h"
#include "spi_hal.h"
#include "concurrent_hal.h"
#include <atomic>
#include <lwip/netif.h>
#include <lwip/pbuf.h>
#include <memory>
#include "spi_lock.h"
#include "wiznetif_config.h"

/* W5500 receive-path recovery: everything it adds is compiled only when the build passes
 * WIZNET_RXFIX=1. Without it this file and wiznetif.cpp compile as before. */
#ifndef WIZNET_RXFIX
#define WIZNET_RXFIX 0
#endif /* WIZNET_RXFIX */

#if WIZNET_RXFIX
#include "wiznet_rxlogic.h"
#endif /* WIZNET_RXFIX */

#ifdef __cplusplus

namespace particle { namespace net {

class WizNetif : public BaseNetif {
public:
    WizNetif() = delete;
    WizNetif(hal_spi_interface_t spi, const uint8_t mac[6]);
    virtual ~WizNetif();

    virtual int powerUp() override;
    virtual int powerDown() override;

    virtual int getPowerState(if_power_state_t* state) const override;
    virtual int getNcpState(unsigned int* state) const override;
    bool isPresent(bool retry = false);

    static WizNetif* instance() {
        return instance_;
    }

    int request(if_req_driver_specific* req, size_t size) override;

    int init(const WizNetifConfigData& conf);

protected:
    virtual void ifEventHandler(const if_event* ev) override;
    virtual void netifEventHandler(netif_nsc_reason_t reason, const netif_ext_callback_args_t* args) override;

private:
    /* LwIP netif init callback */
    static err_t initCb(netif *netif);
    err_t initInterface();

    void hwReset();
    void swReset();

    static void interruptCb(void* arg);
    static void loop(void* arg);

    int up();
    int down();

    int openRaw();
    int closeRaw();

    void pollState();
    int input();
    void output(pbuf* p);
    /* LwIP netif linkoutput callback */
    static err_t linkOutputCb(netif* netif, pbuf* p);
    err_t linkOutput(pbuf* p);

    void notifyPowerState(if_power_state_t state);

#if WIZNET_RXFIX
    /* Receive path with checked reads, recovery in place, link flag owned by pollState() */
    void spiXfer(const uint8_t* tx, uint8_t* rx, size_t len);
    bool waitReg(uint32_t addrSel, uint8_t mask, uint8_t value, system_tick_t timeoutMs);
    bool sockCmd(uint8_t cmd, system_tick_t timeoutMs);
    void sockClose(system_tick_t timeoutMs);
    int sockOpen(system_tick_t timeoutMs);
    void chipSetup();
    void reinitChip(bool hw);
    void chipFault(uint8_t cause, wizrx::Tier minTier, uint16_t hdr, uint16_t rsr, uint16_t rd);
    bool rxPointers(uint16_t& rsr, uint16_t& rd);
    void rxRead(uint16_t ptr, uint8_t* buf, uint16_t len);
#endif /* WIZNET_RXFIX */

private:
    hal_spi_interface_t spi_;
    hal_pin_t cs_ = PIN_INVALID;
    hal_pin_t reset_ = PIN_INVALID;
    hal_pin_t interrupt_ = PIN_INVALID;

    std::atomic<if_power_state_t> pwrState_;

    os_thread_t thread_ = nullptr;
    os_queue_t queue_ = nullptr;
    os_semaphore_t spiSem_ = nullptr;

    std::atomic_bool exit_;
    std::atomic_bool inRecv_;
    std::atomic_bool down_;

    system_tick_t lastStatePoll_ = 0;

    /* FIXME: Wiznet callbacks do not have any kind of state arguments :( */
    static WizNetif* instance_;

    std::unique_ptr<char[]> hostname_;
    SpiConfigurationLock spiLock_;

#if WIZNET_RXFIX
    /* State of the driver thread. The last known good Sn_MR of socket 0, which is written at
     * every OPEN, is kept in stats_.sock_mr. */
    uint8_t sockMrSeen_ = 0;            /* Sn_MR at the previous state poll */
    uint8_t phyCfg_ = 0;                /* PHYCFGR as last read with link */
    uint8_t rxRegBad_ = 0;              /* passes in a row with unusable Sn_RX_RSR or Sn_RX_RD */
    bool sockBad_ = false;              /* the previous state poll found the socket not open */
    bool rxRdValid_ = false;
    uint16_t rxRd_ = 0;                 /* Sn_RX_RD as last written by the driver */
    system_tick_t lastFaultLog_ = 0;
    wizrx::Escalation esc_ = {};
    wizrx::LinkFilter link_ = {};
    std::atomic_bool phyLink_{false};   /* PHYCFGR link bit as last read */
    if_wiznet_stats stats_ = {};        /* counters: also touched by whichever thread runs an SPI transfer */
#endif /* WIZNET_RXFIX */
};

} } // namespace particle::net

#endif /* __cplusplus */

#ifdef __cplusplus
extern "C" {
#endif /* __cplusplus */

#ifdef __cplusplus
}
#endif /* __cplusplus */

#endif /* LWIP_WIZNET_IF_H */
