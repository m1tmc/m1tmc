// SPDX-License-Identifier: MPL-2.0

package com.m1tmc.agent.client;

import com.m1tmc.agent.LocalSocket;
import java.io.IOException;
import java.nio.ByteBuffer;
import java.nio.charset.StandardCharsets;
import java.nio.file.Path;
import java.security.MessageDigest;
import java.util.concurrent.ArrayBlockingQueue;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.atomic.AtomicBoolean;
import java.util.concurrent.atomic.AtomicLong;
import java.util.concurrent.atomic.AtomicReference;

public final class ClientInputCapture {
    private static final int INPUT_BYTES = 4 + 32 + 32 + Long.BYTES * 6 + Double.BYTES * 6 + 32;
    static final long TARGET_FRAME_NANOS = TimeUnit.MILLISECONDS.toNanos(150);
    private static final long LEASE_NANOS = TimeUnit.MILLISECONDS.toNanos(150);

    private static final ArrayBlockingQueue<Click> clicks = new ArrayBlockingQueue<>(64);

    private static volatile Credentials credentials;
    private static volatile Context context;
    private static volatile Object loginConnection;

    private static volatile boolean accessFailed;
    private static volatile boolean mouseHook;
    private static volatile boolean disconnectHook;
    private static volatile boolean targetHook;

    private static volatile Grant grant;
    private static volatile ClassLoader clientLoader;
    private static final AtomicReference<Armed> armed = new AtomicReference<>();

    private static volatile Access access;
    private static volatile ClientMappings mappings;
    private static volatile String release;

    private static long sequence;
    private static final AtomicBoolean workerStarted = new AtomicBoolean();
    private static final AtomicLong statusSequence = new AtomicLong();

    private static volatile long failureCode;
    private static Credentials reportedCredentials;
    private static long reportedFlags = -1;
    private static long reportedFailure = -1;
    private static boolean statusAccepted;

    private ClientInputCapture() {
    }

    static void configure(ClientMappings next, String version) {
        release = version;
        accessFailed = false;
        failureCode = 0;
        mappings = next;

        startWorker();
    }

    public static void mappingFailed() {
        hookFailed();
        failureCode = 1;
    }

    static void hookInstalled(boolean mouse) {
        if (mouse) {
            mouseHook = true;
        } else {
            disconnectHook = true;
        }
    }

    static void targetHookInstalled() {
        targetHook = true;
    }

    public static void hookFailed() {
        failureCode = 2;
        accessFailed = true;

        if (access != null) {
            access.clear();
        }

        expireCapture(true);
        context = null;
    }

    public static void login(byte[] fingerprint, byte[] secret, Path socket) throws Exception {
        Credentials login = new Credentials(fingerprint.clone(), MessageDigest.getInstance("SHA-256").digest(secret), socket);
        context = null;
        clicks.clear();
        grant = null;

        loginConnection = null;
        credentials = login;

        armed.set(new Armed(login, null, 0, 0, 0, new AtomicLong(), false));

        startWorker();
    }

    public static void disconnect() {
        credentials = null;
        grant = null;

        if (access != null) {
            access.clear();
        }

        loginConnection = null;
        armed.set(null);
        context = null;
        clicks.clear();
    }

    public static void frame(Object mouse) {
        if (accessFailed || !hooksReady()) {
            return;
        }

        try {
            Access current = access;

            if (current == null) {
                clientLoader = mouse.getClass().getClassLoader();
                return;
            }

            Context next = current.context(mouse);

            if (next != null && !mappings.legacy() && !mappings.preCamera()) {
                current.camera(mouse);
            }

            if (next != null && credentials != null) {
                if (loginConnection != null && loginConnection != next.connection) {
                    disconnect();
                    return;
                }

                loginConnection = next.connection;
            }

            if (next == null) {
                invalidateContext();
                return;
            }

            Armed selection = armed.get();
            Context previous = context != null ? context : selection == null ? null : selection.context;

            if (previous != null && !sameContext(next, previous)) {
                expireCapture(true);
            }

            context = next;
        } catch (Throwable failure) {
            if (access == null) {
                accessFailed = true;
                System.err.println("[m1tmc-agent] Mouse capture unavailable for this client: " + failure);
            }

            invalidateContext();
        }
    }

