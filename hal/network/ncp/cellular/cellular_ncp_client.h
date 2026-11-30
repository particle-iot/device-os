/*
 * Copyright (c) 2019 Particle Industries, Inc.  All rights reserved.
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

#include "platforms.h"
#if PLATFORM_ID != PLATFORM_GCC
#include "ncp_client.h"
#include "cellular_network_manager.h"
#include "cellular_hal_cellular_global_identity.h"
#include "cellular_registration_backoff.h"
#include "timer_hal.h"
#include "underlying_type.h"
#include "system_error.h"
#include <cstring>
#endif // PLATFORM_ID != PLATFORM_GCC

namespace particle {

#if PLATFORM_ID != PLATFORM_GCC

const size_t MAX_APDU_COMMAND_SIZE = 261; // 4 (header) + 1 (Lc) + 255 (data) + 1 (Le)
const size_t MAX_APDU_RESPONSE_SIZE = 258; // 256 (data) + 2 (status)

// XXX: Set to a higher value than MAX_APDU_COMMAND_SIZE or MAX_APDU_RESPONSE_SIZE to work around
// EG916Q incorrectly returning too large responses
const size_t APDU_BUFFER_SIZE = 400;

static_assert(APDU_BUFFER_SIZE >= MAX_APDU_COMMAND_SIZE && APDU_BUFFER_SIZE >= MAX_APDU_RESPONSE_SIZE);

// Valid ICCIDs are 19 or 20 digits
const size_t ICCID_MAX_LENGTH = 20;

// Some SIMs carry a 20th padding digit of 'F' that the modem does not always strip itself.
// Every getIccid() implementation runs this, so callers always see the digits alone.
inline void stripIccidPadding(char* iccid) {
    const size_t len = strnlen(iccid, ICCID_MAX_LENGTH + 1);
    if (len == ICCID_MAX_LENGTH && (iccid[len - 1] == 'F' || iccid[len - 1] == 'f')) {
        iccid[len - 1] = '\0';
    }
}

struct CellularNcpEvent: NcpEvent {
    enum Type {
        AUTH = CUSTOM_EVENT_TYPE_BASE
    };
};

struct CellularNcpAuthEvent: CellularNcpEvent {
    const char* user;
    const char* password;
};

class CellularNcpClientConfig: public NcpClientConfig {
public:
    CellularNcpClientConfig();

    CellularNcpClientConfig& simType(SimType type);
    SimType simType() const;

    CellularNcpClientConfig& ncpIdentifier(PlatformNCPIdentifier ident);
    PlatformNCPIdentifier ncpIdentifier() const;

private:
    SimType simType_;
    PlatformNCPIdentifier ident_;
};

enum class UbloxSaraUmnoprof {
    NONE             = -1,
    SW_DEFAULT       = 0,
    SIM_SELECT       = 1,
    ATT              = 2,
    VERIZON          = 3,
    TELSTRA          = 4,
    TMOBILE          = 5,
    CHINA_TELECOM    = 6,
    SPRINT           = 8,
    VODAFONE         = 19,
    TELUS            = 21,
    DEUTSCHE_TELEKOM = 31,
    STANDARD_GLOBAL  = 90,
    STANDARD_EUROPE  = 100,
};
#endif // PLATFORM_ID != PLATFORM_GCC

enum class CellularAccessTechnology {
    NONE = -1,
    GSM = 0,
    GSM_COMPACT = 1,
    UTRAN = 2,
    GSM_EDGE = 3,
    UTRAN_HSDPA = 4,
    UTRAN_HSUPA = 5,
    UTRAN_HSDPA_HSUPA = 6,
    LTE = 7,
    LTE_CAT_M1 = 8,
    LTE_NB_IOT = 9
};

#if PLATFORM_ID != PLATFORM_GCC
enum class CellularPowerSavingValue {
    NONE = -1,
    UPSV_DISABLED = 0,
    UPSV_ENABLED_TIMER = 1,
    UPSV_ENABLED_RTS = 2,
    UPSV_ENABLED_DTR = 3,
};

enum class CellularOperationMode {
    NONE = -1,
    PS_ONLY = 0,
    CS_PS_MODE = 2,
};

PARTICLE_DEFINE_ENUM_COMPARISON_OPERATORS(CellularOperationMode);

enum class CellularFunctionality {
    NONE = -1,
    MINIMUM = 0,
    FULL = 1,
    AIRPLANE = 4,
    FAST_SHUTDOWN = 10,
    RESET_NO_SIM = 15,
    RESET_WITH_SIM = 16,
    MINIMUM_NO_SIM = 19,
};

PARTICLE_DEFINE_ENUM_COMPARISON_OPERATORS(CellularFunctionality);

enum class CellularPolicymanServiceMode {
    NONE = -1,
    NO_SERVICE = 0,
    FULL_SERVICE = 2,
};

enum class CellularStrengthUnits {
    NONE = 0,
    RXLEV = 1,
    RSCP = 2,
    RSRP = 3
};

enum class CellularQualityUnits {
    NONE = 0,
    RXQUAL = 1,
    ECN0 = 2,
    RSRQ = 3,
    MEAN_BEP = 4
};

class CellularSignalQuality {
public:
    CellularSignalQuality() = default;

    CellularSignalQuality& accessTechnology(const CellularAccessTechnology& act);
    CellularAccessTechnology accessTechnology() const;

    CellularSignalQuality& strength(int val);
    int strength() const;

    CellularStrengthUnits strengthUnits() const;

    CellularSignalQuality& quality(int val);
    int quality() const;

    CellularSignalQuality& qualityUnits(const CellularQualityUnits& units);
    CellularQualityUnits qualityUnits() const;

private:
    CellularAccessTechnology act_ = CellularAccessTechnology::NONE;
    int strength_ = -1;
    int quality_ = -1;
    CellularQualityUnits qunits_ = CellularQualityUnits::NONE;
};

class CellularNcpClient: public NcpClient {
public:
    virtual int connect(const CellularNetworkConfig& conf) = 0;
    virtual int getCellularGlobalIdentity(CellularGlobalIdentity* cgi) = 0;
    virtual int getIccid(char* buf, size_t size) = 0;
    virtual int getImei(char* buf, size_t size) = 0;
    virtual int getSignalQuality(CellularSignalQuality* qual) = 0;
    virtual int setRegistrationTimeout(unsigned timeout) = 0;
    virtual int resetRegistrationBackoff() = 0;
    virtual int getRegistrationBackoffState(unsigned* stage, system_tick_t* cooldownRemaining,
            bool* inCooldown) = 0;
    virtual int setRegistrationBackoffSchedule(const CellularRegistrationBackoff::Config& conf) = 0;
    virtual int getTxDelayInDataChannel() = 0;
    virtual int enterDataMode() = 0;
    virtual int getMtu() = 0;
    virtual int urcs(bool enable) = 0;
    virtual int startNcpFwUpdate(bool update) = 0;
    virtual int dataModeError(int error) = 0;

    /**
     * Send a command APDU to the UICC.
     *
     * @param cmd Command APDU.
     * @param cmd_size Size of the command APDU.
     * @param resp Buffer for storing the response APDU.
     * @param[in,out] resp_size **in:** Size of the response buffer.
     *        **out:** Number of bytes written to the response buffer.
     * @param autoClose If `true`, sending a command to open a new logical channel on the UICC will
     *        close the existing channel (if any), provided that the existing channel was also opened
     *        with `autoClose=true`. Additionally, a channel opened with `autoClose=true` will be
     *        automatically closed after an inactivity timeout of 5 minutes.
     * @return 0 on success, otherwise an error code defined by `system_error_t`.
     */
    virtual int sendApdu(const char* cmd, size_t cmdSize, char* resp, size_t& respSize, bool autoClose = false) = 0;

    virtual bool isApduChannelOpen() const {
        return false;
    }

    /**
     * Ask the modem to stop using the network for a while (radio off, SIM powered, no registration),
     * e.g. while a profile is loaded into the eUICC, which a modem busy registering can stall.
     *
     * @param idle `true` to enter the idle state, `false` to leave it and register again.
     * @return 0 on success, otherwise an error code defined by `system_error_t`.
     */
    virtual int requestIdle(bool idle) {
        return SYSTEM_ERROR_NOT_SUPPORTED;
    }
};

