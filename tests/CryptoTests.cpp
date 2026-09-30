#include "crypto/AesCfb8Cipher.hpp"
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

using m1tmc::AesCfb8Cipher;
using m1tmc::MinecraftSharedSecret;
using m1tmc::compute_minecraft_server_hash;
using m1tmc::encrypt_with_minecraft_server_public_key;
using m1tmc::generate_minecraft_shared_secret;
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

MinecraftSharedSecret create_fixed_shared_secret() {
    MinecraftSharedSecret shared_secret{};

    for (std::size_t byte_index = 0; byte_index < shared_secret.size(); ++byte_index) {
        shared_secret[byte_index] = static_cast<byte>(byte_index);
    }

    return shared_secret;
}

vector<byte> create_byte_vector(const string& value) {
    vector<byte> result;
    result.reserve(value.size());

    for (const char character : value) {
        result.push_back(static_cast<byte>(static_cast<unsigned char>(character)));
    }

    return result;
}

PublicKeyPointer generate_test_rsa_key() {
    PublicKeyContextPointer generation_context(EVP_PKEY_CTX_new_id(EVP_PKEY_RSA, nullptr), EVP_PKEY_CTX_free);

    require(generation_context != nullptr, "RSA key generation context should be created.");
    require(EVP_PKEY_keygen_init(generation_context.get()) > 0, "RSA key generation should initialize.");
    require(EVP_PKEY_CTX_set_rsa_keygen_bits(generation_context.get(), 1024) > 0, "RSA test key should use 1024 bits.");

    EVP_PKEY* generated_key = nullptr;
    require(EVP_PKEY_keygen(generation_context.get(), &generated_key) > 0, "RSA test key should generate.");

    return PublicKeyPointer(generated_key, EVP_PKEY_free);
}

vector<byte> encode_public_key(EVP_PKEY* public_key) {
    const int encoded_byte_count = i2d_PUBKEY(public_key, nullptr);
    require(encoded_byte_count > 0, "RSA public key should have a DER representation.");

    vector<byte> encoded_public_key(static_cast<std::size_t>(encoded_byte_count));
    unsigned char* output_position = reinterpret_cast<unsigned char*>(encoded_public_key.data());

    require(i2d_PUBKEY(public_key, &output_position) == encoded_byte_count, "RSA public key should encode completely.");

    return encoded_public_key;
}

vector<byte> decrypt_rsa_value(EVP_PKEY* private_key, span<const byte> encrypted_data) {
    PublicKeyContextPointer decryption_context(EVP_PKEY_CTX_new(private_key, nullptr), EVP_PKEY_CTX_free);

    require(decryption_context != nullptr, "RSA decryption context should be created.");
    require(EVP_PKEY_decrypt_init(decryption_context.get()) > 0, "RSA decryption should initialize.");
    require(EVP_PKEY_CTX_set_rsa_padding(decryption_context.get(), RSA_PKCS1_PADDING) > 0, "RSA decryption should use PKCS#1 v1.5.");

    std::size_t decrypted_byte_count = 0;

    require(
        EVP_PKEY_decrypt(
            decryption_context.get(),
            nullptr,
            &decrypted_byte_count,
            reinterpret_cast<const unsigned char*>(encrypted_data.data()),
            encrypted_data.size()) > 0,
        "RSA decrypted size should be determined."
    );

    vector<byte> decrypted_data(decrypted_byte_count);

    require(
        EVP_PKEY_decrypt(
            decryption_context.get(),
            reinterpret_cast<unsigned char*>(decrypted_data.data()),
            &decrypted_byte_count,
            reinterpret_cast<const unsigned char*>(encrypted_data.data()),
            encrypted_data.size()) > 0,
        "RSA ciphertext should decrypt."
    );

    decrypted_data.resize(decrypted_byte_count);
    return decrypted_data;
}

void test_shared_secret_generation() {
    const auto shared_secret = generate_minecraft_shared_secret();

    require(shared_secret.has_value(), "Minecraft shared secret should generate.");
}

void test_server_hash() {
    const MinecraftSharedSecret shared_secret = create_fixed_shared_secret();
    const vector<byte> public_key_der{byte{0x01}, byte{0x02}, byte{0x03}, byte{0x04}};

    const auto negative_hash = compute_minecraft_server_hash("test", shared_secret, public_key_der);
    require(negative_hash.has_value(), "Minecraft server hash should compute.");
    require(*negative_hash == "-585a8e5ed969c67dc8be50c85af8051628272e1d", "Negative Minecraft server hash should use signed hexadecimal formatting.");

    const auto leading_zero_hash = compute_minecraft_server_hash("m1tmc", shared_secret, public_key_der);
    require(leading_zero_hash.has_value(), "Minecraft server hash should compute with leading zeroes.");
    require(*leading_zero_hash == "582973fe456696909915e4dbb114bf2e6023aa0", "Minecraft server hash should remove leading zeroes.");
}