    public static void legacyFrame(Object renderer, float partialTick) {
        try {
            if (access == null) {
                clientLoader = renderer.getClass().getClassLoader();
            } else if (access instanceof LegacyAccess) {
                Object client = ((LegacyAccess)access).update(renderer, partialTick);
                frame(client);
            } else if (access instanceof ModernAccess && mappings.preCamera()) {
                Object mouse = ((ModernAccess)access).targetingFrame(renderer, partialTick);
                access.camera(mouse);
                frame(mouse);
            }
        } catch (Throwable failure) {
            if (access != null) {
                access.clear();
            }

            invalidateContext();
        }
    }

    public static boolean mouse(Object mouse, long window, int button, int action) {
        Access current = access;
        boolean fresh = !(current instanceof ModernAccess) ||
            !mappings.clientTargets() ||
            ((ModernAccess)current).transition(button, action);

        return capture(mouse, window, button, action, fresh);
    }

    public static boolean button(Object mouse, long window, Object button, int action) {
        Access current = access;

        if (current == null) {
            return false;
        }

        try {
            return mouse(mouse, window, current.button(button), action);
        } catch (Throwable failure) {
            return false;
        }
    }

    public static boolean legacyMouse(Object client) {
        if (!(access instanceof LegacyAccess)) {
            return false;
        }

        try {
            LegacyAccess current = (LegacyAccess)access;

            if (current.context(client) == null) {
                return false;
            }

            int button = current.eventButton();
            boolean pressed = current.eventPressed();
            boolean fresh = current.transition(button, pressed);

            return capture(client, 0, button, pressed ? 1 : 0, fresh);
        } catch (Throwable failure) {
            hookFailed();
            System.err.println("[m1tmc-agent] Legacy mouse capture stopped: " + failure);
            return false;
        }
    }

    private static boolean capture(Object mouse, long window, int button, int action, boolean fresh) {
        if (action != 1 || (button != 0 && button != 1)) {
            return false;
        }

        Armed selection = armed.get();
        Access current = access;

        if (!active(selection) || current == null) {
            return false;
        }

        try {
            Context actual = current.context(mouse);

            if (!sameContext(actual, selection.context) || !current.gameplay(mouse, window)) {
                return false;
            }
        } catch (Throwable failure) {
            return false;
        }

        Armed latest = armed.get();

        if (!active(latest) || latest.revision != selection.revision || latest.request != selection.request) {
            return false;
        }

        try {
            double[][] camera = current.camera(mouse);

            if (!fresh) {
                return true;
            }

            TargetSnapshot view = current.view();
            Grant confirmed = grant;

            if (
                view != null &&
                (confirmed == null ||
                    confirmed.credentials != credentials ||
                    !sameContext(confirmed.view.context, view.context) ||
                    confirmed.world == 0)
            ) {
                return false;
            }

            Click click = new Click(selection, ++sequence, System.currentTimeMillis(), camera, view, confirmed);

            if (!clicks.offer(click)) {
                selection.dropped.incrementAndGet();
            }
        } catch (Throwable failure) {
            selection.dropped.incrementAndGet();
        }

        return true;
    }

    private static boolean hooksReady() {
        return mouseHook && disconnectHook && (mappings == null || (!mappings.legacy() && !mappings.preCamera()) || targetHook);
    }

    static boolean sameContext(Context first, Context second) {
        return first != null &&
            second != null &&
            first.connection == second.connection &&
            first.level == second.level &&
            first.player == second.player;
    }

    private static void invalidateContext() {
        expireCapture(false);
        grant = null;
        clicks.clear();
        context = null;
    }

