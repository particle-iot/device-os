#pragma once

#include "cloud/request_handler.h"
#include "file_util.h"

#include <memory>
#include <cstddef>
#include <cstdint>

namespace particle::system {

// TODO: Move to an appropriate header
class CryptoKey {
public:
    enum class Type {
        INVALID = 0,
        PRIVATE = 1,
        PUBLIC = 2
    };

    enum class Algorithm {
        INVALID = 0,
        ECP = 1
    };

    CryptoKey() :
            type_(Type::INVALID),
            algo_(Algorithm::INVALID),
            size_(0) {
    }

    CryptoKey(Type type, Algorithm algo) :
            type_(type),
            algo_(algo),
            size_(0) {
    }

    CryptoKey(Type type, Algorithm algo, std::unique_ptr<char[]> data, size_t size) :
            data_(std::move(data)),
            type_(type),
            algo_(algo),
            size_(size) {
    }

    const char* data() const {
        return data_.get();
    }

    size_t size() const {
        return size_;
    }

    Type type() const {
        return type_;
    }

    Algorithm algorithm() const {
        return algo_;
    }

    bool isValid() const {
        return algo_ != Algorithm::INVALID && type_ != Type::INVALID && size_ > 0;
    }

private:
    std::unique_ptr<char[]> data_;
    Type type_;
    Algorithm algo_;
    size_t size_;
};

class EcpPublicKey: public CryptoKey {
public:
    EcpPublicKey() :
            CryptoKey(Type::PUBLIC, Algorithm::ECP) {
    }

    EcpPublicKey(std::unique_ptr<char[]> data, size_t size) :
            CryptoKey(Type::PUBLIC, Algorithm::ECP, std::move(data), size) {
    }
};

class EcpPrivateKey: public CryptoKey {
public:
    EcpPrivateKey() :
            CryptoKey(Type::PRIVATE, Algorithm::ECP) {
    }

    EcpPrivateKey(std::unique_ptr<char[]> data, size_t size) :
            CryptoKey(Type::PRIVATE, Algorithm::ECP, std::move(data), size) {
    }

    int getPublicKey(EcpPublicKey& pub) const;
};

/**
 * Device key manager.
 */
class DeviceKeyManager {
public:
    /**
     * Constructor.
     */
    DeviceKeyManager();

    /**
     * Store a candidate device key.
     *
     * The key is stored in the filesystem and will be loaded instead of the current device key next
     * time the device boots.
     *
     * @param key Private key.
     * @return 0 on success, otherwise an error code defined by `system_error_t`.
     */
    int setCandidateKey(const EcpPrivateKey& key);

    /**
     * Take the candidate device key.
     *
     * The key is staged for use during the current boot: it can only be taken once, and a staged
     * key is discarded on the next boot unless it's accepted via `acceptCandidateKey()`.
     *
     * @param[out] key Private key.
     * @return 0 on success, `SYSTEM_ERROR_CRYPTO_KEY_NOT_FOUND` if there's no candidate key, or
     *         another error code defined by `system_error_t`.
     */
    int takeCandidateKey(EcpPrivateKey& key);

    /**
     * Check if the device was reset into safe mode to validate a candidate key.
     *
     * @return `true` if the device was reset to validate a candidate key, otherwise `false`.
     */
    bool wasResetForKeyValidation() const {
        return resetForKeyValidation_;
    }

    /**
     * Make the staged candidate device key the current device key.
     *
     * The key must have been taken via `takeCandidateKey()`. It's written to the DCT and removed
     * from the filesystem.
     *
     * @return 0 on success, `SYSTEM_ERROR_CRYPTO_KEY_NOT_FOUND` if there's no staged key, or
     *         another error code defined by `system_error_t`.
     */
    int acceptCandidateKey();

    /**
     * Remove the candidate device key, including a staged one.
     *
     * @return 0 on success or if there's no candidate key, otherwise an error code defined by
     *         `system_error_t`.
     */
    int clearCandidateKey();

    /**
     * Generate a new device key.
     *
     * @param[out] key Private key.
     * @return 0 on success, otherwise an error code defined by `system_error_t`.
     */
    int generateKey(EcpPrivateKey& key);

    /**
     * Get the manager instance.
     *
     * @return Manager instance.
     */
    static DeviceKeyManager& instance();

private:
    char stagedKeyPath_[TEMP_PATH_LEN + 1]; // Path to the staged key file or an empty string
    bool resetForKeyValidation_; // Whether the device was reset to validate a candidate key
};

class DeviceKeyChangeRequestHandler: public CloudRequestHandler {
protected:
    int handle(CoapMessagePtr& req) override;
    void reset() override;

private:
    EcpPrivateKey privKey_; // New device key
    char keyId_[16]; // Opaque key ID

    int handlePrepareRequest(CoapMessagePtr& req);
    int sendFinalizeRequest();
    int handleFinalizeResponse(int status, CoapMessagePtr& resp);
};

#ifdef UNIT_TEST

namespace test {

uint32_t& validationResetMarker();

} // namespace test

#endif // UNIT_TEST

} // namespace particle::system
