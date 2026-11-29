// SPDX-License-Identifier: MPL-2.0

(() => {
    const stringify = JSON.stringify;
    const ownKeys = Reflect.ownKeys;
    const descriptorOf = Object.getOwnPropertyDescriptor;
    const prototypeOf = Object.getPrototypeOf;
    const objectPrototype = Object.prototype;
    const isArray = Array.isArray;
    const finite = Number.isFinite;
    const integer = Number.isInteger;
    const safeInteger = Number.isSafeInteger;
    const TypeFailure = TypeError;
    const RangeFailure = RangeError;

    return value => {
        let count = 0;
        const ancestors = [];

        function encode(value, depth) {
            if (++count > 4096 || depth > 32) {
                throw new RangeFailure('Value nesting or item limit exceeded');
            }
            if (value === null || typeof value === 'string' || typeof value === 'boolean') {
                return stringify(value);
            }
            if (typeof value === 'number' && finite(value) && (!integer(value) || safeInteger(value))) {
                return stringify(value);
            }
            if (typeof value !== 'object') {
                throw new TypeFailure('Values must be finite JSON-compatible data');
            }

            for (let index = 0; index < ancestors.length; ++index) {
                if (ancestors[index] === value) {
                    throw new TypeFailure('Cyclic values cannot cross the call boundary');
                }
            }

            const array = isArray(value);
            if (!array && prototypeOf(value) !== objectPrototype && prototypeOf(value) !== null) {
                throw new TypeFailure('Only arrays and plain objects can cross the call boundary');
            }

            ancestors[ancestors.length] = value;
            const keys = ownKeys(value);
            let items = 0;
            let encoded = array ? '[' : '{';

            for (let index = 0; index < keys.length; ++index) {
                const key = keys[index];
                if (array && key === 'length') {
                    continue;
                }

                const descriptor = descriptorOf(value, key);
                if (
                    typeof key !== 'string' ||
                    !descriptor.enumerable ||
                    descriptor.get ||
                    descriptor.set ||
                    (array && key !== '' + items)
                ) {
                    throw new TypeFailure('Values need ordinary data properties and dense arrays');
                }

                if (items++) {
                    encoded += ',';
                }
                encoded += (array ? '' : stringify(key) + ':') + encode(descriptor.value, depth + 1);
            }

            if (array && items !== value.length) {
                throw new TypeFailure('Sparse arrays are unsupported');
            }

            ancestors.length -= 1;
            return encoded + (array ? ']' : '}');
        }

        return encode(value, 0);
    };
})()
