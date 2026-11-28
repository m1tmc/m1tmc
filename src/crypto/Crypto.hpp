// SPDX-License-Identifier: MPL-2.0

#pragma once

#include <array>
#include <cstddef>
#include <expected>
#include <memory>
#include <span>
#include <vector>

namespace m1tmc {

inline constexpr std::size_t MINECRAFT_SHARED_SECRET_BYTE_COUNT = 16;
using MinecraftSharedSecret = std::array<std::byte, MINECRAFT_SHARED_SECRET_BYTE_COUNT>;

enum class CryptoError {
    CipherInitializationFailed,
    CipherUpdateFailed,
    InputTooLarge,
    DigestFailed
};

class AesCfb8Cipher {
public:
    static std::expected<AesCfb8Cipher, CryptoError> create_encryptor(const MinecraftSharedSecret& shared_secret);
    static std::expected<AesCfb8Cipher, CryptoError> create_decryptor(const MinecraftSharedSecret& shared_secret);

    AesCfb8Cipher(AesCfb8Cipher&&) noexcept;
    AesCfb8Cipher& operator=(AesCfb8Cipher&&) noexcept;
    ~AesCfb8Cipher();

    AesCfb8Cipher(const AesCfb8Cipher&) = delete;
    AesCfb8Cipher& operator=(const AesCfb8Cipher&) = delete;

    std::expected<std::vector<std::byte>, CryptoError> process(std::span<const std::byte> input_data);

private:
    struct Implementation;

    explicit AesCfb8Cipher(std::unique_ptr<Implementation> implementation);
    static std::expected<AesCfb8Cipher, CryptoError> create(const MinecraftSharedSecret& shared_secret, bool encrypt);

    std::unique_ptr<Implementation> implementation;
};

inline constexpr std::size_t SHA256_DIGEST_BYTE_COUNT = 32;
using Sha256Digest = std::array<std::byte, SHA256_DIGEST_BYTE_COUNT>;

std::expected<Sha256Digest, CryptoError> sha256_digest(std::span<const std::byte> bytes);

}
