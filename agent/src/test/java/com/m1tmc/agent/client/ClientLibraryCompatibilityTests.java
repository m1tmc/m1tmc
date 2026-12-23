// SPDX-License-Identifier: MPL-2.0

package com.m1tmc.agent.client;

import com.m1tmc.agent.artifact.ArtifactCache;
import java.net.URL;
import java.net.URLClassLoader;
import java.nio.file.Paths;

public final class ClientLibraryCompatibilityTests {
    public static void main(String[] args) throws Exception {
        try (URLClassLoader loader = new URLClassLoader(new URL[] {Paths.get(args[0]).toUri().toURL()}, ClassLoader.getSystemClassLoader())) {
            ClientMappingProvisioner provisioner = new ClientMappingProvisioner(Paths.get(args[1]), ArtifactCache::download);
            ClientMappingProvisioner.Resolved resolved = provisioner.resolve(loader);

            if (resolved == null) {
                throw new AssertionError("Verified client mappings must resolve with Minecraft libraries preceding the agent");
            }

            if (resolved.mappings().legacy()) {
                new LegacyAccess(loader, resolved.mappings());
            } else {
                new ModernAccess(loader, resolved.mappings(), resolved.release());
            }

            System.out.println("PASS: automatic client access with game-library precedence: " + resolved.release());
        }
    }
}
