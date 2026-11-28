// SPDX-License-Identifier: MPL-2.0

package com.m1tmc.agent.fixture;

import java.security.Key;
import javax.crypto.Cipher;

public final class IsolatedEncryption {
    public static byte[] encrypt(Key key, byte[] plaintext) throws Exception {
        Cipher cipher = Cipher.getInstance("RSA/ECB/PKCS1Padding");
        cipher.init(Cipher.ENCRYPT_MODE, key);

        return cipher.doFinal(plaintext);
    }
}
