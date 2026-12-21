// SPDX-License-Identifier: MPL-2.0

#pragma once

namespace m1tmc {

inline constexpr char CREATE_OBSERVATION_DATABASE[] = R"(
    PRAGMA application_id=1295074372;
    PRAGMA user_version=2;
    CREATE TABLE collection(
        id TEXT PRIMARY KEY, config_json TEXT NOT NULL, started_unix_us INTEGER NOT NULL,
        updated_unix_us INTEGER NOT NULL, state TEXT NOT NULL, reason TEXT NOT NULL, stats_json TEXT NOT NULL
    ) STRICT;
    CREATE TABLE records(
        id INTEGER PRIMARY KEY, collection_id TEXT NOT NULL REFERENCES collection(id),
        timestamp_unix_us INTEGER, elapsed_us INTEGER, session_identity TEXT NOT NULL,
        session_number TEXT NOT NULL, proxy_generation TEXT NOT NULL, protocol INTEGER,
        protocol_generation TEXT, state TEXT, direction TEXT, event_sequence TEXT, origin TEXT NOT NULL,
        packet_id INTEGER, packet_name TEXT, payload_bytes INTEGER, payload_hex TEXT, validation_error TEXT,
        decode_status TEXT, decode_message TEXT, decoded_fields_json TEXT, computed_values_json TEXT,
        record_kind TEXT NOT NULL, UNIQUE(collection_id,event_sequence,record_kind)
    ) STRICT;
    CREATE INDEX records_direction_id ON records(direction,id);
    CREATE INDEX records_packet_id ON records(packet_id,id);
)";

inline constexpr char INSERT_OBSERVATION[] = "INSERT INTO records VALUES(NULL,?,?,?,?,?,?,?,?,?,?,?,'received',?,?,?,?,?,?,?,?,?,?)";

}
