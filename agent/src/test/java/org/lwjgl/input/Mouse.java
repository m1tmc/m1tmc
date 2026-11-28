// SPDX-License-Identifier: MPL-2.0

package org.lwjgl.input;

import java.util.ArrayDeque;

public final class Mouse {
    public static boolean grabbed = true;
    private static final ArrayDeque<int[]> events = new ArrayDeque<>();
    private static int[] event;

    public static void push(int button, boolean pressed) {
        events.add(new int[] {button, pressed ? 1 : 0});
    }

    public static boolean next() {
        event = events.poll();

        return event != null;
    }

    public static int getEventButton() {
        return event[0];
    }

    public static boolean getEventButtonState() {
        return event[1] != 0;
    }

    public static boolean isGrabbed() {
        return grabbed;
    }
}