inline CellularNcpClientConfig::CellularNcpClientConfig() :
        simType_(SimType::INTERNAL),
        ident_(PLATFORM_NCP_UNKNOWN) {
}

inline CellularNcpClientConfig& CellularNcpClientConfig::simType(SimType type) {
    simType_ = type;
    return *this;
}

inline SimType CellularNcpClientConfig::simType() const {
    return simType_;
}


inline CellularNcpClientConfig& CellularNcpClientConfig::ncpIdentifier(PlatformNCPIdentifier ident) {
    ident_ = ident;
    return *this;
}

inline PlatformNCPIdentifier CellularNcpClientConfig::ncpIdentifier() const {
    return ident_;
}

// CellularSignalQuality

inline CellularSignalQuality& CellularSignalQuality::accessTechnology(const CellularAccessTechnology& act) {
    act_ = act;
    return *this;
}

inline CellularAccessTechnology CellularSignalQuality::accessTechnology() const {
    return act_;
}

inline CellularSignalQuality& CellularSignalQuality::strength(int val) {
    strength_ = val;
    return *this;
}

inline int CellularSignalQuality::strength() const {
    return strength_;
}

inline CellularStrengthUnits CellularSignalQuality::strengthUnits() const {
    switch (act_) {
        case CellularAccessTechnology::GSM:
        case CellularAccessTechnology::GSM_COMPACT:
        case CellularAccessTechnology::GSM_EDGE: {
            return CellularStrengthUnits::RXLEV;
        }
        case CellularAccessTechnology::UTRAN:
        case CellularAccessTechnology::UTRAN_HSDPA:
        case CellularAccessTechnology::UTRAN_HSUPA:
        case CellularAccessTechnology::UTRAN_HSDPA_HSUPA: {
            return CellularStrengthUnits::RSCP;
        }
        case CellularAccessTechnology::LTE:
        case CellularAccessTechnology::LTE_CAT_M1:
        case CellularAccessTechnology::LTE_NB_IOT: {
            return CellularStrengthUnits::RSRP;
        }
        default: {
            return CellularStrengthUnits::NONE;
        }
    }
}