    private static boolean active(Armed state) {
        return state != null &&
            state.request != 0 &&
            !state.revoked &&
            state.credentials == credentials &&
            System.nanoTime() < state.expires;
    }

    private static void expireCapture(boolean revoke) {
        armed.updateAndGet(state -> state == null ? null : new Armed(state.credentials, revoke ? null : state.context, state.revision, state.request, 0, state.dropped, state.revoked || revoke));

        if (revoke) {
            grant = null;
            clicks.clear();
        }
    }

    private static boolean applyControl(Credentials login, Context game, long revision, long request, long started) {
        if (
            login == null ||
            login != credentials ||
            revision < 0 ||
            request < 0 ||
            (request != 0 && (accessFailed || !hooksReady()))
        ) {
            return false;
        }

        while (true) {
            Armed previous = armed.get();

            if (
                previous == null ||
                previous.credentials != login ||
                revision < previous.revision ||
                (revision == previous.revision && (request != previous.request || previous.revoked))
            ) {
                return false;
            }

            Context current = context;

            if (request != 0 && !sameContext(current, game)) {
                return false;
            }

            Grant confirmed = grant;

            if (
                request != 0 &&
                (mappings.legacy() || (access != null && access.view() != null)) &&
                (confirmed == null ||
                    confirmed.world == 0 ||
                    confirmed.credentials != login ||
                    !sameContext(confirmed.view.context, current))
            ) {
                return false;
            }

            AtomicLong dropped = request != 0 && revision != previous.revision ? new AtomicLong() : previous.dropped;
            Armed next = new Armed(login, game, revision, request, request == 0 ? 0 : started + LEASE_NANOS, dropped, false);

            if (armed.compareAndSet(previous, next)) {
                return true;
            }
        }
    }

    private static void startWorker() {
        if (workerStarted.compareAndSet(false, true)) {
            Thread worker = new Thread(ClientInputCapture::run, "m1tmc-block-selection");
            worker.setDaemon(true);
            worker.start();
        }
    }

    private static void run() {
        while (true) {
            try {
                Click click = clicks.poll(20, TimeUnit.MILLISECONDS);

                if (access == null && mappings != null && clientLoader != null && !accessFailed) {
                    try {
                        access = mappings.legacy() ? new LegacyAccess(clientLoader, mappings) : new ModernAccess(clientLoader, mappings, release);
                        System.err.println("[m1tmc-agent] Mapped Minecraft input access resolved for " + release + "; waiting for hooks and gameplay targeting.");
                    } catch (Throwable failure) {
                        failureCode = 3;
                        accessFailed = true;
                        System.err.println("[m1tmc-agent] Mouse capture unavailable for this client: " + failure);
                    }
                }

                Credentials login = credentials;

                if (login == null) {
                    continue;
                }

                long flags = capabilities();
                boolean ready = !accessFailed && (flags & 127) == 127;
                reportStatus(login, flags, !ready);

                Context game = context;

                if (!ready || game == null) {
                    expireCapture(false);

                    if (mappings != null) {
                        long[] control = exchange(login, null, null);

                        if (control[1] == 0) {
                            applyControl(login, game, control[0], 0, System.nanoTime());
                        }
                    }

                    continue;
                }

                Armed state = armed.get();

                if (
                    login != credentials ||
                    !sameContext(game, context) ||
                    (click != null &&
                        (state == null ||
                            state.revoked ||
                            click.armed.credentials != login ||
                            click.armed.revision != state.revision ||
                            click.armed.request != state.request ||
                            !sameContext(click.armed.context, game)))
                ) {
                    continue;
                }

                long started = System.nanoTime();
                TargetSnapshot view = click != null ? click.view : access.view();

                if ((mappings.legacy() || mappings.clientTargets()) &&
                        (view == null || System.nanoTime() - view.captured >= TARGET_FRAME_NANOS)) {
                    expireCapture(false);
                    continue;
                }

                long[] control = exchange(login, click, view);

                if (view != null && login == credentials && sameContext(view.context, context)) {
                    grant = new Grant(login, view, control[2], control[3], grant);
                }

                applyControl(login, game, control[0], control[1], started);
            } catch (Throwable failure) {
                expireCapture(false);
            }
        }
    }

