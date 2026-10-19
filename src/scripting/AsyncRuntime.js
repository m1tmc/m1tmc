(function(native, limits) {
    'use strict';

    const sessions = new Map();
    const waits = new Map();
    const delays = new Map();
    const subscriptions = new Map();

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
            sessionId: packet.sessionId,
            protocolVersion: packet.protocolVersion,
            protocolGeneration: packet.protocolGeneration,
            proxyGeneration: packet.proxyGeneration,
            state: packet.state,
            closed: packet.closed === true
        };
    }

    function same(left, right) {
        return left.sessionId === right.sessionId && left.protocolVersion === right.protocolVersion
            && left.protocolGeneration === right.protocolGeneration && left.proxyGeneration === right.proxyGeneration
            && left.state === right.state;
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
        const entry = {scope: binding, epoch: native.lossEpoch(), timer: 0, settled: false};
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
            entry.finish(!timeout, timeout ? failure('TimeoutError', 'No matching packet arrived before the timeout') : undefined);
        }, duration(milliseconds));
        promise.cancel = () => entry.finish(false, failure('AbortError', 'Operation cancelled'));
        entry.promise = promise;
        collection.set(entry.timer, entry);
        return entry;
    }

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
        for (const collection of [waits, delays]) {
            for (const entry of Array.from(collection.values())) {
                if (entry.scope && entry.scope.sessionId === incoming.sessionId && (incoming.closed || !same(entry.scope, incoming))) {
                    entry.finish(false, failure('SessionInvalidatedError', 'Session closed or protocol context changed'));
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
            entry.finish(false, failure('EventLossError', 'Packet observations were lost; this wait is no longer reliable'));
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
                entry.finish(false, failure('EventLossError', 'Packet observations were lost during this wait'));
                continue;
            }
            if (native.expired(entry.timer)) {
                entry.finish(false, failure('TimeoutError', 'No matching packet arrived before the timeout'));
                continue;
            }
            try {
                const matched = entry.predicate(copy(value));
                if (typeof matched !== 'boolean') {
                    throw new TypeError('Packet predicates must return a boolean, not a promise or another value');
                }
                if (entry.epoch !== native.lossEpoch()) {
                    entry.finish(false, failure('EventLossError', 'Packet observations were lost while matching'));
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