inline CellularSignalQuality& CellularSignalQuality::quality(int val) {
    quality_ = val;
    return *this;
}

inline int CellularSignalQuality::quality() const {
    return quality_;
}

inline CellularSignalQuality& CellularSignalQuality::qualityUnits(const CellularQualityUnits& units) {
    qunits_ = units;
    return *this;
}

inline CellularQualityUnits CellularSignalQuality::qualityUnits() const {
    if (qunits_ != CellularQualityUnits::NONE) {
        return qunits_;
    }
    switch (act_) {
        case CellularAccessTechnology::GSM:
        case CellularAccessTechnology::GSM_COMPACT:
        case CellularAccessTechnology::GSM_EDGE: {
            return CellularQualityUnits::RXQUAL;
        }
        case CellularAccessTechnology::UTRAN:
        case CellularAccessTechnology::UTRAN_HSDPA:
        case CellularAccessTechnology::UTRAN_HSUPA:
        case CellularAccessTechnology::UTRAN_HSDPA_HSUPA: {
            return CellularQualityUnits::ECN0;
        }
        case CellularAccessTechnology::LTE:
        case CellularAccessTechnology::LTE_CAT_M1:
        case CellularAccessTechnology::LTE_NB_IOT: {
            return CellularQualityUnits::RSRQ;
        }
        default: {
            return CellularQualityUnits::NONE;
        }
    }
}

#endif // PLATFORM_ID != PLATFORM_GCC

} // particle