    private static long capabilities() {
        if (mappings == null) {
            return 0;
        }

        long flags = 1 | (mouseHook ? 2 : 0) | (disconnectHook ? 4 : 0);

        boolean targetReady = (!mappings.legacy() && !mappings.preCamera()) || targetHook;
        flags |= targetReady ? 8 : 0;

        Access current = access;
        flags |= current != null ? 16 : 0;
        flags |= context != null ? 32 : 0;

        TargetSnapshot view = current == null ? null : current.view();

        if ((view != null && System.nanoTime() - view.captured < TARGET_FRAME_NANOS) ||
                (current != null && !mappings.legacy() && !mappings.clientTargets())) {
            flags |= 64;
        }

        return flags;
    }

    private static void reportStatus(Credentials login, long flags, boolean heartbeat) {
        long failure = failureCode;
        boolean changed = reportedCredentials != login || reportedFlags != flags || reportedFailure != failure;

        if (!changed && !heartbeat && statusAccepted) {
            return;
        }

        if (reportedCredentials != login || (reportedFlags & 31) != (flags & 31) || reportedFailure != failure) {
            System.err.println("[m1tmc-agent] Input capabilities for " + release + ": flags=" + flags + ", failure=" + failure);
        }

        reportedCredentials = login;
        reportedFlags = flags;
        reportedFailure = failure;

        ByteBuffer message = ByteBuffer.allocate(124);
        message.put(new byte[]{'M', '1', 'S', '1'}).put(login.fingerprint).put(login.token);
        message.putLong(statusSequence.incrementAndGet()).putLong(flags).putLong(failure);

        if (release != null) {
            message.put(release.getBytes(StandardCharsets.US_ASCII));
        }

        message.position(124);
        message.flip();

        try {
            statusAccepted = LocalSocket.exchange(login.socket, message, 1, 100).get() == 1;
        } catch (IOException unavailable) {
            statusAccepted = false;
        }
    }

    private static long[] exchange(Credentials login, Click click, TargetSnapshot view) throws IOException {
        ByteBuffer message = ByteBuffer.allocate(INPUT_BYTES + (view == null ? 0 : 64));
        message.put(new byte[] {'M', '1', 'I', view == null ? (byte)'2' : (byte)'3'}).put(login.fingerprint).put(login.token);
        message.putLong(click == null ? 0 : click.armed.request);
        message.putLong(click == null ? 0 : click.sequence);
        message.putLong(click == null ? 0 : click.timestamp);

        if (click == null) {
            message.position(message.position() + Double.BYTES * 6);
        } else {
            for (double[] vector : click.ray) {
                for (double component : vector) {
                    message.putDouble(component);
                }
            }
        }

        byte[] version = release.getBytes(StandardCharsets.US_ASCII);
        message.put(version);
        message.position(INPUT_BYTES - Long.BYTES * 3);

        Armed state = armed.get();
        boolean current = state != null && state.credentials == login;
        message.putLong(current ? state.revision : 0);
        message.putLong(current && active(state) ? state.request : 0);
        message.putLong(current ? state.dropped.get() : 0);

        if (view != null) {
            Grant confirmed = click == null ? grant : click.grant;
            long world = confirmed != null && confirmed.credentials == login && sameContext(confirmed.view.context, view.context) ? confirmed.world : 0;
            boolean sameEntity = confirmed != null &&
                confirmed.entityToken == view.entityToken &&
                view.kind == 2 &&
                confirmed.entityId == view.target[0];
            long entity = sameEntity ? confirmed.entity : 0;

            message.putLong(world).putInt(view.dimension).putInt(view.playerId).putInt(view.kind);

            for (int coordinate : view.target) {
                message.putInt(coordinate);
            }

            for (double coordinate : view.point) {
                message.putDouble(coordinate);
            }

            message.putLong(entity);
        }

        message.flip();

        ByteBuffer response = LocalSocket.exchange(login.socket, message, Long.BYTES * (view == null ? 2 : 4), 100);

        return new long[] {response.getLong(), response.getLong(), view == null ? 0 : response.getLong(), view == null ? 0 : response.getLong()};
    }

