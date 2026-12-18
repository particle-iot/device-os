#define CATCH_CONFIG_MAIN

#include "csim_response.h"

#include "at_parser.h"
#include "at_response.h"
#include "stream.h"
#include "system_error.h"
#include "timer_hal.h"

#include <catch2/catch.hpp>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <string>

extern "C" system_tick_t HAL_Timer_Get_Milli_Seconds() {
    using namespace std::chrono;
    static const auto start = steady_clock::now();
    return duration_cast<milliseconds>(steady_clock::now() - start).count();
}

namespace {

using namespace particle;

// A modem whose output is scripted up front. Everything the parser writes is captured, and reads
// return the scripted bytes, at most maxRead at a time if maxRead is set. Once the script runs out,
// waiting for data times out immediately.
class FakeModemStream: public Stream {
public:
    explicit FakeModemStream(std::string rx, size_t maxRead = 0) :
            rx_(std::move(rx)),
            pos_(0),
            maxRead_(maxRead) {
    }

    int read(char* data, size_t size) override {
        size = std::min(size, rx_.size() - pos_);
        if (maxRead_ > 0) {
            size = std::min(size, maxRead_);
        }
        std::memcpy(data, rx_.data() + pos_, size);
        pos_ += size;
        return size;
    }

    int peek(char* data, size_t size) override {
        size = std::min(size, rx_.size() - pos_);
        std::memcpy(data, rx_.data() + pos_, size);
        return size;
    }

    int skip(size_t size) override {
        size = std::min(size, rx_.size() - pos_);
        pos_ += size;
        return size;
    }

    int availForRead() override {
        return rx_.size() - pos_;
    }

    int write(const char* data, size_t size) override {
        tx_.append(data, size);
        return size;
    }

    int flush() override {
        return 0;
    }

    int availForWrite() override {
        return 4096;
    }

    int waitEvent(unsigned flags, unsigned timeout) override {
        if ((flags & WRITABLE)) {
            return WRITABLE;
        }
        if ((flags & READABLE) && pos_ < rx_.size()) {
            return READABLE;
        }
        return SYSTEM_ERROR_TIMEOUT;
    }

    // More modem output, e.g. what arrives after a command has already timed out
    void append(const std::string& rx) {
        rx_ += rx;
    }

    const std::string& written() const {
        return tx_;
    }

private:
    std::string rx_;
    std::string tx_;
    size_t pos_;
    size_t maxRead_;
};

// STORE_DATA block from a failed profile download on an M-SoM (APDU[173] in the LPA log)
const std::string STORE_DATA_HEX =
        "81e21101ff2e748b751d2fd42aa871aaec6b466914e1b6fd0b82ee3eafde36fbff537c297190857934fce4d101"
        "6f838abdc45d6e01151a15cd1b19d3ad942b609612ccae0fc3134589eb4b8a8bcc758c325405f3a9994a656799"
        "514e94a9778ae34bdf481717803c3111bc97ed702d578c16636f99a2669f00c1f1d874be7e44e17e893b2f06d6"
        "e7c0e9a2d726f008751982596a4fa23bf97808d747c9eddc9b88a11812b2064ee66b84196d79f90309ce2ee7d5"
        "ff312e7bb0716541de853d0e1eb09fdda9663fe1cacc27c88f6925b921e623f7b472e11a7f40cba653e656c635"
        "4a8f53f404d9feca47b264fa83486310d90c749f3bc49f4e50b2e33c889a950846b143";

const std::string SHORT_APDU_HEX = "80e2910003bf2d00";

const std::string OK_RESPONSE = "+CSIM: 4,\"9000\"\r\n\r\nOK\r\n";

std::string csimCommand(const std::string& apduHex) {
    return "AT+CSIM=" + std::to_string(apduHex.size()) + ",\"" + apduHex + "\"";
}

std::string fromHex(const std::string& hex) {
    std::string s;
    for (size_t i = 0; i + 1 < hex.size(); i += 2) {
        s.push_back((char)std::stoi(hex.substr(i, 2), nullptr, 16));
    }
    return s;
}

int countUrc(AtResponseReader* reader, const char* prefix, void* data) {
    ++*static_cast<int*>(data);
    return 0;
}

struct CsimResult {
    int ret;
    std::string hex;
    int urcCount;
};

void initParser(AtParser& parser, Stream* strm) {
    REQUIRE(parser.init(AtParserConfig().stream(strm).commandTerminator(AtCommandTerminator::CRLF)
            .commandTimeout(100)) == 0);
}

CsimResult sendCsim(AtParser& parser, const std::string& apduHex) {
    CsimResult result = {};
    REQUIRE(parser.addUrcHandler("+CEREG", countUrc, &result.urcCount) == 0);
    const auto apdu = fromHex(apduHex);
    char buf[1024] = {};
    const char* hex = nullptr;
    size_t hexSize = 0;
    result.ret = sendCsimCommand(parser, apdu.data(), apdu.size(), 100, buf, sizeof(buf), &hex, &hexSize);
    if (result.ret == 0) {
        result.hex.assign(hex, hexSize);
    }
    return result;
}

// Sends an APDU through a real AtParser talking to a modem that replies with modemOutput
CsimResult sendCsim(const std::string& apduHex, const std::string& modemOutput, size_t maxRead = 0) {
    FakeModemStream strm(modemOutput, maxRead);
    AtParser parser;
    initParser(parser, &strm);
    const auto result = sendCsim(parser, apduHex);
    REQUIRE(strm.written() == csimCommand(apduHex) + "\r\n");
    return result;
}

} // unnamed

