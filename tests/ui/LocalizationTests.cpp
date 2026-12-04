// SPDX-License-Identifier: MPL-2.0

#include "TestSupport.hpp"
#include "ui/TuiTestSupport.hpp"
#include "ui/localization/Localization.hpp"
#include "ui/workspaces/TuiConnection.hpp"

#include <nlohmann/json.hpp>

#include <fstream>

namespace {

using m1tmc::Localization;
using m1tmc::test::require;

void test_localization() {
    const auto directory = m1tmc::test::temporary_directory("m1tmc-localization-");
    const auto write_catalog = [&directory](const nlohmann::json& document) {
        std::ofstream output(directory / "test.json", std::ios::binary);
        output << document.dump();
    };
    const Localization english;

    require(english.language() == "en", "English must be the default.");
    require(english.text("tui.no_client") == "No client connected", "Default wording must remain unchanged.");
    require(english.text("tui.clients", {}, 1) == "LISTENING | 1 client connected", "English singular must use one.");
    require(english.text("tui.clients", {}, 0) == "LISTENING | 0 clients connected", "English zero must use other.");
    require(english.text("cli.start_failed", {{"reason", "世界 {reason}"}}) == "m1tmc could not start: 世界 {reason}", "Unicode parameters must be inserted once without recursive expansion.");
    require(english.text("cli.start_failed") == "m1tmc could not start: {reason}", "Missing arguments must remain visible.");
    require(english.text("unknown.key") == "unknown.key", "Unknown keys must remain identifiable.");

    write_catalog({
        {"language", "test"},
        {"plural_rule", "one-other"},
        {"messages", {
            {"tui.home_title", " 世界 — café é: a deliberately long translated workbench heading to exercise terminal wrapping"},
            {"tui.no_client", "接続なし"},
            {"cli.start_failed", "{reason} — échec"},
            {"tui.clients", {{"one", "{count} connexion"}, {"other", "{count} connexions"}}},
            {"tui.resize", "invalid {unexpected}"}
        }}
    });
    const Localization translated("test", directory);

    require(translated.language() == "test" && translated.warning().empty(), "An available catalog must select its language.");
    require(translated.text("tui.no_client") == "接続なし", "Catalog text must preserve Unicode.");
    require(translated.text("cli.start_failed", {{"reason", "例"}}) == "例 — échec", "Translations may reorder named parameters.");
    require(translated.text("cli.mutation_help") == english.text("cli.mutation_help"), "Missing entries must use English.");
    require(translated.text("tui.resize", {{"rows", "18"}, {"columns", "60"}}) == english.text("tui.resize", {{"columns", "60"}, {"rows", "18"}}), "Invalid placeholders must fall back as a whole message.");
    require(translated.text("tui.clients", {}, 2) == "2 connexions", "Translated plurals must receive the count.");

    m1tmc::community_messages() = translated;
    m1tmc::ProxyConnectionAccess access;
    access.settings = m1tmc::default_proxy_settings();
    m1tmc::ProxyConnectionSnapshot snapshot;
    access.snapshot = [&snapshot] { return snapshot; };
    m1tmc::TuiConnection connection(access);
    const auto screen = connection.render(79, 24);

    for (const auto& line : m1tmc::test::screen_lines(screen)) {
        require(m1tmc::test::screen_width(line) <= 79, "Translations must stay within terminal display columns.");
    }

    require(screen.find("世界") != std::string::npos, "The TUI must render a Unicode translated heading.");
    require(screen.find("接続なし") != std::string::npos, "The TUI must render translated connection feedback.");
    require(connection.render(40, 10).find("60 columns x 18 rows") != std::string::npos, "Small-terminal feedback must retain English fallback and parameters.");
    snapshot.state = m1tmc::ProxyConnectionState::Listening;
    connection.refresh({}, 2);
    require(connection.render(99, 24).find("2 connexions") != std::string::npos, "The TUI must use the selected plural catalog for live connection counts.");
    m1tmc::community_messages() = Localization();

    for (const auto language : {"missing", "../test", "", "TEST", "test--tag"}) {
        const Localization fallback(language, directory);
        require(fallback.language() == "en" && !fallback.warning().empty(), "Unavailable and invalid languages must report English fallback.");
        require(fallback.text("tui.no_client") == "No client connected", "Invalid selections must preserve English behavior.");
    }

    write_catalog({{"language", "test"}, {"plural_rule", "other"}, {"messages", {{"tui.clients", {{"other", "{count} 接続"}}}}}});
    require(Localization("test", directory).text("tui.clients", {}, 1) == "1 接続", "An other-only language must use other for one too.");

    write_catalog({{"language", "test"}, {"plural_rule", "other"}, {"messages", {{"cli.start_failed", "{reason} / {reason}"}}}});
    require(Localization("test", directory).text("cli.start_failed", {{"reason", "{reason}"}}) == "{reason} / {reason}", "Parameters may repeat without interpreting replacement text.");

    for (const nlohmann::json& entry : {
        nlohmann::json(""),
        nlohmann::json(42),
        nlohmann::json("{unexpected}"),
        nlohmann::json("{reason"),
        nlohmann::json("reason}"),
        nlohmann::json("{{reason}}"),
        nlohmann::json{{"other", "{reason}"}}
    }) {
        write_catalog({{"language", "test"}, {"plural_rule", "other"}, {"messages", {{"cli.start_failed", entry}}}});
        require(Localization("test", directory).text("cli.start_failed", {{"reason", "raw"}}) == "m1tmc could not start: raw", "Invalid scalar entries must fall back as complete messages.");
    }

    for (const nlohmann::json& entry : {
        nlohmann::json("{count} clients"),
        nlohmann::json{{"other", "{count} clients"}},
        nlohmann::json{{"one", "one"}, {"other", "{count} clients"}},
        nlohmann::json{{"one", "{count} client"}, {"other", ""}},
        nlohmann::json{{"one", "{count} client"}, {"other", 42}},
        nlohmann::json{{"one", "{count} client"}, {"other", "{count} clients"}, {"few", "{count} clients"}}
    }) {
        write_catalog({{"language", "test"}, {"plural_rule", "one-other"}, {"messages", {{"tui.clients", entry}}}});
        const Localization invalid("test", directory);

        for (const auto count : {0U, 1U, 2U}) {
            require(invalid.text("tui.clients", {}, count) == english.text("tui.clients", {}, count), "Invalid plural definitions must fall back with the English rule.");
        }
    }

    write_catalog({{"language", "test"}, {"plural_rule", "other"}, {"messages", {{"tui.clients", {{"other", ""}}}}}});
    require(Localization("test", directory).text("tui.clients", {}, 1) == english.text("tui.clients", {}, 1), "An invalid other-only entry must use the complete English singular fallback.");

    for (const nlohmann::json& language : {
        nlohmann::json("different"),
        nlohmann::json(42),
        nlohmann::json(nullptr),
        nlohmann::json::array({"test"}),
        nlohmann::json{{"tag", "test"}}
    }) {
        write_catalog({{"language", language}, {"plural_rule", "other"}, {"messages", {{"tui.no_client", "translated"}}}});
        const Localization invalid("test", directory);

        require(invalid.language() == "en" && !invalid.warning().empty(), "Invalid catalog identities must report English fallback.");
        require(invalid.text("tui.no_client") == english.text("tui.no_client"), "Rejected catalogs must not supply translated messages.");
    }

    {
        std::ofstream output(directory / "test.json", std::ios::binary);
        output << std::string(1024 * 1024 + 1, ' ');
    }

    require(Localization("test", directory).language() == "en", "Oversized catalogs must respect the bounded reader and fall back.");

    write_catalog({{"language", "test"}, {"plural_rule", "unsupported"}, {"messages", nlohmann::json::object()}});
    require(Localization("test", directory).language() == "en", "Unsupported plural rules must fall back honestly.");

    {
        std::ofstream output(directory / "test.json", std::ios::binary);
        output << "{broken";
    }

    require(!Localization("test", directory).warning().empty(), "Malformed catalogs must report fallback.");

    {
        std::ofstream output(directory / "test.json", std::ios::binary);
        output << "{\"language\":\"test\",\"plural_rule\":\"other\",\"messages\":{\"tui.no_client\":\"" << static_cast<char>(0xff) << "\"}}";
    }

    require(Localization("test", directory).language() == "en", "Invalid UTF-8 must fall back rather than reach the terminal.");
    std::filesystem::remove_all(directory);
}

}

int main() {
    return m1tmc::test::run([] {
        test_localization();
        return 0;
    });
}
