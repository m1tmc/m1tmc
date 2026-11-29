// SPDX-License-Identifier: MPL-2.0

#include "TestSupport.hpp"
#include "control/EntityAliases.hpp"

#include <nlohmann/json.hpp>

#include <filesystem>
#include <fstream>
#include <iostream>

using m1tmc::EntityAliases;
using m1tmc::EntityAliasServer;
using m1tmc::test::require;
using nlohmann::json;
using std::string;

namespace {

constexpr auto UUID = "01234567-89ab-cdef-0123-456789abcdef";
const EntityAliasServer SERVER{"Example.ORG.", 25565};

struct AliasDirectoryFixture {
    std::filesystem::path path;

    AliasDirectoryFixture() {
        path = m1tmc::test::temporary_directory("m1t-");
    }

    ~AliasDirectoryFixture() {
        std::filesystem::remove_all(path);
    }
};

string read(const std::filesystem::path& file) {
    std::ifstream input(file);

    return string(std::istreambuf_iterator<char>(input), {});
}

void write(const std::filesystem::path& file, const string& text) {
    std::ofstream(file) << text;
}

json document() {
    return {{"version", 1}, {"aliases", json::array({{{"host", "example.org"}, {"port", 25565}, {"uuid", UUID}, {"label", "Home trader"}}})}};
}

void test_keys_and_persistence() {
    AliasDirectoryFixture directory;
    const auto file = directory.path / "nested/entity-aliases.json";
    EntityAliases aliases;

    require(aliases.load(file).has_value() && !std::filesystem::exists(file), "A missing alias file must be a read-only no-op until a label is saved.");
    require(aliases.set(SERVER, UUID, "  Home trader  ").has_value(), "A valid server and observed UUID must save a trimmed alias.");
    require(aliases.find({"example.org", 25565}, "01234567-89AB-CDEF-0123-456789ABCDEF") == "Home trader", "DNS case, a trailing dot and UUID hex case must normalize without DNS requests.");
    require(!aliases.find({"example.org", 25566}, UUID) && !aliases.find({"other.org", 25565}, UUID), "Aliases must not cross host or port boundaries.");
    require(!aliases.find(SERVER, "01234567-89ab-cdef-0123-456789abcdee"), "A reused entity ID with a different UUID must not inherit an alias.");

    EntityAliases restarted;

    require(restarted.load(file).has_value() && restarted.find(SERVER, UUID) == "Home trader", "A fresh workbench instance must restore persisted aliases.");
    require(restarted.set({"other.org", 25565}, UUID, "Other server").has_value(), "The same UUID may have an independent label on another server.");
    require(aliases.set(SERVER, UUID, "商人 🐈").has_value(), "UTF-8 labels must persist without losing another instance's saved aliases.");
    require(aliases.find({"other.org", 25565}, UUID) == "Other server", "Saving must reload other completed writes before replacing the file.");
    require(aliases.set({"[2001:0db8:0:0:0:0:0:1]", 25565}, UUID, "IPv6 trader").has_value() && aliases.find({"2001:db8::1", 25565}, UUID) == "IPv6 trader", "Equivalent IPv6 spellings must share a scope.");
    require(aliases.set(SERVER, UUID, " ").has_value() && !aliases.find(SERVER, UUID), "Saving an empty trimmed label must remove only this server and UUID alias.");
    require(
        restarted.load(file).has_value() &&
        !restarted.find(SERVER, UUID) &&
        restarted.find({"other.org", 25565}, UUID) == "Other server",
        "Removal must survive reopening and preserve other servers."
    );

#ifndef _WIN32
    require((std::filesystem::status(file).permissions() & std::filesystem::perms::all) == (std::filesystem::perms::owner_read | std::filesystem::perms::owner_write), "Saved aliases must use a private file mode.");
#endif

    for (const auto& entry : std::filesystem::directory_iterator(file.parent_path())) {
        require(entry.path() == file, "Atomic alias saves must not leave temporary files behind.");
    }
}

void test_invalid_values_and_write_failures() {
    AliasDirectoryFixture directory;
    const auto file = directory.path / "aliases.json";
    EntityAliases aliases;

    require(aliases.load(file).has_value() && aliases.set(SERVER, UUID, "Kept").has_value(), "Failure tests need a valid initial alias.");

    const auto original = read(file);

    for (const string& label : {
        string(97, 'a'),
        string("bad\nlabel"),
        string("bad\x1b[2J"),
        string("bad\x7f"),
        string("\xc2\x85"),
        string("\xc0\xaf"),
        string("\xed\xa0\x80"),
        string("\xe2\x80\xa8"),
        string("\xe2\x80\xa9")
    }) {
        require(
            !aliases.set(SERVER, UUID, label) &&
            read(file) == original &&
            aliases.find(SERVER, UUID) == "Kept",
            "Invalid, oversized and terminal-control labels must preserve disk and memory."
        );
    }

    for (const string& uuid : {
        string{},
        string("42"),
        string("00000000-0000-0000-0000-000000000000"),
        string("0123456789abcdef0123456789abcdef"),
        string("x1234567-89ab-cdef-0123-456789abcdef")
    }) {
        require(!aliases.set(SERVER, uuid, "No") && read(file) == original, "Missing, nil, malformed and numeric identities must not become persistent keys.");
    }

    for (const EntityAliasServer& server :
        {EntityAliasServer{"", 25565}, {"example.org", 0}, {"bad\nserver", 25565}, {"a:b", 25565}, {"a..b", 25565}, {string(254, 'a'), 25565}}) {
        require(!aliases.set(server, UUID, "No") && read(file) == original, "Invalid server identities must not change saved aliases.");
    }

    write(file, "malformed externally");

    require(
        !aliases.set(SERVER, UUID, "No") &&
        read(file) == "malformed externally" &&
        aliases.find(SERVER, UUID) == "Kept",
        "A newly malformed file must never be overwritten by an older in-memory store."
    );

    std::filesystem::remove(file);
    std::filesystem::create_directory(file);

    require(
        !aliases.set(SERVER, UUID, "No") &&
        std::filesystem::is_directory(file) &&
        aliases.find(SERVER, UUID) == "Kept",
        "Failed saves must not claim success or change visible aliases."
    );

    EntityAliases unavailable;

    require(!unavailable.load({}) && !unavailable.set(SERVER, UUID, "No"), "An unavailable configuration directory must fail explicitly.");
}

void test_bounded_strict_loads() {
    AliasDirectoryFixture directory;
    const auto file = directory.path / "aliases.json";
    auto check = [&](const string& text) {
        write(file, text);
        EntityAliases aliases;

        require(
            !aliases.load(file) &&
            !aliases.find(SERVER, UUID) &&
            !aliases.set(SERVER, UUID, "No") &&
            read(file) == text,
            "Invalid files must load no partial aliases and remain untouched and non-writable."
        );
    };

    check("");
    check("{");
    check(string(2 * 1024 * 1024 + 1, ' '));

    auto value = document();
    value["version"] = 2;

    check(value.dump());

    value = document();
    value["aliases"][0]["port"] = -1;

    check(value.dump());

    value = document();
    value["aliases"][0]["port"] = 65536;

    check(value.dump());

    value = document();
    value["aliases"][0]["port"] = 25565.5;

    check(value.dump());

    value = document();
    value["aliases"][0]["port"] = 1e100;

    check(value.dump());

    value = document();
    value["aliases"][0]["label"] = "\tbad";

    check(value.dump());

    value = document();
    value["aliases"][0]["uuid"] = "unknown";

    check(value.dump());

    value = document();
    value["aliases"].push_back(value["aliases"][0]);
    value["aliases"][1]["host"] = "EXAMPLE.ORG.";

    check(value.dump());

    value = document();
    value["aliases"][0]["host"] = "bad/server";

    check(value.dump());

    value = document();
    value["aliases"].push_back(json::object());

    check(value.dump());

    value = document();
    value["aliases"] = json::array();

    for (std::size_t index = 0; index < m1tmc::MAXIMUM_ENTITY_ALIASES; ++index) {
        value["aliases"].push_back({{"host", "server" + std::to_string(index)}, {"port", 25565}, {"uuid", UUID}, {"label", "Saved"}});
    }

    write(file, value.dump());
    EntityAliases aliases;

    require(aliases.load(file).has_value() && !aliases.set(SERVER, UUID, "No"), "Capacity must be bounded without evicting saved aliases.");
    require(
        aliases.set({"server0", 25565}, UUID, "Updated").has_value() &&
        aliases.set({"server1", 25565}, UUID, "").has_value() &&
        aliases.set(SERVER, UUID, "Now fits").has_value(),
        "Existing aliases must remain editable and removable at capacity."
    );

    value["aliases"].push_back(value["aliases"][0]);

    check(value.dump());
}

}

int main() {
    test_keys_and_persistence();
    test_invalid_values_and_write_failures();
    test_bounded_strict_loads();
    std::cout << "Entity alias tests passed.\n";
}
