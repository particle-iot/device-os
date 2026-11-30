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

#include "logging.h"
LOG_SOURCE_CATEGORY("ncp.client");

#undef LOG_COMPILE_TIME_LEVEL
#define LOG_COMPILE_TIME_LEVEL LOG_LEVEL_ALL

#include "csim_response.h"

#include "at_parser.h"
#include "at_command.h"
#include "at_response.h"
#include "check.h"
#include "system_error.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>

namespace particle {

namespace {

const char CSIM_PREFIX[] = "+CSIM:";

const size_t LOG_CHUNK_SIZE = 100;

class CsimCommandLine {
public:
    CsimCommandLine(const char* apdu, size_t apduSize) :
            apdu_(apdu),
            hexSize_(apduSize * 2) {
        prefixSize_ = std::snprintf(prefix_, sizeof(prefix_), "AT+CSIM=%u,\"", (unsigned)hexSize_);
    }

    size_t size() const {
        return prefixSize_ + hexSize_ + 1; // Closing quote
    }

    char at(size_t i) const {
        static const char alpha[] = "0123456789abcdef";
        if (i < prefixSize_) {
            return prefix_[i];
        }
        i -= prefixSize_;
        if (i < hexSize_) {
            const auto b = (uint8_t)apdu_[i / 2];
            return alpha[(i % 2) ? (b & 0x0f) : (b >> 4)];
        }
        return '"';
    }

private:
    const char* apdu_;
    size_t hexSize_;
    char prefix_[24];
    size_t prefixSize_;
};

void logLine(unsigned lineNum, const char* str, size_t len) {
    size_t offs = 0;
    do {
        const size_t n = std::min(len - offs, LOG_CHUNK_SIZE);
        LOG(TRACE, "CSIM <%u @%u: %.*s", lineNum, (unsigned)offs, (int)n, str + offs);
        offs += n;
    } while (offs < len);
}

void logCommand(const CsimCommandLine& cmd) {
    char chunk[LOG_CHUNK_SIZE];
    size_t offs = 0;
    do {
        const size_t n = std::min(cmd.size() - offs, LOG_CHUNK_SIZE);
        for (size_t i = 0; i < n; ++i) {
            chunk[i] = cmd.at(offs + i);
        }
        LOG(TRACE, "CSIM > @%u: %.*s", (unsigned)offs, (int)n, chunk);
        offs += n;
    } while (offs < cmd.size());
}

int parseCsimLine(char* line, const char** hex, size_t* hexSize) {
    int respHexSize = 0;
    int r = std::sscanf(line, "+CSIM: %d", &respHexSize);
    if (r != 1 || respHexSize < 0) {
        return SYSTEM_ERROR_BAD_DATA;
    }
    auto respHex = std::strchr(line, '"');
    if (!respHex) {
        return SYSTEM_ERROR_BAD_DATA;
    }
    ++respHex;
    auto s = std::strchr(respHex, '"');
    if (!s || s - respHex != respHexSize) {
        return SYSTEM_ERROR_BAD_DATA;
    }
    *hex = respHex;
    *hexSize = respHexSize;
    return 0;
}

// Reads the response with the parser's echo handling disabled. The modem still echoes the command,
// but nothing here depends on the echo: every line before "+CSIM:" is skipped. The BG95 breaks the
// echo of a long command into pieces (on 128-byte boundaries), and bytes of it can be lost on the
// UART, which the modem doesn't let us throttle in CMUX mode. Neither affects the response.
//
// Matching the echo would only prove that the response isn't left over from an earlier command that
// timed out. The caller has to rule that out instead: after a timeout or any other error that leaves
// the final result code unread, it must resynchronize with a command that does match its echo (the
// Quectel NCP client sends a plain AT, see QuectelNcpClient::checkParser()). The modem answers
// commands in order, so anything late arrives before that command's echo and is skipped there.
//
// URCs are dispatched by the parser and never get here.
int readCsimResponse(AtResponse& resp, char* buf, size_t bufSize, const char** hex, size_t* hexSize) {
    unsigned lineNum = 0;
    bool found = false;
    int error = 0;
    while (resp.hasNextLine()) {
        // Keep the +CSIM line in buf once it's been found
        char extra[32];
        const auto line = found ? extra : buf;
        const size_t lineBufSize = found ? sizeof(extra) : bufSize;
        // Not using AtResponse::scanf() as it may allocate memory dynamically
        const size_t n = CHECK(resp.readLine(line, lineBufSize));
        logLine(++lineNum, line, n);
        if (found) {
            LOG(WARN, "Ignoring unexpected line after AT+CSIM response");
            continue;
        }
        if (std::strncmp(line, CSIM_PREFIX, sizeof(CSIM_PREFIX) - 1) != 0) {
            // The command echo, in one or more pieces, or a line nobody registered a handler for
            continue;
        }
        found = true;
        if (n + 1 >= bufSize) {
            LOG(ERROR, "AT+CSIM response is too long");
            error = SYSTEM_ERROR_BAD_DATA;
        }
    }
    CHECK(resp.error()); // hasNextLine() returns false on errors as well
    const int r = CHECK(resp.readResult());
    if (r != AtResponse::OK) {
        return SYSTEM_ERROR_AT_NOT_OK;
    }
    if (error) {
        return error;
    }
    if (!found) {
        LOG(ERROR, "No +CSIM line in AT+CSIM response");
        return SYSTEM_ERROR_BAD_DATA;
    }
    return parseCsimLine(buf, hex, hexSize);
}

} // unnamed

int sendCsimCommand(AtParser& parser, const char* apdu, size_t apduSize, unsigned timeout, char* buf,
        size_t bufSize, const char** hex, size_t* hexSize) {
    const CsimCommandLine cmdLine(apdu, apduSize);
    if (cmdLine.size() + 1 > bufSize) {
        return SYSTEM_ERROR_TOO_LARGE;
    }
    // Build the whole command up front and send it in one write. Separate writes go out as separate
    // mux frames and the modem sometimes drops the echo of the first one.
    for (size_t i = 0; i < cmdLine.size(); ++i) {
        buf[i] = cmdLine.at(i);
    }
    buf[cmdLine.size()] = '\0';
    logCommand(cmdLine);

    const bool echoEnabled = parser.config().echoEnabled();
    parser.echoEnabled(false);
    auto cmd = parser.command();
    parser.echoEnabled(echoEnabled);

    cmd.timeout(timeout);
    cmd.print(buf);
    auto resp = cmd.send();
    return readCsimResponse(resp, buf, bufSize, hex, hexSize);
}

} // particle
