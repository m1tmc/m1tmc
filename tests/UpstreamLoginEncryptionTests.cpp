#include "protocol/login/LoginPacketDecoder.hpp"
#include "protocol/login/LoginPacketEncoder.hpp"
#include "session/UpstreamLoginEncryption.hpp"

#include "crypto/MinecraftCrypto.hpp"

#include <openssl/evp.h>
#include <openssl/rsa.h>
#include <openssl/x509.h>

#include <cstddef>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

using m1tmc::EncryptionRequestPacket;
using m1tmc::compute_minecraft_server_hash;
using m1tmc::decode_encryption_response_packet;
using m1tmc::encode_encryption_response_packet;
using m1tmc::prepare_upstream_login_encryption;
using std::byte;
using std::runtime_error;
using std::span;
using std::string;
using std::unique_ptr;
using std::vector;

using PublicKeyPointer = unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)>;
using PublicKeyContextPointer = unique_ptr<EVP_PKEY_CTX, decltype(&EVP_PKEY_CTX_free)>;

void require(bool condition, const string& failure_message) {
    if (!condition) {
        throw runtime_error(failure_message);
    }
}

PublicKeyPointer generate_test_rsa_key() {
    PublicKeyContextPointer generation_context(EVP_PKEY_CTX_new_id(EVP_PKEY_RSA, nullptr), EVP_PKEY_CTX_free);

    require(generation_context != nullptr, "RSA generation context should be created.");
    require(EVP_PKEY_keygen_init(generation_context.get()) > 0, "RSA generation should initialize.");
    require(EVP_PKEY_CTX_set_rsa_keygen_bits(generation_context.get(), 1024) > 0, "RSA key should use 1024 bits.");

    EVP_PKEY* generated_key = nullptr;
    require(EVP_PKEY_keygen(generation_context.get(), &generated_key) > 0, "RSA test key should generate.");

    return PublicKeyPointer(generated_key, EVP_PKEY_free);
}

vector<byte> encode_public_key(EVP_PKEY* public_key) {
    const int encoded_byte_count = i2d_PUBKEY(public_key, nullptr);

    require(encoded_byte_count > 0, "Public key should encode as DER.");

    vector<byte> encoded_public_key(static_cast<std::size_t>(encoded_byte_count));
    unsigned char* output_position = reinterpret_cast<unsigned char*>(encoded_public_key.data());

    require(i2d_PUBKEY(public_key, &output_position) == encoded_byte_count, "Public key should encode completely.");

    return encoded_public_key;
}

vector<byte> decrypt_rsa_value(EVP_PKEY* private_key, span<const byte> encrypted_data) {
    PublicKeyContextPointer decryption_context(EVP_PKEY_CTX_new(private_key, nullptr), EVP_PKEY_CTX_free);

    require(decryption_context != nullptr, "RSA decryption context should be created.");
    require(EVP_PKEY_decrypt_init(decryption_context.get()) > 0, "RSA decryption should initialize.");
    require(EVP_PKEY_CTX_set_rsa_padding(decryption_context.get(), RSA_PKCS1_PADDING) > 0, "RSA should use PKCS#1 v1.5.");

    std::size_t plaintext_byte_count = 0;

    require(EVP_PKEY_decrypt(decryption_context.get(), nullptr, &plaintext_byte_count, reinterpret_cast<const unsigned char*>(encrypted_data.data()), encrypted_data.size()) > 0, "RSA plaintext size should be determined.");

    vector<byte> plaintext(plaintext_byte_count);

    require(EVP_PKEY_decrypt(decryption_context.get(), reinterpret_cast<unsigned char*>(plaintext.data()), &plaintext_byte_count, reinterpret_cast<const unsigned char*>(encrypted_data.data()), encrypted_data.size()) > 0, "RSA ciphertext should decrypt.");

    plaintext.resize(plaintext_byte_count);
    return plaintext;
}

void test_upstream_login_encryption_preparation() {
    const PublicKeyPointer test_key = generate_test_rsa_key();
    const vector<byte> public_key = encode_public_key(test_key.get());

    const vector<byte> verify_token{
        byte{0x12},
        byte{0x34},
        byte{0x56},
        byte{0x78}
    };

    const EncryptionRequestPacket encryption_request{"", public_key, verify_token, true};

    const auto preparation = prepare_upstream_login_encryption(encryption_request);
    require(preparation.has_value(), "Upstream Login encryption should be prepared.");
    require(preparation->encryption_response.encrypted_shared_secret.size() == 128,"1024-bit RSA encrypted shared secret should contain 128 bytes.");
    require(preparation->encryption_response.encrypted_verify_token.size() == 128, "1024-bit RSA encrypted verify token should contain 128 bytes.");

    const vector<byte> decrypted_shared_secret = decrypt_rsa_value(test_key.get(), preparation->encryption_response.encrypted_shared_secret);
    const vector<byte> expected_shared_secret(preparation->shared_secret.begin(), preparation->shared_secret.end());
    require(decrypted_shared_secret == expected_shared_secret, "Encrypted shared secret should decrypt to m1tmc's generated secret.");

    const vector<byte> decrypted_verify_token = decrypt_rsa_value(test_key.get(), preparation->encryption_response.encrypted_verify_token);
    require(decrypted_verify_token == verify_token, "Encrypted verify token should decrypt to the original server token.");

    const auto recomputed_server_hash = compute_minecraft_server_hash(encryption_request.server_identifier, preparation->shared_secret, encryption_request.public_key);
    require(recomputed_server_hash.has_value(), "Server hash should recompute.");
    require(*recomputed_server_hash == preparation->server_hash,"Prepared server hash should match the encryption parameters.");

    const auto encoded_response = encode_encryption_response_packet(preparation->encryption_response);
    require(encoded_response.has_value(), "Encryption Response should encode.");
    require(encoded_response->size() == 261, "1024-bit RSA Encryption Response should contain 261 packet bytes.");

    const auto decoded_response = decode_encryption_response_packet(*encoded_response);
    require(decoded_response.has_value(), "Encoded Encryption Response should decode.");
    require(decoded_response->encrypted_shared_secret == preparation->encryption_response.encrypted_shared_secret,"Encoded shared secret should round-trip.");
    require(decoded_response->encrypted_verify_token == preparation->encryption_response.encrypted_verify_token, "Encoded verify token should round-trip.");
}

void test_invalid_server_public_key() {
    const EncryptionRequestPacket encryption_request{
        "",
        {byte{0x01}, byte{0x02}, byte{0x03}},
        {byte{0x01}, byte{0x02}, byte{0x03}, byte{0x04}},
        true
    };

    const auto preparation = prepare_upstream_login_encryption(encryption_request);

    require(!preparation.has_value(),"Invalid server public key should prevent upstream encryption preparation.");
}

}

int main() {
    test_upstream_login_encryption_preparation();
    test_invalid_server_public_key();
    return 0;
}
