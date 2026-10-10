#include "crypto/AesCfb8Cipher.hpp"

#include <cstddef>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

using m1tmc::AesCfb8Cipher;
using m1tmc::MinecraftSharedSecret;
using std::byte;
using std::runtime_error;
using std::span;
using std::string;
using std::vector;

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
    require(reencrypted_ciphertext == *original_ciphertext, "Transparent AES-CFB8 re-encryption should reproduce the original ciphertext.");
}

}

int main() {
    test_aes_cfb8_stream();
    test_aes_cfb8_transparent_reencryption();
    return 0;
}
