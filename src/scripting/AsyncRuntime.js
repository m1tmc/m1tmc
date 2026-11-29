// SPDX-License-Identifier: MPL-2.0

(function(native, limits) {
    'use strict';

    const sessions = new Map();
    const waits = new Map();
    const delays = new Map();
    const subscriptions = new Map();
    const states = new Map();

    function failure(name, message) {
        const error = new Error(message);
        error.name = name;
        return error;
    }

    function duration(value) {
        if (!Number.isInteger(value) || value < 0 || value > 86400000) {
            throw new RangeError('Duration must be an integer from 0 to 86400000 milliseconds');
        }

        return value;
    }

    function options(value) {
        if (value === undefined) {
            return {};
        }
        if (value === null || typeof value !== 'object') {
            throw new TypeError('Options must be an object');
        }

        return value;
    }

    function identity(packet) {
        return {
            sessionId : packet.sessionId,
            protocolVersion : packet.protocolVersion,
            protocolGeneration : packet.protocolGeneration,
            proxyGeneration : packet.proxyGeneration,
            state : packet.state,
            closed : packet.closed === true
        };
    }

    function same(left, right) {
        return (
            left.sessionId === right.sessionId &&
            left.protocolVersion === right.protocolVersion &&
            left.protocolGeneration === right.protocolGeneration &&
            left.proxyGeneration === right.proxyGeneration &&
            left.state === right.state
        );
    }

    function operationFailure(name, message, entry) {
        const error = failure(name, message + ' (' + entry.kind + (entry.scope ? ', session ' + entry.scope.sessionId : '') + ')');
        error.operation = entry.kind;
        error.sessionId = entry.scope?.sessionId ?? null;
        error.protocolGeneration = entry.scope?.protocolGeneration ?? null;
        error.proxyGeneration = entry.scope?.proxyGeneration ?? null;
        return error;
    }

    function scope(packet, required) {
        if (packet === undefined && !required) {
            return null;
        }
        if (!packet || typeof packet !== 'object' || typeof packet.sessionId !== 'string') {
            throw new TypeError('A session-bound operation requires an observed packet in options.session');
        }

        const result = identity(packet);
        const current = sessions.get(result.sessionId);
        if (!current || current.closed || result.state !== 'play' || result.protocolGeneration === null || !same(current, result)) {
            throw failure('SessionInvalidatedError', 'The observed session or protocol generation is no longer active');
        }

        return result;
    }

    function copy(value) {
        if (value instanceof Uint8Array) {
            return new Uint8Array(value);
        }
        if (Array.isArray(value)) {
            return value.map(copy);
        }
        if (value !== null && typeof value === 'object') {
            const result = {};
            for (const key of Object.keys(value)) {
                result[key] = copy(value[key]);
            }

            return result;
        }

        return value;
    }

    function operation(collection, binding, milliseconds, timeout) {
        let resolve;
        let reject;
        const promise = new Promise((accept, fail) => {
            resolve = accept;
            reject = fail;
        });

        const entry = {
            scope : binding,
            epoch : native.lossEpoch(),
            timer : 0,
            settled : false,
            kind : timeout ? 'waitPacket' : 'delay'
        };
        entry.finish = (accepted, value) => {
            if (entry.settled) {
                return false;
            }

            entry.settled = true;
            native.clear(entry.timer);
            collection.delete(entry.timer);
            if (accepted) {
                resolve(value);
            } else {
                reject(value);
            }

            return true;
        };

        entry.timer = native.schedule(() => {
            const error = timeout ? operationFailure('TimeoutError', 'No matching packet arrived before the timeout', entry) : undefined;
            entry.finish(!timeout, error);
        }, duration(milliseconds));
        promise.cancel = () => entry.finish(false, operationFailure('AbortError', 'Operation cancelled', entry));
        entry.promise = promise;
        collection.set(entry.timer, entry);

        return entry;
    }

    m1tmc.isSessionActive = packet => {
        try {
            scope(packet, true);

            return true;
        } catch (error) {
            if (error?.name === 'SessionInvalidatedError' || error instanceof TypeError) {
                return false;
            }
            throw error;
        }
    };

    m1tmc.sessionState = (packet, factory = () => ({})) => {
        const binding = scope(packet, true);

        if (typeof factory !== 'function') {
            throw new TypeError('sessionState requires an initializer function');
        }

        const existing = states.get(binding.sessionId);
        if (existing) {
            if (existing.initializing) {
                throw new TypeError('Session state initialization is already in progress');
            }

            return existing.value;
        }

        const entry = {initializing : true, value : undefined};
        states.set(binding.sessionId, entry);

        try {
            entry.value = factory();
            entry.initializing = false;
            return entry.value;
        } catch (error) {
            states.delete(binding.sessionId);
            throw error;
        }
    };

    m1tmc.runtimeStats = () => ({
        ...native.runtimeStats(),
        pendingPacketWaits : waits.size,
        sessionStates : states.size,
        observedSessionIdentities : sessions.size
    });

    globalThis.setTimeout = (callback, milliseconds = 0, ...arguments_) => {
        if (typeof callback !== 'function') {
            throw new TypeError('setTimeout requires a function');
        }
        return native.schedule(() => callback(...arguments_), duration(milliseconds));
    };
    globalThis.clearTimeout = native.clear;

    m1tmc.delay = (milliseconds, settings) => {
        const binding = scope(options(settings).session, false);
        return operation(delays, binding, milliseconds, false).promise;
    };

    m1tmc.waitPacket = (predicate, settings) => {
        if (typeof predicate !== 'function') {
            throw new TypeError('waitPacket requires a synchronous predicate');
        }
        if (waits.size >= limits.packetWaits) {
            throw new RangeError('Pending packet wait limit reached');
        }

        const configuration = options(settings);
        const binding = scope(configuration.session, true);
        const entry = operation(waits, binding, configuration.timeoutMs ?? 5000, true);
        entry.predicate = predicate;
        return entry.promise;
    };

    m1tmc.onPacket = (callback, settings) => {
        if (typeof callback !== 'function') {
            throw new TypeError('onPacket requires a function');
        }

        const binding = scope(options(settings).session, false);
        if (!binding) {
            return native.onPacket(callback);
        }

        const remove = native.onPacket(packet => {
            if (same(binding, packet)) {
                return callback(packet);
            }
        });

        const unsubscribe = () => {
            subscriptions.delete(unsubscribe);
            remove();
        };
        subscriptions.set(unsubscribe, binding);

        return unsubscribe;
    };

    function session(packet) {
        if (packet.protocolGeneration === null) {
            return;
        }

        const incoming = identity(packet);
        const previous = sessions.get(incoming.sessionId);
        if (previous && (previous.closed || BigInt(incoming.protocolGeneration) < BigInt(previous.protocolGeneration))) {
            return;
        }
        if (!previous && sessions.size >= limits.sessions) {
            throw new RangeError('Observed session identity limit reached');
        }

        sessions.set(incoming.sessionId, incoming);
        if (incoming.closed || (previous && !same(previous, incoming))) {
            states.delete(incoming.sessionId);
        }

        for (const collection of [waits, delays]) {
            for (const entry of Array.from(collection.values())) {
                if (entry.scope && entry.scope.sessionId === incoming.sessionId && (incoming.closed || !same(entry.scope, incoming))) {
                    entry.finish(false, operationFailure('SessionInvalidatedError', 'Session closed or protocol context changed', entry));
                }
            }
        }

        for (const [remove, binding] of subscriptions) {
            if (binding.sessionId === incoming.sessionId && (incoming.closed || !same(binding, incoming))) {
                remove();
            }
        }
    }

    function loss() {
        for (const entry of Array.from(waits.values())) {
            entry.finish(false, operationFailure('EventLossError', 'Packet observations were lost; this wait is no longer reliable', entry));
        }
    }

    function packet(value, epoch) {
        if (!value.delivery && !value.interception) {
            session(value);
        }
        if (value.origin !== 'received' || value.injected || value.delivery || value.interception || value.decodeError !== null) {
            return;
        }

        const pending = Array.from(waits.values());
        for (const entry of pending) {
            if (entry.settled || !same(entry.scope, value) || epoch < entry.epoch) {
                continue;
            }
            if (entry.epoch !== native.lossEpoch()) {
                entry.finish(false, operationFailure('EventLossError', 'Packet observations were lost during this wait', entry));
                continue;
            }
            if (native.expired(entry.timer)) {
                entry.finish(false, operationFailure('TimeoutError', 'No matching packet arrived before the timeout', entry));
                continue;
            }

            try {
                const matched = entry.predicate(copy(value));
                if (typeof matched !== 'boolean') {
                    throw new TypeError('Packet predicates must return a boolean, not a promise or another value');
                }
                if (entry.epoch !== native.lossEpoch()) {
                    entry.finish(false, operationFailure('EventLossError', 'Packet observations were lost while matching', entry));
                } else if (matched) {
                    entry.finish(true, copy(value));
                }
            } catch (error) {
                entry.finish(false, error);
            }
        }
    }

    return {packet, session, loss};
})
