#pragma once

#include "crypto/CryptoError.hpp"
#include "crypto/MinecraftSharedSecret.hpp"

#include <cstddef>
#include <expected>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace m1tmc {

std::expected<MinecraftSharedSecret, CryptoError> generate_minecraft_shared_secret();

std::expected<std::vector<std::byte>, CryptoError> encrypt_with_minecraft_server_public_key(
    std::span<const std::byte> public_key_der,
    std::span<const std::byte> plaintext
);

std::expected<std::string, CryptoError> compute_minecraft_server_hash(
    std::string_view server_identifier,
    const MinecraftSharedSecret& shared_secret,
    std::span<const std::byte> public_key_der
);

}
