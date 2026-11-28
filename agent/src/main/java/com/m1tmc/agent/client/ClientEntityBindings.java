// SPDX-License-Identifier: MPL-2.0

package com.m1tmc.agent.client;

import java.io.IOException;
import java.lang.ref.WeakReference;
import java.util.ArrayList;
import java.util.concurrent.atomic.AtomicLong;

final class ClientEntityBindings {
    private static final int MAXIMUM_BINDINGS = 256;

    private final ArrayList<Binding> bindings = new ArrayList<>();
    private WeakReference<Object> world = new WeakReference<>(null);
    private long nextToken;

    Binding bind(Object level, Object entity) throws IOException {
        if (world.get() != level) {
            bindings.clear();
            world = new WeakReference<>(level);
        }

        bindings.removeIf(binding -> binding.entity.get() == null);

        for (Binding binding : bindings) {
            if (binding.entity.get() == entity) {
                return binding;
            }
        }

        if (bindings.size() >= MAXIMUM_BINDINGS) {
            throw new IOException("Client entity selection identity capacity reached");
        }

        Binding binding = new Binding(entity, ++nextToken);
        bindings.add(binding);

        return binding;
    }

    static final class Binding {
        final WeakReference<Object> entity;
        final long token;
        private final AtomicLong lifetime = new AtomicLong();

        Binding(Object entity, long token) {
            this.entity = new WeakReference<>(entity);
            this.token = token;
        }

        void acknowledge(long next) {
            lifetime.updateAndGet(previous -> previous < 0 || (previous != 0 && previous != next) ? -1 : next);
        }

        long confirmedLifetime() {
            return Math.max(0, lifetime.get());
        }
    }
}
