/*
 ******************************************************************************
  Copyright (c) 2015 Particle Industries, Inc.  All rights reserved.

  This library is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License as published by the Free Software Foundation, either
  version 3 of the License, or (at your option) any later version.

  This library is distributed in the hope that it will be useful,
  but WITHOUT ANY WARRANTY; without even the implied warranty of
  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
  Lesser General Public License for more details.

  You should have received a copy of the GNU Lesser General Public
  License along with this library; if not, see <http://www.gnu.org/licenses/>.
  ******************************************************************************
 */

#ifndef CELLULAR_HAL_H
#define	CELLULAR_HAL_H

#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "net_hal.h"
#include "inet_hal.h"
#include "system_tick_hal.h"
#include "cellular_hal_constants.h"
#include "cellular_hal_utilities.h"
#include "cellular_hal_cellular_global_identity.h"
#include "cellular_sig_perc_mapping.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct MDM_BandSelect MDM_BandSelect;

typedef enum SimType {
    INVALID_SIM = 0,
    INTERNAL_SIM = 1,
    EXTERNAL_SIM = 2
} SimType;

/**
 * Power on and initialize the cellular module,
 * if USART3 not initialized, will be done on first call.
 */
cellular_result_t  cellular_on(void* reserved);

cellular_result_t  cellular_init(void* reserved);

/**
 * Power off the cellular module.
 */
cellular_result_t  cellular_off(void* reserved);

/**
 * Check if the cellular module is powered.
 */
bool cellular_powered(void* reserved);

cellular_result_t cellular_urcs(bool enable, void* reserved);

/**
 * Wait for the cellular module to register on the GSM network.
 */
cellular_result_t  cellular_register(void* reserved);

/**
 * Activate the PDP context
 */
cellular_result_t  cellular_pdp_activate(CellularCredentials* connect, void* reserved);

/**
 * Deactivate the PDP context
 */
cellular_result_t  cellular_pdp_deactivate(void* reserved);

/**
 * Perform a GPRS attach.
 */
cellular_result_t  cellular_gprs_attach(CellularCredentials* connect, void* reserved);

/**
 * Perform a GPRS detach.
 */
cellular_result_t  cellular_gprs_detach(void* reserved);

/**
 * Register in the network and establish a PSD connection.
 */
cellular_result_t cellular_connect(void* reserved);

/**
 * Close the PSD connection.
 */
cellular_result_t cellular_disconnect(void* reserved);

/**
 * Fetch the ip configuration.
 */
cellular_result_t  cellular_fetch_ipconfig(CellularConfig* config, void* reserved);

/**
 * Retrieve cellular module info, must be initialized first.
 */
cellular_result_t cellular_device_info(CellularDevice* device, void* reserved);

/**
 * Set cellular connection parameters
 */
cellular_result_t cellular_credentials_set(const char* apn, const char* username, const char* password, void* reserved);

/**
 * Get cellular connection parameters
 */
CellularCredentials* cellular_credentials_get(void* reserved);

/**
 * Set cellular connection parameters to defaults.
 */
cellular_result_t cellular_credentials_clear(void* reserved);

/**
 * @brief Retrieve Cellular Global Identity (CGI)
 *
 * If a cell phone is connected to a GSM network then the position of that particular cell phone can
 * be determined using CGI of the cell which is covering that cell phone. A more specific
 * application of the CGI is to roughly determine a mobile phone's geographical position.
 *
 * @param[in,out] cgi An allocated struct with both the \c size and \c version members specified
 * (contents will be overwritten)
 * @param[in] reserved Reserved for future use (defaulted to `NULL`)
 *
 * @returns \c cellular_result_t code
 * @retval SYSTEM_ERROR_NONE
 * @retval SYSTEM_ERROR_AT_NOT_OK
 * @retval SYSTEM_ERROR_AT_RESPONSE_UNEXPECTED Cannot parse the value returned from AT command
 * @retval SYSTEM_ERROR_BAD_DATA The resulting values are invalid
 * @retval SYSTER_ERROR_INVALID_ARGUMENT
 * @retval SYSTEM_ERROR_INVALID_STATE The device is disconnected
 * @retval SYSTER_ERROR_UNKNOWN
 */
