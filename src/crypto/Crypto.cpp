// SPDX-License-Identifier: MPL-2.0

#include "crypto/Crypto.hpp"

#include <openssl/evp.h>

#include <cstddef>
#include <expected>
#include <limits>
#include <memory>
#include <span>
#include <utility>
#include <vector>

namespace m1tmc {

using std::byte;
using std::expected;
using std::make_unique;
using std::move;
using std::numeric_limits;
using std::size_t;
using std::span;
using std::unexpected;
using std::unique_ptr;
using std::vector;

struct AesCfb8Cipher::Implementation {
    using CipherContextPointer = unique_ptr<EVP_CIPHER_CTX, decltype(&EVP_CIPHER_CTX_free)>;

    Implementation() : cipher_context(EVP_CIPHER_CTX_new(), EVP_CIPHER_CTX_free) {
    }

    CipherContextPointer cipher_context;
};

expected<AesCfb8Cipher, CryptoError> AesCfb8Cipher::create_encryptor(const MinecraftSharedSecret& shared_secret) {
    return create(shared_secret, true);
}

expected<AesCfb8Cipher, CryptoError> AesCfb8Cipher::create_decryptor(const MinecraftSharedSecret& shared_secret) {
    return create(shared_secret, false);
}

AesCfb8Cipher::AesCfb8Cipher(AesCfb8Cipher&&) noexcept = default;
AesCfb8Cipher& AesCfb8Cipher::operator=(AesCfb8Cipher&&) noexcept = default;
AesCfb8Cipher::~AesCfb8Cipher() = default;

expected<vector<byte>, CryptoError> AesCfb8Cipher::process(span<const byte> input_data) {
    if (input_data.empty()) {
        return vector<byte>{};
    }

    if (input_data.size() > static_cast<size_t>(numeric_limits<int>::max())) {
        return unexpected(CryptoError::InputTooLarge);
    }

    vector<byte> output_data(input_data.size() + EVP_MAX_BLOCK_LENGTH);
    int output_byte_count = 0;
    auto* context = implementation->cipher_context.get();
    auto* output_bytes = reinterpret_cast<unsigned char*>(output_data.data());
    const auto* input_bytes = reinterpret_cast<const unsigned char*>(input_data.data());
    const int input_byte_count = static_cast<int>(input_data.size());

    const int update_result = EVP_CipherUpdate(context, output_bytes, &output_byte_count, input_bytes, input_byte_count);

    if (update_result != 1) {
        return unexpected(CryptoError::CipherUpdateFailed);
    }

    output_data.resize(static_cast<size_t>(output_byte_count));

    return output_data;
}

AesCfb8Cipher::AesCfb8Cipher(unique_ptr<Implementation> implementation) : implementation(move(implementation)) {
}

expected<AesCfb8Cipher, CryptoError> AesCfb8Cipher::create(const MinecraftSharedSecret& shared_secret, bool encrypt) {
    auto implementation = make_unique<Implementation>();

    if (!implementation->cipher_context) {
        return unexpected(CryptoError::CipherInitializationFailed);
    }

    const auto* shared_secret_data = reinterpret_cast<const unsigned char*>(shared_secret.data());
    auto* context = implementation->cipher_context.get();
    const int cipher_mode = encrypt ? 1 : 0;

    const int initialization_result = EVP_CipherInit_ex(context, EVP_aes_128_cfb8(), nullptr, shared_secret_data, shared_secret_data, cipher_mode);

    if (initialization_result != 1) {
        return unexpected(CryptoError::CipherInitializationFailed);
    }

    return AesCfb8Cipher(move(implementation));
}

expected<Sha256Digest, CryptoError> sha256_digest(span<const byte> bytes) {
    Sha256Digest digest{};
    unsigned int length = 0;

    const int result = EVP_Digest(bytes.data(), bytes.size(), reinterpret_cast<unsigned char*>(digest.data()), &length, EVP_sha256(), nullptr);

    if (result != 1 || length != digest.size()) {
        return unexpected(CryptoError::DigestFailed);
    }

    return digest;
}

}
