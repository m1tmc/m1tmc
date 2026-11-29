// SPDX-License-Identifier: MPL-2.0

export class SessionAnalysis {
    constructor() {
        this.observations = 0;
        this.lastSlot = null;
        this.waiting = false;
    }

    observe(slot) {
        this.observations += 1;
        this.lastSlot = slot;
    }
}

export function slotValue(packet) {
    if (
        packet.origin !== 'received' ||
        packet.injected ||
        packet.delivery ||
        packet.interception ||
        packet.decodeError !== null ||
        packet.name !== 'held_item_slot' ||
        packet.decoded?.status !== 'complete'
    ) {
        return undefined;
    }

    return packet.decoded.fields.find(field => field.name === 'slotId')?.integer;
}