TEST_CASE("sendCsimCommand()") {
    SECTION("parses a normal response") {
        const auto cmd = csimCommand(SHORT_APDU_HEX);
        const auto r = sendCsim(SHORT_APDU_HEX, cmd + "\r\r\n" + OK_RESPONSE);
        CHECK(r.ret == 0);
        CHECK(r.hex == "9000");
    }

    SECTION("parses a response to a long command whose echo arrives intact") {
        const auto cmd = csimCommand(STORE_DATA_HEX);
        const auto r = sendCsim(STORE_DATA_HEX, cmd + "\r\r\n" + OK_RESPONSE);
        CHECK(r.ret == 0);
        CHECK(r.hex == "9000");
    }

    SECTION("parses a response when the echo is split at any point and arrives in pieces") {
        const auto cmd = csimCommand(STORE_DATA_HEX);
        for (size_t split: { 64, 128, 200, 256, 384, 512 }) {
            for (size_t maxRead: { 0, 1, 7, 64 }) {
                CAPTURE(split, maxRead);
                const auto echo = cmd.substr(0, split) + "\r\n" + cmd.substr(split);
                const auto r = sendCsim(STORE_DATA_HEX, echo + "\r\r\n" + OK_RESPONSE, maxRead);
                CHECK(r.ret == 0);
                CHECK(r.hex == "9000");
            }
        }
    }

    SECTION("parses a response when the echo is split more than once") {
        const auto cmd = csimCommand(STORE_DATA_HEX);
        const auto echo = cmd.substr(0, 128) + "\r\n" + cmd.substr(128, 128) + "\r\n" + cmd.substr(256);
        const auto r = sendCsim(STORE_DATA_HEX, echo + "\r\r\n" + OK_RESPONSE);
        CHECK(r.ret == 0);
        CHECK(r.hex == "9000");
    }

    SECTION("parses a response when the start of the echo never arrives") {
        // Seen on M-SoM during eSIM profile downloads: only the tail of the echo of a long AT+CSIM
        // command shows up (from offset 128 in one log, 256 in another), followed by the response.
        // A parser waiting for the start of the echo skips the response and the final result code,
        // then waits out the whole APDU timeout.
        const auto cmd = csimCommand(STORE_DATA_HEX);
        for (size_t split: { 128, 256 }) {
            for (size_t maxRead: { 0, 1, 64 }) {
                CAPTURE(split, maxRead);
                const auto r = sendCsim(STORE_DATA_HEX, cmd.substr(split) + "\r\r\n" + OK_RESPONSE, maxRead);
                CHECK(r.ret == 0);
                CHECK(r.hex == "9000");
            }
        }
    }

    SECTION("handles a URC between pieces of the echo") {
        const auto cmd = csimCommand(STORE_DATA_HEX);
        const std::string urc = "+CEREG: 5\r\n";
        SECTION("when the start of the echo arrives") {
            const auto r = sendCsim(STORE_DATA_HEX, cmd.substr(0, 128) + "\r\n" + urc + cmd.substr(128) +
                    "\r\r\n" + OK_RESPONSE);
            CHECK(r.ret == 0);
            CHECK(r.hex == "9000");
            CHECK(r.urcCount == 1);
        }
        SECTION("when the start of the echo never arrives") {
            const auto r = sendCsim(STORE_DATA_HEX, cmd.substr(128, 128) + "\r\n" + urc + cmd.substr(256) +
                    "\r\r\n" + OK_RESPONSE);
            CHECK(r.ret == 0);
            CHECK(r.hex == "9000");
            CHECK(r.urcCount == 1);
        }
        SECTION("before the echo") {
            const auto r = sendCsim(STORE_DATA_HEX, urc + cmd + "\r\r\n" + OK_RESPONSE);
            CHECK(r.ret == 0);
            CHECK(r.hex == "9000");
            CHECK(r.urcCount == 1);
        }
    }

    SECTION("parses a response whose echo never arrives at all") {
        // Seen on M-SoM: a UART overrun loses the mux frame with the whole echo of a STORE DATA
        // command while the response and the final result code arrive
        for (const auto& apduHex: { SHORT_APDU_HEX, STORE_DATA_HEX }) {
            const auto r = sendCsim(apduHex, OK_RESPONSE);
            CHECK(r.ret == 0);
            CHECK(r.hex == "9000");
        }
    }

    SECTION("parses a response whatever is missing from the echo") {
        // Bytes of the echo can be lost on the UART. Only the response matters.
        const auto cmd = csimCommand(STORE_DATA_HEX);
        SECTION("a gap in the middle") {
            const auto r = sendCsim(STORE_DATA_HEX, cmd.substr(0, 128) + "\r\n" + cmd.substr(256) + "\r\r\n" +
                    OK_RESPONSE);
            CHECK(r.ret == 0);
            CHECK(r.hex == "9000");
        }
        SECTION("the end") {
            // Seen on M-SoM: the echo of a STORE DATA command stopped at 384 of 534
            const auto r = sendCsim(STORE_DATA_HEX, cmd.substr(0, 384) + "\r\n" + OK_RESPONSE);
            CHECK(r.ret == 0);
            CHECK(r.hex == "9000");
        }
        SECTION("pieces repeated or out of order") {
            for (const auto& echo: { cmd.substr(0, 256) + "\r\n" + cmd.substr(128),
                    cmd.substr(256) + "\r\n" + cmd.substr(0, 256) }) {
                const auto r = sendCsim(STORE_DATA_HEX, echo + "\r\r\n" + OK_RESPONSE);
                CHECK(r.ret == 0);
                CHECK(r.hex == "9000");
            }
        }
    }

    SECTION("returns the right response after resynchronizing with a plain AT") {
        // An earlier AT+CSIM timed out on our side and its response arrived late. The caller sends a
        // plain AT before the next AT+CSIM. The parser skips everything before that command's echo,
        // and the modem answers in order, so the late response is gone by the time the next AT+CSIM
        // is read.
        const auto cmd = csimCommand(STORE_DATA_HEX);
        FakeModemStream strm("+CSIM: 4,\"6a88\"\r\n\r\nOK\r\nAT\r\r\nOK\r\n" + cmd + "\r\r\n" + OK_RESPONSE);
        AtParser parser;
        initParser(parser, &strm);
        REQUIRE(parser.execCommand("AT") == AtResponse::OK);
        const auto r = sendCsim(parser, STORE_DATA_HEX);
        CHECK(r.ret == 0);
        CHECK(r.hex == "9000");
    }

    SECTION("resynchronizes with a plain AT after timing out in the middle of a line") {
        // Seen on M-SoM: a command timed out partway through a line and the rest of that line was
        // lost, so the echo of the AT sent to resynchronize lands on the end of it (e.g.
        // "AT+CEREG?AT") and is never seen. A late rest of the line, with its line end, is fine
        // either way.
        const auto cmd = csimCommand(SHORT_APDU_HEX);
        FakeModemStream strm(cmd + "\r\r\n+CSIM: 4,\"90");
        AtParser parser;
        initParser(parser, &strm);
        REQUIRE(sendCsim(parser, SHORT_APDU_HEX).ret == SYSTEM_ERROR_TIMEOUT);
        strm.append("AT\r\r\nOK\r\n");
        SECTION("fails without resetting the parser") {
            CHECK(parser.execCommand("AT") == SYSTEM_ERROR_TIMEOUT);
        }
        SECTION("works after resetting the parser") {
            parser.reset();
            CHECK(parser.execCommand("AT") == AtResponse::OK);
        }
    }

    SECTION("skips unrelated lines") {
        const auto cmd = csimCommand(STORE_DATA_HEX);
        const std::string other = "+QFOO: 1\r\n";
        SECTION("before the echo") {
            const auto r = sendCsim(STORE_DATA_HEX, other + cmd + "\r\r\n" + OK_RESPONSE);
            CHECK(r.ret == 0);
            CHECK(r.hex == "9000");
        }
        SECTION("between pieces of the echo") {
            const auto r = sendCsim(STORE_DATA_HEX, cmd.substr(0, 128) + "\r\n" + other + cmd.substr(128) +
                    "\r\r\n" + OK_RESPONSE);
            CHECK(r.ret == 0);
            CHECK(r.hex == "9000");
        }
        SECTION("between the echo and the +CSIM line") {
            const auto r = sendCsim(STORE_DATA_HEX, cmd + "\r\r\nfoo\r\n" + OK_RESPONSE);
            CHECK(r.ret == 0);
            CHECK(r.hex == "9000");
        }
        SECTION("when the start of the echo never arrives") {
            const auto r = sendCsim(STORE_DATA_HEX, other + cmd.substr(128) + "\r\n" + other + OK_RESPONSE);
            CHECK(r.ret == 0);
            CHECK(r.hex == "9000");
        }
    }

    SECTION("reports a malformed +CSIM line as bad data") {
        const auto cmd = csimCommand(SHORT_APDU_HEX);
        const auto r = sendCsim(SHORT_APDU_HEX, cmd + "\r\r\n+CSIM: 6,\"9000\"\r\n\r\nOK\r\n");
        CHECK(r.ret == SYSTEM_ERROR_BAD_DATA);
    }

    SECTION("reports a response with no +CSIM line as bad data") {
        const auto cmd = csimCommand(SHORT_APDU_HEX);
        const auto r = sendCsim(SHORT_APDU_HEX, cmd + "\r\r\nOK\r\n");
        CHECK(r.ret == SYSTEM_ERROR_BAD_DATA);
    }

    SECTION("reports an error result code as AT_NOT_OK") {
        const auto cmd = csimCommand(SHORT_APDU_HEX);
        const auto r = sendCsim(SHORT_APDU_HEX, cmd + "\r\r\n+CME ERROR: 3\r\n");
        CHECK(r.ret == SYSTEM_ERROR_AT_NOT_OK);
    }

    SECTION("reports a timeout if the modem never answers") {
        const auto cmd = csimCommand(SHORT_APDU_HEX);
        const auto r = sendCsim(SHORT_APDU_HEX, cmd + "\r\r\n");
        CHECK(r.ret == SYSTEM_ERROR_TIMEOUT);
    }
}