cellular_result_t cellular_global_identity(CellularGlobalIdentity* cgi, void* reserved = NULL);

bool cellular_sim_ready(void* reserved);

/**
 * Change the timeout a SIM has to register on the cellular network before the modem is reset
 *
 * @param timeout: registration timeout in milliseconds. Minimum value is 5 minutes
 */
cellular_result_t cellular_registration_timeout_set(system_tick_t timeout, void* reserved);

// Must agree with CellularRegistrationBackoff::INTERVAL_COUNT
#define CELLULAR_BACKOFF_INTERVAL_COUNT (3)

#if !defined(PARTICLE_USER_MODULE) || defined(PARTICLE_USE_UNSTABLE_API)
typedef struct cellular_backoff_state_t {
    uint16_t size;
    uint16_t reserved;
    uint32_t stage;                   // 1 based, 1 means nothing has failed yet
    uint32_t cooldown_remaining_ms;   // 0 when not in a cooldown
    uint8_t in_cooldown;
    uint8_t reserved1[3];
} cellular_backoff_state_t;

/**
 * Read the current registration backoff stage and cooldown
 *
 * @param state: filled in with the current backoff state
 */
cellular_result_t cellular_registration_backoff_state(cellular_backoff_state_t* state, void* reserved);

/**
 * Abandon any registration backoff and start trying to register again now
 */
cellular_result_t cellular_registration_backoff_reset(void* reserved);

typedef struct cellular_backoff_schedule_t {
    uint16_t size;
    uint16_t reserved;
    uint32_t active_window_ms;   // must match the registration timeout
    uint32_t first_stages;       // stages that run at today's cadence with no cooldown
    uint32_t intervals_ms[CELLULAR_BACKOFF_INTERVAL_COUNT]; // last one repeats forever
    uint32_t heartbeat_ms;       // how often the cooldown logs that it is still alive
} cellular_backoff_schedule_t;

/**
 * Replace the registration backoff schedule, for tests
 *
 * @param schedule: the schedule to apply, or NULL to restore the defaults. Restoring also puts the
 *                  registration timeout back.
 */
cellular_result_t cellular_registration_backoff_set_schedule(const cellular_backoff_schedule_t* schedule, void* reserved);
#endif // !defined(PARTICLE_USER_MODULE) || defined(PARTICLE_USE_UNSTABLE_API)

/**
 * Attempts to stop/resume the cellular modem from performing AT operations.
 * Called from another thread or ISR context.
 *
 * @param cancel: true to cancel AT operations, false will resume AT operations.
 *        calledFromISR: true if called from ISR, false if called from main system thread.
 *        reserved: pass NULL. Allows future expansion.
 */
void cellular_cancel(bool cancel, bool calledFromISR, void* reserved);

/**
 * Retrieve cellular signal strength info
 */
cellular_result_t cellular_signal(void* deprecated, cellular_signal_t* reserved);

/**
 * Send an AT command and wait for response, optionally specify a callback function to parse the results
 */
cellular_result_t cellular_command(_CALLBACKPTR_MDM cb, void* param,
                         system_tick_t timeout_ms, const char* format, ...);

/**
 * Set cellular data usage info
 */
cellular_result_t cellular_data_usage_set(CellularDataHal* data, void* reserved);

/**
 * Get cellular data usage info
 */
cellular_result_t cellular_data_usage_get(CellularDataHal* data, void* reserved);

/**
 * Set the SMS received callback handler
 */
cellular_result_t cellular_sms_received_handler_set(_CELLULAR_SMS_CB_MDM cb, void* data, void* reserved);

/**
 * Implementation of the USART3 IRQ handler exported via dynalib interface
 */
