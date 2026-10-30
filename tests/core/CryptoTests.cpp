// SPDX-License-Identifier: MPL-2.0

#include "TestSupport.hpp"
#include "codec/Hex.hpp"
#include "crypto/Crypto.hpp"

#include <cstddef>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

using m1tmc::AesCfb8Cipher;
using m1tmc::MinecraftSharedSecret;
using m1tmc::test::require;
using std::byte;
using std::size_t;
using std::span;
using std::string;
using std::vector;

MinecraftSharedSecret create_fixed_shared_secret() {
    MinecraftSharedSecret shared_secret{};

    for (size_t byte_index = 0; byte_index < shared_secret.size(); ++byte_index) {
        shared_secret[byte_index] = static_cast<byte>(byte_index);
    }

    return shared_secret;
}

void test_sha256_digest() {
    const auto bytes = m1tmc::test::packet_bytes("abc");
    const auto digest = m1tmc::sha256_digest(bytes);

    require(digest.has_value(), "SHA-256 must produce a digest through the shared crypto module.");

    std::string encoded;
    m1tmc::append_hex(encoded, *digest);

    require(encoded == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad", "The digest must match the standard independent reference vector.");

    const auto empty = m1tmc::sha256_digest({});

    require(empty.has_value(), "The empty input is valid for a general SHA-256 primitive.");

    encoded.clear();
    m1tmc::append_hex(encoded, *empty);

    require(encoded == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855", "The empty-input digest must match its standard reference vector.");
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

void test_aes_cfb8_wire_bytes_at_every_split() {
    const MinecraftSharedSecret secret = create_fixed_shared_secret();
    vector<byte> plaintext(32);
    for (size_t index = 0; index < plaintext.size(); ++index) {
        plaintext[index] = static_cast<byte>(index);
    }

    const vector<byte> expected_ciphertext{byte{0x0a}, byte{0x22}, byte{0xf7}, byte{0x96}, byte{0xe1}, byte{0xb9}, byte{0x3e}, byte{0x90}, byte{0x32},
        byte{0xcf}, byte{0xf8}, byte{0x04}, byte{0x83}, byte{0x8a}, byte{0xdf}, byte{0xc3}, byte{0xa5}, byte{0xe4}, byte{0xb3}, byte{0xff}, byte{0xdd},
        byte{0x47}, byte{0x10}, byte{0x85}, byte{0x75}, byte{0x53}, byte{0x3e}, byte{0x67}, byte{0x2e}, byte{0xf5}, byte{0xd8}, byte{0xef}};

    for (size_t split = 0; split <= plaintext.size(); ++split) {
        auto encryptor = AesCfb8Cipher::create_encryptor(secret);

        require(encryptor.has_value(), "The fixture encryptor must initialize.");

        const auto first = encryptor->process(span(plaintext).first(split));
        const auto empty = encryptor->process({});
        const auto second = encryptor->process(span(plaintext).subspan(split));

        require(first && empty && second, "Every AES chunk, including an empty chunk, must encrypt.");
        require(first->size() == split && empty->empty(), "CFB8 must preserve byte counts without padding.");

        vector<byte> ciphertext = *first;
        ciphertext.insert(ciphertext.end(), second->begin(), second->end());

        require(ciphertext == expected_ciphertext, "Every chunk boundary must reproduce the expected AES-CFB8 wire bytes.");

        auto decryptor = AesCfb8Cipher::create_decryptor(secret);

        require(decryptor.has_value(), "The fixture decryptor must initialize.");

        const size_t decryption_split = ciphertext.size() - split;
        const auto decrypted_first = decryptor->process(span(ciphertext).first(decryption_split));
        const auto decrypted_second = decryptor->process(span(ciphertext).subspan(decryption_split));

        require(decrypted_first && decrypted_second, "Different decryption chunk boundaries must succeed.");

        vector<byte> recovered = *decrypted_first;
        recovered.insert(recovered.end(), decrypted_second->begin(), decrypted_second->end());

        require(recovered == plaintext, "Every decryption boundary must reproduce the plaintext.");
    }
}

}

int main() {
    test_sha256_digest();
    test_aes_cfb8_stream();
    test_aes_cfb8_transparent_reencryption();
    test_aes_cfb8_wire_bytes_at_every_split();
    return 0;
}