void test_rsa_encryption() {
    const PublicKeyPointer test_key = generate_test_rsa_key();
    const vector<byte> encoded_public_key = encode_public_key(test_key.get());

    const MinecraftSharedSecret shared_secret = create_fixed_shared_secret();
    const vector<byte> plaintext(shared_secret.begin(), shared_secret.end());

    const auto encrypted_data = encrypt_with_minecraft_server_public_key(encoded_public_key, plaintext);

    require(encrypted_data.has_value(), "Minecraft RSA encryption should succeed.");
    require(encrypted_data->size() == 128, "1024-bit RSA ciphertext should contain 128 bytes.");

    const vector<byte> decrypted_data = decrypt_rsa_value(test_key.get(), *encrypted_data);
    require(decrypted_data == plaintext, "RSA decrypted value should match the original plaintext.");
}

void test_aes_cfb8_stream() {
    const MinecraftSharedSecret shared_secret = create_fixed_shared_secret();
    const vector<byte> plaintext = create_byte_vector("Minecraft stream encryption must continue across TCP chunks.");

    auto encryptor = AesCfb8Cipher::create_encryptor(shared_secret);
    require(encryptor.has_value(), "AES encryptor should initialize.");

    const auto encrypted_first_part = encryptor->process(span(plaintext).first(11));
    const auto encrypted_second_part = encryptor->process(span(plaintext).subspan(11));

    require(encrypted_first_part.has_value(), "First AES chunk should encrypt.");
    require(encrypted_second_part.has_value(), "Second AES chunk should encrypt.");

    vector<byte> encrypted_data;
    encrypted_data.insert(encrypted_data.end(), encrypted_first_part->begin(), encrypted_first_part->end());
    encrypted_data.insert(encrypted_data.end(), encrypted_second_part->begin(), encrypted_second_part->end());

    require(encrypted_data != plaintext, "AES ciphertext should differ from plaintext.");

    auto decryptor = AesCfb8Cipher::create_decryptor(shared_secret);
    require(decryptor.has_value(), "AES decryptor should initialize.");

    const auto decrypted_first_part = decryptor->process(span(encrypted_data).first(7));
    const auto decrypted_second_part = decryptor->process(span(encrypted_data).subspan(7));

    require(decrypted_first_part.has_value(), "First AES chunk should decrypt.");
    require(decrypted_second_part.has_value(), "Second AES chunk should decrypt.");

    vector<byte> decrypted_data;
    decrypted_data.insert(decrypted_data.end(), decrypted_first_part->begin(), decrypted_first_part->end());
    decrypted_data.insert(decrypted_data.end(), decrypted_second_part->begin(), decrypted_second_part->end());

    require(decrypted_data == plaintext, "AES decrypted stream should reproduce the original plaintext.");
}

void test_aes_cfb8_transparent_reencryption() {
    const MinecraftSharedSecret shared_secret = create_fixed_shared_secret();

    const vector<byte> plaintext = create_byte_vector("m1tmc transparent re-encryption stream test");
    auto source_encryptor = AesCfb8Cipher::create_encryptor(shared_secret);
    require(source_encryptor.has_value(), "Source AES encryptor should initialize.");

    const auto original_ciphertext = source_encryptor->process(plaintext);
    require(original_ciphertext.has_value(), "Original stream should encrypt.");

    auto proxy_decryptor = AesCfb8Cipher::create_decryptor(shared_secret);
    auto proxy_encryptor = AesCfb8Cipher::create_encryptor(shared_secret);
    require(proxy_decryptor.has_value(), "Proxy AES decryptor should initialize.");
    require(proxy_encryptor.has_value(), "Proxy AES encryptor should initialize.");

    const auto decrypted_first = proxy_decryptor->process(span(*original_ciphertext).first(9));
    const auto decrypted_second = proxy_decryptor->process(span(*original_ciphertext).subspan(9));
    require(decrypted_first.has_value() && decrypted_second.has_value(), "Proxy should decrypt the complete stream.");

    const auto reencrypted_first = proxy_encryptor->process(*decrypted_first);
    const auto reencrypted_second = proxy_encryptor->process(*decrypted_second);
    require(reencrypted_first.has_value() && reencrypted_second.has_value(), "Proxy should re-encrypt the complete stream.");

    vector<byte> reencrypted_ciphertext;
    reencrypted_ciphertext.insert(reencrypted_ciphertext.end(), reencrypted_first->begin(), reencrypted_first->end());
    reencrypted_ciphertext.insert(reencrypted_ciphertext.end(), reencrypted_second->begin(), reencrypted_second->end());
    require(reencrypted_ciphertext == *original_ciphertext, "Transparent AES-CFB8 re-encryption should reproduce " "the original ciphertext.");
}

}

int main() {
    test_shared_secret_generation();
    test_server_hash();
    test_rsa_encryption();
    test_aes_cfb8_stream();
    test_aes_cfb8_transparent_reencryption();
    return 0;
}
