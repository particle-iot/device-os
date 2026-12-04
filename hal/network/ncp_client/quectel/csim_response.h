/*
 * Copyright (c) 2026 Particle Industries, Inc.  All rights reserved.
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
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

#include <cstddef>

namespace particle {

class AtParser;

// Sends an APDU to the SIM with AT+CSIM and reads the response, up to and including the final
// result code.
//
// buf is scratch space for the command line and the response lines. It must hold the whole
// command, i.e. at least apduSize * 2 + 20 characters, and the whole "+CSIM: <len>,"<hex>"" line.
// On success, hex points into buf at the response APDU (hex encoded, status word included) and
// hexSize is its length in characters.
//
// The modem's echo of the command is skipped, whatever shape it arrives in. That means a response
// left over from an earlier command that timed out would be taken for this one, so the caller must
// not send AT+CSIM while one may still arrive: after a timeout or any other error that leaves the
// final result code unread, resynchronize first with a command whose echo the parser matches, such
// as a plain AT.
//
// Returns 0 on success, SYSTEM_ERROR_AT_NOT_OK if the final result code is not OK,
// SYSTEM_ERROR_BAD_DATA if the response is malformed, or another negative error code if the
// command could not be sent or the parser failed.
int sendCsimCommand(AtParser& parser, const char* apdu, size_t apduSize, unsigned timeout, char* buf,
        size_t bufSize, const char** hex, size_t* hexSize);

} // particle
