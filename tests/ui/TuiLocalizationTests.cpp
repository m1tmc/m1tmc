// SPDX-License-Identifier: MPL-2.0

#include "TestSupport.hpp"
#include "control/PacketInspection.hpp"
#include "ui/TuiNavigationTestSupport.hpp"
#include "ui/localization/Localization.hpp"
#include "ui/workspaces/TuiConnection.hpp"
#include "ui/workspaces/TuiEntities.hpp"
#include "ui/workspaces/TuiPacketTesting.hpp"
#include "ui/workspaces/TuiRepeater.hpp"

#include <nlohmann/json.hpp>

#include <fstream>

namespace {

using namespace m1tmc;
using m1tmc::test::require;
using std::string;
using std::string_view;
using std::filesystem::path;

struct Directory {
    path root = test::temporary_directory("m1tmc-tui-language-");

    ~Directory() {
        community_messages() = Localization();
        std::filesystem::remove_all(root);
    }
};

void write_catalog(const path& directory, string_view tag, const nlohmann::json& messages) {
    std::filesystem::create_directories(directory);
    std::ofstream output(directory / (string(tag) + ".json"));
    output << nlohmann::json{{"language", tag}, {"plural_rule", "one-other"}, {"messages", messages}}.dump();
}

void check_frame(const string& frame, std::size_t columns, std::size_t rows) {
    const auto lines = test::screen_lines(frame);
    require(lines.size() <= rows, "Translated frames must fit the available height.");

    for (const auto& line : lines) {
        require(valid_tui_utf8(line), "Clipping must preserve complete UTF-8 characters.");
        require(test::screen_width(line) <= columns, "Translated frames must fit terminal display columns.");
    }
}

void click(TuiConnection& connection, string_view label) {
    const auto frame = connection.render(159, 60);
    const string button = "[" + string(label) + "]";
    auto event = test::mouse_at(frame, frame.contains(button) ? button : label, 0);
    connection.escape(event);
    event.back() = 'm';
    connection.escape(event);
}

void test_language_settings() {
    Directory directory;
    const auto catalogs = directory.root / "translations";
    write_catalog(catalogs, "partial", {{"tui.connection.appearance", "外観 é"}});
    write_catalog(catalogs, "expanded", {
        {"tui.connection.appearance", "外観と表示の設定 é"},
        {"tui.connection.server_address", "とても長いサーバーアドレスの設定欄 é"}
    });
    write_catalog(catalogs, "invalid", nlohmann::json::array());
    write_catalog(catalogs, "UPPER", nlohmann::json::object());
    std::ofstream(catalogs / "broken.json") << "{broken";
    write_catalog(catalogs, "empty", nlohmann::json::object());

    require(Localization::available_languages(catalogs) == std::vector<string>{"en", "empty", "expanded", "partial"}, "Discovery must offer built-in English and valid partial catalogs, sorted by tag.");
    require(Localization::available_languages(directory.root / "absent") == std::vector<string>{"en"}, "English must remain selectable without external catalogs.");

    TerminalLog logs;
    TuiWorkspace workspace({}, {}, {}, {}, {}, {}, logs);
    workspace.set_preferences_file(directory.root / "workbench.json");
    const auto preferences = workspace.preferences_access();
    ProxyConnectionAccess access;
    access.settings = default_proxy_settings();
    access.snapshot = [] { return ProxyConnectionSnapshot{}; };
    unsigned starts = 0;
    unsigned connection_saves = 0;
    access.start = [&](const auto&) -> std::expected<void, string> {
        ++starts;

        return {};
    };
    access.save = [&](const auto&) -> std::expected<void, string> {
        ++connection_saves;

        return {};
    };
    TuiConnection connection(access, preferences);
    connection.configure();
    click(connection, "Appearance");
    click(connection, "expanded");

    require(community_messages().language() == "en" && !std::filesystem::exists(preferences.file), "Choosing a language must stay in the editor until Save and cannot switch a running UI.");
    click(connection, "Discard");
    require(preferences.read().current.language == "en", "Discard must restore the current preference.");

    click(connection, "expanded");
    click(connection, "Save settings");
    const auto saved = load_tui_preferences(preferences.file);
    require(saved && saved->language == "expanded" && preferences.read().current.language == "expanded", "Save must persist the selection through the existing preference owner.");
    require(community_messages().language() == "en" && connection.render(159, 60).contains("Language applies on next launch"), "Saved language changes must report next-launch activation honestly.");
    require(starts == 0 && connection_saves == 0, "Language settings must not start a connection or save unrelated connection settings.");

    community_messages() = Localization(saved->language, catalogs);
    TuiConnection relaunched(access, preferences);
    relaunched.configure();
    require(relaunched.render(159, 60).contains("外観と表示の設定"), "A newly constructed TUI must use the saved catalog for settings categories.");

    for (const auto columns : {79U, 119U, 159U}) {
        check_frame(relaunched.render(columns, 40), columns, 40);
    }

    click(relaunched, "外観と表示の設定");
    click(relaunched, "Defaults");
    click(relaunched, "Save settings");
    require(load_tui_preferences(preferences.file)->language == "en" && community_messages().language() == "expanded", "Appearance defaults must restore English for the next launch without changing the active language.");

    auto invalid = *saved;
    invalid.language = "../escape";
    require(!save_tui_preferences(preferences.file, invalid), "Invalid saved tags must be rejected before persistence.");
    std::ofstream(preferences.file) << R"({"version":1,"packet_colors":false,"panes":{"repeater":{"width_percent":45}}})";
    const auto old_preferences = load_tui_preferences(preferences.file);
    require(old_preferences && old_preferences->language == "en" && !old_preferences->packet_colors && old_preferences->panes.at("repeater").width_percent == 45, "Existing preference files must load with English and retain their appearance values.");
}

void test_translated_workspaces() {
    Directory directory;
    write_catalog(directory.root, "expanded", {
        {"tui.workspace.f1_packets", "F1 封包 é"},
        {"tui.workspace.f2_repeater", "F2 再送とローカル編集"},
        {"tui.workspace.f9_logs", "F9 記録と長い説明を表示するメニュー é"},
        {"tui.workspace.help", "? 説明 é"},
        {"tui.help.application_navigation", "アプリケーションの移動と操作"},
        {"tui.help.current_workflow", "現在の作業 é"},
        {"tui.help.arrows_select_enter_opens_esc_or_returns_to_your", "矢印で選択。Enter で開く。Esc または ? で作業に戻ります。長い説明でも端末の幅に合わせます。"},
        {"tui.repeater.original", "観測した元のパケットから作成したローカル値 é"},
        {"tui.repeater.repeater_local_drafts", {{"one", "{count} 個のローカル編集 — 再送"}, {"other", "{count} 個のローカル編集 — 再送"}}},
        {"tui.mutations.invalid_edit", "無効な編集を調べるための長い状態表示 é"},
        {"tui.mutations.raw_layout", "生のバイト配置の説明 é"},
        {"tui.mutations.unchanged", "変更されていない内容 é"},
        {"tui.mutations.schema_valid", "構造を検証した候補 é"},
        {"tui.mutations.not_run", "まだ実行していないローカル候補 é"},
        {"tui.table.check", "候補の検証結果を表示する見出し é"},
        {"tui.table.state", "現在の状態を示す見出し é"},
        {"tui.byteinspector.offset", "長いオフセット見出し é"},
        {"tui.byteinspector.original", "元のパケット é"},
        {"tui.byteinspector.edited", "編集したパケット é"},
        {"tui.experimentstyle.write_unconfirmed", "書き込みの完了を確認していない状態 é"},
        {"tui.preferences.invalid_language", "invalid {unexpected}"}
    });
    community_messages() = Localization("expanded", directory.root);
    require(community_messages().text("tui.preferences.invalid_language") == "Invalid workbench language preference.", "An invalid translated entry must fall back as a whole message.");

    test::navigation::WorkspaceFixture fixture;
    fixture.sessions.erase(fixture.sessions.begin());
    auto workspace = fixture.workspace(directory.root);
    workspace.refresh();

    for (const auto& [columns, rows] : {std::pair{80U, 24U}, std::pair{120U, 40U}, std::pair{200U, 70U}}) {
        for (const auto key : test::navigation::keys) {
            workspace.escape(key);
            check_frame(workspace.render(columns, rows), columns - 1, rows);
            workspace.key('?');
            check_frame(workspace.render(columns, rows), columns - 1, rows);
            workspace.key('3');
            check_frame(workspace.render(columns, rows), columns - 1, rows);
            workspace.key('?');
        }
    }

    workspace.escape("\x1bOP");
    const auto frame = workspace.render(160, 50);
    auto event = test::mouse_at(frame, "F2 再送とローカル編集", 0);
    workspace.mouse(event);
    event.back() = 'm';
    workspace.mouse(event);
    require(workspace.render(160, 50).contains("0 個のローカル編集"), "Translated navigation labels must retain their mouse hit areas and workspace identity.");

    workspace.escape("\x1bOP");
    workspace.key('n');
    check_frame(workspace.render(80, 24), 79, 24);
    require(workspace.render(160, 50).contains("1 個のローカル編集"), "Draft summaries must substitute counts without translating packet identity.");
    require(fixture.sends == 0 && fixture.interception_commands == 0 && fixture.script_runs == 0, "Browsing translated workspaces and help must not execute operations.");

    TuiByteInspector inspector;
    PacketHistoryEntry inspected{};
    inspected.context = {772, ProtocolState::Play, PacketDirection::ClientToServer};
    inspected.packet = {0x34, {std::byte{0}, std::byte{1}}};
    require(inspector.open(2, inspected, "raw identity"), "The translated byte view must open an ordinary retained packet.");

    for (const auto columns : {79U, 119U, 199U}) {
        const auto bytes = inspector.render(40, columns);
        check_frame(render_tui_page(bytes, columns, 40), columns, 40);
        require(valid_tui_utf8(bytes.primary.heading), "Translated byte-grid headings must preserve UTF-8 before rendering.");
        require(bytes.primary.lines.front().contains("00000000"), "Byte-grid headings must not change raw offsets.");
    }

    PacketDraft draft{};
    draft.id = 1;
    draft.context = {772, ProtocolState::Play, PacketDirection::ClientToServer};
    draft.packet = {0x34, {std::byte{0}, std::byte{1}}};
    draft.original_payload = draft.packet.payload;
    PacketVariantBatch batch;
    batch.source = {draft.id, 0, draft.context, draft.packet};

    for (const auto status : {PacketVariantStatus::Rejected, PacketVariantStatus::Opaque, PacketVariantStatus::Unchanged}) {
        PacketVariant item{};
        item.index = batch.cases.size() + 1;
        item.status = status;
        item.change = "raw evidence {unchanged}";
        batch.cases.push_back(item);
    }

    PacketVariationWorkspaceAccess packet_testing;
    packet_testing.generate = [batch](auto, auto, const auto&) -> std::expected<PacketVariantBatch, string> { return batch; };
    TuiPacketTesting experiment(packet_testing, directory.root);
    experiment.open(2, draft);
    experiment.key('g');
    experiment.key('\r');
    const auto page = experiment.render(40, 120);
    require(page.primary.lines.size() == 3 && page.primary.lines[0].contains("raw evidence {unchanged}"), "Expanded check/state cells must remain bounded and retain raw change evidence.");
    check_frame(render_tui_page(page, 79, 24), 79, 24);
    require(tui_pad_columns("界é", 6) == "界é   " && tui_pad_columns("世界", 3) == "世 ", "Cell padding must use display width and preserve combining characters while clipping wide text.");
}

void test_translated_packet_semantics() {
    Directory directory;
    write_catalog(directory.root, "expanded", {
        {"tui.model.name", "{entry_context} — 名前 é"},
        {"cli.packet.name", "{name} — 名前 é\n"},
        {"cli.packet.structure_complete", "malformed は単なる翻訳: {bytes}/{consumed}\n"},
        {"cli.packet.structure_malformed", "fully decoded は単なる翻訳: {bytes}/{consumed}\n"},
        {"cli.packet.undecoded", "残り {bytes} — @{offset}\n"},
        {"tui.model.payload_preview", "名前に依存しないバイト表示 é"},
        {"tui.mutations.read_only_candidate", "候補 {index} — {batch} 読み取り専用"},
        {"tui.repeater.send_draft_to_server", "草稿 {draft_id} — サーバー — #{session_value_or}?"},
        {"tui.repeater.send_draft_to_client", "草稿 {draft_id} — クライアント — #{session_value_or}?"},
        {"tui.entities.relative_update", " | 相対移動 — 基準 #{sequence}"}
    });
    community_messages() = Localization("expanded", directory.root);
    test::navigation::WorkspaceFixture fixture;
    const auto event = test::navigation::packet(1, 0);
    TuiModel model;
    model.refresh({fixture.sessions.back()}, [&](auto, const auto& filter) { return fixture.history.snapshot(filter); });
    const auto page = model.render(120, 40);
    const auto& panel = page.secondary;

    require(panel.lines.front() == packet_name({event.original.identifier, event.original.payload}, event.original.context) + " — 名前 é", "Packet names must stay raw beside translated labels.");
    require(panel.styles.front().front().tone == TuiTone::Accent && panel.styles.front().front().offset == 0, "Packet name styling must follow its value after parameter reordering.");
    require(panel.lines[3].starts_with("malformed") && panel.styles[3].front().tone == TuiTone::Value, "Structure styling must use decode status rather than translated words.");
    require(panel.divider_row && panel.lines[*panel.divider_row] == "名前に依存しないバイト表示 é", "The byte divider must follow the actual preview row.");

    const PacketHistoryEntry original{1, event.original.context, {event.original.identifier, event.original.payload}, false};
    const auto details = tui_packet_details(original.packet, original.context);
    require(details.styles[1].front().tone == TuiTone::Value, "Shared packet panels must use decode status with translated headings.");
    const auto malformed = tui_packet_details({original.packet.identifier, {}}, original.context);
    require(malformed.styles[1].front().tone == TuiTone::Error, "A translated complete-looking heading must not hide malformed structure.");

    for (const auto columns : {59U, 79U, 119U}) {
        check_frame(render_tui_page(page, columns, 24), columns, 24);
    }

    TuiRepeater repeater(fixture.draft_access());

    for (const auto direction : {PacketDirection::ClientToServer, PacketDirection::ServerToClient}) {
        auto source = original;
        source.context.direction = direction;
        repeater.refresh(2);
        repeater.create(source);
        repeater.key('s');
        const auto prompt = repeater.render(40, 120).prompt;
        require(prompt.contains(direction == PacketDirection::ClientToServer ? "サーバー" : "クライアント"), "Send confirmations must translate the actual destination.");
        repeater.key(27);
    }

    require(fixture.sends == 0, "Translated confirmations must still require explicit send intent.");

    PacketVariantBatch batch;
    batch.id = "raw-batch";
    batch.source = {1, 1, original.context, original.packet};
    PacketVariant item{};
    item.index = 7;
    item.packet = original.packet;
    batch.cases.push_back(item);
    PacketVariationWorkspaceAccess packet_testing;
    packet_testing.generate = [batch](auto, auto, const auto&) -> std::expected<PacketVariantBatch, string> { return batch; };
    TuiPacketTesting experiment(packet_testing, directory.root);
    PacketDraft draft{};
    draft.id = 1;
    draft.context = original.context;
    draft.packet = original.packet;
    experiment.open(2, draft);
    experiment.key('g');
    experiment.key('\r');
    experiment.key('u');
    require(experiment.render(40, 160).title.contains("候補 7 — raw-batch"), "Candidate inspection must translate its title while retaining the batch and case identities.");

    EntityWorkspaceAccess entities;
    entities.snapshot = [](auto, auto, auto) {
        EntitySnapshot snapshot;
        snapshot.enabled = true;
        snapshot.matches = 1;
        EntityRecord entity{};
        entity.id = 42;
        entity.state = EntityState::Spawned;
        entity.position = EntityPosition{};
        entity.position->relative = true;
        entity.position->anchor_sequence = 17;
        snapshot.entries.push_back(entity);

        return snapshot;
    };
    TuiEntities browser(entities);
    browser.open(2);
    browser.key('m');
    require(test::contains_line(browser.render(40, 160).secondary.lines, "相対移動 — 基準 #17"), "Relative position evidence must translate its explanation and retain the anchor sequence.");
}

}

int main() {
    return m1tmc::test::run([] {
        test_language_settings();
        test_translated_workspaces();
        test_translated_packet_semantics();

        return 0;
    });
}
