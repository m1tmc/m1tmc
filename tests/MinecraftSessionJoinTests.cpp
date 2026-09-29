#include "auth/MinecraftSessionJoin.hpp"

#include <stdexcept>
#include <string>

namespace {

using m1tmc::MinecraftSession;
using m1tmc::SessionJoinError;
using m1tmc::join_minecraft_session;
using std::runtime_error;
using std::string;

void require(bool condition, const string& failure_message) {
    if (!condition) {
        throw runtime_error(failure_message);
    }
}

void test_empty_access_token_is_rejected() {
    const MinecraftSession session{"", "1234567890abcdef1234567890abcdef", "Player"};
    const auto result = join_minecraft_session(session, "abcdef");

    require(!result.has_value(), "Session without an access token should be rejected.");
    require(result.error() == SessionJoinError::InvalidSession, "Missing access token should produce InvalidSession.");
}

void test_empty_profile_identifier_is_rejected() {
    const MinecraftSession session{"token", "", "Player"};
    const auto result = join_minecraft_session(session, "abcdef");

    require(!result.has_value(), "Session without a profile identifier should be rejected.");
    require(result.error() == SessionJoinError::InvalidSession, "Missing profile identifier should produce InvalidSession.");
}

void test_empty_server_hash_is_rejected() {
    const MinecraftSession session{"token", "1234567890abcdef1234567890abcdef", "Player"};
    const auto result = join_minecraft_session(session, "");

    require(!result.has_value(), "Session without a server hash should be rejected.");
    require(result.error() == SessionJoinError::InvalidSession, "Missing server hash should produce InvalidSession.");
}

}

int main() {
    test_empty_access_token_is_rejected();
    test_empty_profile_identifier_is_rejected();
    test_empty_server_hash_is_rejected();
    return 0;
}
