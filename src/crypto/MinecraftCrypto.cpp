#include "crypto/MinecraftCrypto.hpp"

#include <openssl/evp.h>
#include <openssl/rand.h>
#include <openssl/rsa.h>
#include <openssl/x509.h>

#include <array>
#include <cstddef>
#include <expected>
#include <limits>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace m1tmc {

using std::array;
using std::byte;
using std::expected;
using std::numeric_limits;
using std::span;
using std::string;
using std::string_view;
using std::unexpected;
using std::unique_ptr;
using std::vector;

namespace {

constexpr std::size_t SHA1_DIGEST_BYTE_COUNT = 20;
constexpr char HEX_DIGITS[] = "0123456789abcdef";

using PublicKeyPointer = unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)>;
using PublicKeyContextPointer = unique_ptr<EVP_PKEY_CTX, decltype(&EVP_PKEY_CTX_free)>;
using DigestContextPointer = unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)>;

expected<PublicKeyPointer, CryptoError> decode_rsa_public_key(span<const byte> public_key_der) {
    if (public_key_der.empty() || public_key_der.size() > static_cast<std::size_t>(numeric_limits<long>::max())) {
        return unexpected(CryptoError::InvalidPublicKey);
    }

    const auto* public_key_begin = reinterpret_cast<const unsigned char*>(public_key_der.data());
    const unsigned char* current_position = public_key_begin;

    EVP_PKEY* decoded_public_key = d2i_PUBKEY(nullptr, &current_position, static_cast<long>(public_key_der.size()));

    if (decoded_public_key == nullptr) {
        return unexpected(CryptoError::InvalidPublicKey);
    }

    PublicKeyPointer public_key(decoded_public_key, EVP_PKEY_free);

    if (current_position != public_key_begin + public_key_der.size()) {
        return unexpected(CryptoError::InvalidPublicKey);
    }

    if (EVP_PKEY_base_id(public_key.get()) != EVP_PKEY_RSA) {
        return unexpected(CryptoError::UnsupportedPublicKey);
    }

    return public_key;
}

string format_minecraft_server_hash(array<unsigned char, SHA1_DIGEST_BYTE_COUNT> digest) {
    const bool negative = (digest.front() & 0x80) != 0;

    if (negative) {
        bool carry = true;

        for (std::size_t reverse_index = digest.size(); reverse_index > 0; --reverse_index) {
            const std::size_t byte_index = reverse_index - 1;
            const unsigned int inverted_value = static_cast<unsigned int>(digest[byte_index] ^ 0xFF);
            const unsigned int complemented_value = inverted_value + (carry ? 1U : 0U);

            digest[byte_index] = static_cast<unsigned char>(complemented_value & 0xFF);
            carry = complemented_value > 0xFF;
        }
    }

    string hexadecimal_value;
    bool significant_digit_started = false;

    for (const unsigned char current_byte : digest) {
        const unsigned char high_nibble = static_cast<unsigned char>(current_byte >> 4);
        const unsigned char low_nibble = static_cast<unsigned char>(current_byte & 0x0F);

        if (significant_digit_started || high_nibble != 0) {
            hexadecimal_value.push_back(HEX_DIGITS[high_nibble]);
            significant_digit_started = true;
        }

        if (significant_digit_started || low_nibble != 0) {
            hexadecimal_value.push_back(HEX_DIGITS[low_nibble]);
            significant_digit_started = true;
        }
    }

    if (hexadecimal_value.empty()) {
        hexadecimal_value = "0";
    }

    if (negative) {
        hexadecimal_value.insert(hexadecimal_value.begin(), '-');
    }

    return hexadecimal_value;
}

}

expected<MinecraftSharedSecret, CryptoError> generate_minecraft_shared_secret() {
    MinecraftSharedSecret shared_secret{};

    if (RAND_priv_bytes(reinterpret_cast<unsigned char*>(shared_secret.data()), static_cast<int>(shared_secret.size())) != 1) {
        return unexpected(CryptoError::RandomGenerationFailed);
    }

    return shared_secret;
}

expected<vector<byte>, CryptoError> encrypt_with_minecraft_server_public_key(span<const byte> public_key_der, span<const byte> plaintext) {
    auto public_key_result = decode_rsa_public_key(public_key_der);

    if (!public_key_result) {
        return unexpected(public_key_result.error());
    }

    PublicKeyContextPointer encryption_context(EVP_PKEY_CTX_new(public_key_result->get(), nullptr), EVP_PKEY_CTX_free);

    if (!encryption_context) {
        return unexpected(CryptoError::RsaEncryptionFailed);
    }

    if (EVP_PKEY_encrypt_init(encryption_context.get()) <= 0) {
        return unexpected(CryptoError::RsaEncryptionFailed);
    }

    if (EVP_PKEY_CTX_set_rsa_padding(encryption_context.get(), RSA_PKCS1_PADDING) <= 0) {
        return unexpected(CryptoError::RsaEncryptionFailed);
    }

    std::size_t encrypted_byte_count = 0;

    if (EVP_PKEY_encrypt(
            encryption_context.get(),
            nullptr,
            &encrypted_byte_count,
            reinterpret_cast<const unsigned char*>(plaintext.data()),
            plaintext.size()) <= 0) {
        return unexpected(CryptoError::RsaEncryptionFailed);
    }

    vector<byte> encrypted_data(encrypted_byte_count);

    if (EVP_PKEY_encrypt(
            encryption_context.get(),
            reinterpret_cast<unsigned char*>(encrypted_data.data()),
            &encrypted_byte_count,
            reinterpret_cast<const unsigned char*>(plaintext.data()),
            plaintext.size()) <= 0) {
        return unexpected(CryptoError::RsaEncryptionFailed);
    }

    encrypted_data.resize(encrypted_byte_count);
    return encrypted_data;
}

expected<string, CryptoError> compute_minecraft_server_hash(
    string_view server_identifier,
    const MinecraftSharedSecret& shared_secret,
    span<const byte> public_key_der
) {
    DigestContextPointer digest_context(EVP_MD_CTX_new(), EVP_MD_CTX_free);

    if (!digest_context) {
        return unexpected(CryptoError::DigestFailed);
    }

    if (EVP_DigestInit_ex(digest_context.get(), EVP_sha1(), nullptr) != 1) {
        return unexpected(CryptoError::DigestFailed);
    }

    if (!server_identifier.empty() &&
        EVP_DigestUpdate(digest_context.get(), server_identifier.data(), server_identifier.size()) != 1) {
        return unexpected(CryptoError::DigestFailed);
    }

    if (EVP_DigestUpdate(digest_context.get(), shared_secret.data(), shared_secret.size()) != 1) {
        return unexpected(CryptoError::DigestFailed);
    }

    if (!public_key_der.empty() &&
        EVP_DigestUpdate(digest_context.get(), public_key_der.data(), public_key_der.size()) != 1) {
        return unexpected(CryptoError::DigestFailed);
    }

    array<unsigned char, SHA1_DIGEST_BYTE_COUNT> digest{};
    unsigned int digest_byte_count = 0;

    if (EVP_DigestFinal_ex(digest_context.get(), digest.data(), &digest_byte_count) != 1 ||
        digest_byte_count != SHA1_DIGEST_BYTE_COUNT) {
        return unexpected(CryptoError::DigestFailed);
    }

    return format_minecraft_server_hash(digest);
}

}