    private static final class Credentials {
        final byte[] fingerprint;
        final byte[] token;
        final Path socket;

        Credentials(byte[] fingerprint, byte[] token, Path socket) {
            this.fingerprint = fingerprint;
            this.token = token;
            this.socket = socket;
        }
    }

    static final class Context {
        final Object connection;
        final Object level;
        final Object player;

        Context(Object connection, Object level, Object player) {
            this.connection = connection;
            this.level = level;
            this.player = player;
        }
    }

    interface Access {
        Context context(Object input) throws Exception;

        boolean gameplay(Object input, long window) throws Exception;

        double[][] camera(Object input) throws Exception;

        default int button(Object value) throws Exception {
            return -1;
        }

        default TargetSnapshot view() {
            return null;
        }

        default void clear() {
        }
    }

    static final class TargetSnapshot {
        final Context context;
        final double[][] ray;
        final int dimension;
        final int playerId;
        final int kind;
        final int[] target;
        final double[] point;
        final long entityToken;
        final ClientEntityBindings.Binding entityBinding;
        final long captured;

        TargetSnapshot(Context context, double[][] ray, int dimension, int playerId, int kind, int[] target, double[] point, ClientEntityBindings.Binding entityBinding) {
            this.context = context;
            this.ray = ray;
            this.dimension = dimension;
            this.playerId = playerId;
            this.kind = kind;
            this.target = target;
            this.point = point;
            this.entityBinding = entityBinding;
            this.entityToken = entityBinding == null ? 0 : entityBinding.token;
            this.captured = System.nanoTime();
        }
    }

    private static final class Armed {
        final Credentials credentials;
        final Context context;
        final long revision;
        final long request;
        final long expires;
        final AtomicLong dropped;
        final boolean revoked;

        Armed(Credentials credentials, Context context, long revision, long request, long expires, AtomicLong dropped, boolean revoked) {
            this.credentials = credentials;
            this.context = context;
            this.revision = revision;
            this.request = request;
            this.expires = expires;
            this.dropped = dropped;
            this.revoked = revoked;
        }
    }

    private static final class Click {
        final Armed armed;
        final long sequence;
        final long timestamp;
        final double[][] ray;
        final TargetSnapshot view;
        final Grant grant;

        Click(Armed armed, long sequence, long timestamp, double[][] ray, TargetSnapshot view, Grant grant) {
            this.armed = armed;
            this.sequence = sequence;
            this.timestamp = timestamp;
            this.ray = ray;
            this.view = view;
            this.grant = grant;
        }
    }

    private static final class Grant {
        final Credentials credentials;
        final TargetSnapshot view;
        final long world;
        final long entity;
        final long entityToken;
        final int entityId;
        final boolean worldRevoked;

        Grant(Credentials credentials, TargetSnapshot view, long world, long entity, Grant previous) {
            this.credentials = credentials;
            this.view = view;

            boolean sameOwner = previous != null && previous.credentials == credentials && sameContext(previous.view.context, view.context);

            worldRevoked = sameOwner && (previous.worldRevoked || (previous.world != 0 && previous.world != world));
            this.world = worldRevoked ? 0 : world;

            if (view.kind == 2) {
                entityToken = view.entityToken;
                entityId = view.target[0];

                view.entityBinding.acknowledge(entity);
                this.entity = view.entityBinding.confirmedLifetime();
            } else {
                entityToken = sameOwner ? previous.entityToken : 0;
                entityId = sameOwner ? previous.entityId : 0;
                this.entity = sameOwner ? previous.entity : 0;
            }
        }
    }
}