void HAL_USART3_Handler_Impl(void* reserved);

/**
 * Pauses cellular modem serial communication
 */
cellular_result_t cellular_pause(void* reserved);

/**
 * Resumes cellular modem serial communication
 */
cellular_result_t cellular_resume(void* reserved);

/**
 * Set the cellular network provider based on the ICCID and/or IMSI of the SIM card inserted
 */
cellular_result_t cellular_sim_to_network_provider(void* reserved);

/**
 * Function for getting the cellular network provider data currently set
 */
CellularNetProvData cellular_network_provider_data_get(void* reserved);

/**
 * Acquires the modem lock.
 */
int cellular_lock(void* reserved);

/**
 * Releases the modem lock.
 */
void cellular_unlock(void* reserved);

/**
 * Sets the power mode used, bound to 0-3.
 *
 * mode is volatile and will default to 1 on system reset/boot.
 */
void cellular_set_power_mode(int mode, void* reserved);

/**
 * Set cellular band select
 */
cellular_result_t cellular_band_select_set(MDM_BandSelect* bands, void* reserved);

/**
 * Get cellular band select
 */
cellular_result_t cellular_band_select_get(MDM_BandSelect* bands, void* reserved);

/**
 * Get cellular band available
 */
cellular_result_t cellular_band_available_get(MDM_BandSelect* bands, void* reserved);

/**
 * Set active SIM card.
 */
cellular_result_t cellular_set_active_sim(int sim_type, void* reserved);

/**
 * Get active SIM card.
 */
cellular_result_t cellular_get_active_sim(int* sim_type, void* reserved);

/**
 * Run background tasks
 */
cellular_result_t cellular_process(void* reserved, void* reserved1);

/**
 * Start NCP FW Update
 */
int cellular_start_ncp_firmware_update(bool update = false, void* reserved = NULL);

/**
 * Send a command APDU to the UICC.
 *
 * @param cmd Command APDU.
 * @param cmd_size Size of the command APDU.
 * @param resp Buffer for storing the response APDU.
 * @param[in,out] resp_size **in:** Size of the response buffer.
 *        **out:** Number of bytes written to the response buffer.
 * @param reserved Reserved argument. Must be set to `NULL`.
 * @return 0 on success, otherwise an error code defined by `system_error_t`.
 */
int cellular_send_apdu(const char* cmd, size_t cmd_size, char* resp, size_t* resp_size, void* reserved);

#if !defined(PARTICLE_USER_MODULE) || defined(PARTICLE_USE_UNSTABLE_API)
// Exported through dynalib but unstable, it reports an internal NCP connection state
/**
 * Check whether the modem is parked in the idle state, powered and reachable but deliberately not
 * registering because the eUICC reports no enabled profile.
 *
 * Only meaningful once a connection has been requested. Before that the client reports itself as
 * disconnected, which is what keeps the network interface from tearing it down.
 *
 * @param reserved Reserved argument. Must be set to `NULL`.
 * @return 1 if idle, 0 if not, otherwise an error code defined by `system_error_t`.
 */
int cellular_is_idle(void* reserved);

/**
 * Hold the modem in the idle state, radio off with the SIM powered and no registration, or release
 * it. Meant for loading a profile into the eUICC: a modem that searches or registers at the same
 * time has been seen to stall the APDUs for good. Any data connection over cellular goes down while
 * idle. Does nothing if the modem is idle or in a registration backoff already.
 *
 * @param idle 1 to enter the idle state, 0 to leave it.
 * @param reserved Reserved argument. Must be set to `NULL`.
 * @return 0 on success, otherwise an error code defined by `system_error_t`.
 */
int cellular_request_idle(int idle, void* reserved);
#endif // !defined(PARTICLE_USER_MODULE) || defined(PARTICLE_USE_UNSTABLE_API)

#ifdef __cplusplus
}
#endif

#endif	/* CELLULAR_HAL_H */
