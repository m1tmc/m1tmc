// SPDX-License-Identifier: MPL-2.0

import {SessionAnalysis, slotValue} from './packet-analysis.js';

async function watch(packet, state, slot) {
    state.waiting = true;

    try {
        const next = await m1tmc.waitPacket(candidate => {
            const value = slotValue(candidate);

            return candidate.direction === packet.direction && value !== undefined && value !== slot;
        }, {session: packet, timeoutMs: 5000});

        m1tmc.log(`${next.sessionId}: slot ${slot} -> ${slotValue(next)}`);
    } catch (error) {
        if (!['TimeoutError', 'SessionInvalidatedError', 'EventLossError', 'AbortError'].includes(error.name)) {
            throw error;
        }

        m1tmc.log(`${packet.sessionId}: ${error.operation} ${error.name}`);
    } finally {
        state.waiting = false;
    }
}

m1tmc.onPacket(packet => {
    const slot = slotValue(packet);

    if (slot === undefined) {
        return;
    }

    let state;

    try {
        state = m1tmc.sessionState(packet, () => new SessionAnalysis());
    } catch (error) {
        if (error.name !== 'SessionInvalidatedError') {
            throw error;
        }

        return;
    }

    state.observe(slot);

    if (!state.waiting) {
        return watch(packet, state, slot);
    }
});
