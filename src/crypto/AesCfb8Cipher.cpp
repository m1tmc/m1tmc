#include "crypto/AesCfb8Cipher.hpp"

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
using std::span;
using std::unexpected;
using std::unique_ptr;
using std::vector;

struct AesCfb8Cipher::Implementation {
    using CipherContextPointer = unique_ptr<EVP_CIPHER_CTX, decltype(&EVP_CIPHER_CTX_free)>;

    Implementation() : cipher_context(EVP_CIPHER_CTX_new(), EVP_CIPHER_CTX_free) {}

    CipherContextPointer cipher_context;
};

AesCfb8Cipher::AesCfb8Cipher(unique_ptr<Implementation> implementation) : implementation(move(implementation)) {}

AesCfb8Cipher::AesCfb8Cipher(AesCfb8Cipher&&) noexcept = default;
AesCfb8Cipher& AesCfb8Cipher::operator=(AesCfb8Cipher&&) noexcept = default;
AesCfb8Cipher::~AesCfb8Cipher() = default;

expected<AesCfb8Cipher, CryptoError> AesCfb8Cipher::create_encryptor(const MinecraftSharedSecret& shared_secret) {
    return create(shared_secret, true);
}

expected<AesCfb8Cipher, CryptoError> AesCfb8Cipher::create_decryptor(const MinecraftSharedSecret& shared_secret) {
    return create(shared_secret, false);
}

expected<AesCfb8Cipher, CryptoError> AesCfb8Cipher::create(const MinecraftSharedSecret& shared_secret, bool encrypt) {
    auto implementation = make_unique<Implementation>();

    if (!implementation->cipher_context) {
        return unexpected(CryptoError::CipherInitializationFailed);
    }

    const auto* shared_secret_data = reinterpret_cast<const unsigned char*>(shared_secret.data());

    if (EVP_CipherInit_ex(implementation->cipher_context.get(), EVP_aes_128_cfb8(), nullptr, shared_secret_data, shared_secret_data, encrypt ? 1 : 0) != 1) {
        return unexpected(CryptoError::CipherInitializationFailed);
    }

    return AesCfb8Cipher(move(implementation));
}

expected<vector<byte>, CryptoError> AesCfb8Cipher::process(span<const byte> input_data) {
    if (input_data.empty()) {
        return vector<byte>{};
    }

    if (input_data.size() > static_cast<std::size_t>(numeric_limits<int>::max())) {
        return unexpected(CryptoError::InputTooLarge);
    }

    vector<byte> output_data(input_data.size() + EVP_MAX_BLOCK_LENGTH);
    int output_byte_count = 0;

    if (EVP_CipherUpdate(implementation->cipher_context.get(), reinterpret_cast<unsigned char*>(output_data.data()), &output_byte_count, reinterpret_cast<const unsigned char*>(input_data.data()), static_cast<int>(input_data.size())) != 1) {
        return unexpected(CryptoError::CipherUpdateFailed);
    }

    output_data.resize(static_cast<std::size_t>(output_byte_count));
    return output_data;
}

}
