// SPDX-License-Identifier: MPL-2.0

plugins {
    java
}

repositories {
    mavenCentral()
}

dependencies {
    implementation("net.bytebuddy:byte-buddy:1.18.14")
    implementation("com.google.code.gson:gson:2.11.0") {
        exclude(group = "com.google.errorprone", module = "error_prone_annotations")
    }
}

java {
    toolchain {
        languageVersion.set(JavaLanguageVersion.of(21))
    }
}

tasks.withType<JavaCompile>().configureEach {
    options.release.set(17)
    options.encoding = "UTF-8"
}

tasks.jar {
    archiveFileName.set("m1tmc-agent.jar")
    isPreserveFileTimestamps = false
    isReproducibleFileOrder = true

    manifest {
        attributes(
            "Premain-Class" to "dev.m1tmc.agent.M1tmcAgent",
            "Agent-Class" to "dev.m1tmc.agent.M1tmcAgent",
            "Can-Retransform-Classes" to "true",
            "Multi-Release" to "true"
        )
    }

    duplicatesStrategy = DuplicatesStrategy.EXCLUDE

    from(rootProject.file("../LICENSE")) {
        into("META-INF/m1tmc")
    }

    from("gradle/LICENSE") {
        into("META-INF/m1tmc/gson")
    }

    from(configurations.runtimeClasspath.get().map { dependency ->
        if (dependency.isDirectory) dependency else zipTree(dependency)
    })
}

val agentProtocolTests = tasks.register<JavaExec>("agentProtocolTests") {
    dependsOn(tasks.testClasses, tasks.jar)
    javaLauncher.set(javaToolchains.launcherFor { languageVersion.set(JavaLanguageVersion.of(21)) })
    classpath = files(sourceSets.test.get().output, tasks.jar.flatMap { it.archiveFile })
    jvmArgs("-javaagent:${tasks.jar.get().archiveFile.get().asFile.absolutePath}")
    mainClass.set("dev.m1tmc.agent.AgentProtocolTests")
}

tasks.test {
    dependsOn(agentProtocolTests)
    failOnNoDiscoveredTests.set(false)
}

val clientInputTestAgent = tasks.register<Jar>("clientInputTestAgent") {
    dependsOn(tasks.testClasses)
    archiveFileName.set("input-test-agent.jar")
    destinationDirectory.set(layout.buildDirectory.dir("test-agent"))
    from(sourceSets.test.get().output)
    from("src/test/resources/minecraft")
    manifest {
        attributes("Premain-Class" to "dev.m1tmc.agent.ClientInputTestAgent", "Can-Retransform-Classes" to "true")
    }
}

val clientInputTests = tasks.register<JavaExec>("clientInputTests") {
    dependsOn(tasks.testClasses, tasks.jar, clientInputTestAgent)
    javaLauncher.set(javaToolchains.launcherFor { languageVersion.set(JavaLanguageVersion.of(21)) })
    classpath = files(sourceSets.test.get().output, tasks.jar.flatMap { it.archiveFile })
    jvmArgs("-javaagent:${clientInputTestAgent.get().archiveFile.get().asFile.absolutePath}")
    mainClass.set("dev.m1tmc.agent.ClientInputTests")
}

val clientProvisioningTests = tasks.register<JavaExec>("clientProvisioningTests") {
    dependsOn(tasks.testClasses, tasks.jar)
    classpath = files(sourceSets.test.get().output, tasks.jar.flatMap { it.archiveFile })
    mainClass.set("dev.m1tmc.agent.ClientProvisioningTests")
}

tasks.test {
    dependsOn(clientInputTests, clientProvisioningTests)
}

val fabricRuntimeTests = tasks.register<JavaExec>("fabricRuntimeTests") {
    dependsOn(tasks.testClasses, tasks.jar)
    classpath = files(sourceSets.test.get().output, tasks.jar.flatMap { it.archiveFile })
    mainClass.set("dev.m1tmc.agent.FabricRuntimeTests")
}

val clientRuntimeTestAgent = tasks.register<Jar>("clientRuntimeTestAgent") {
    dependsOn(tasks.testClasses)
    archiveFileName.set("runtime-test-agent.jar")
    destinationDirectory.set(layout.buildDirectory.dir("test-agent"))
    from(sourceSets.test.get().output)
    manifest {
        attributes("Agent-Class" to "dev.m1tmc.agent.ClientRuntimeTests", "Can-Retransform-Classes" to "true")
    }
}

val clientRuntimeTests = tasks.register<JavaExec>("clientRuntimeTests") {
    dependsOn(tasks.testClasses, tasks.jar, clientRuntimeTestAgent)
    javaLauncher.set(javaToolchains.launcherFor { languageVersion.set(JavaLanguageVersion.of(21)) })
    classpath = files(sourceSets.test.get().output, tasks.jar.flatMap { it.archiveFile })
    mainClass.set("dev.m1tmc.agent.ClientRuntimeTests")
    doFirst {
        args(providers.gradleProperty("clientPid").get(), clientRuntimeTestAgent.get().archiveFile.get().asFile.absolutePath)
    }
}

val clientClassLoaderTests = tasks.register<JavaExec>("clientClassLoaderTests") {
    dependsOn(tasks.testClasses, tasks.jar, clientInputTestAgent)
    javaLauncher.set(javaToolchains.launcherFor { languageVersion.set(JavaLanguageVersion.of(21)) })
    classpath = files(sourceSets.test.get().output, tasks.jar.flatMap { it.archiveFile })
    jvmArgs("-javaagent:${clientInputTestAgent.get().archiveFile.get().asFile.absolutePath}=isolated")
    mainClass.set("dev.m1tmc.agent.ClientClassLoaderTests")
}

val clientInputFailureTests = tasks.register<JavaExec>("clientInputFailureTests") {
    dependsOn(tasks.testClasses, tasks.jar, clientInputTestAgent)
    javaLauncher.set(javaToolchains.launcherFor { languageVersion.set(JavaLanguageVersion.of(21)) })
    classpath = files(sourceSets.test.get().output, tasks.jar.flatMap { it.archiveFile })
    jvmArgs("-javaagent:${clientInputTestAgent.get().archiveFile.get().asFile.absolutePath}=incompatible")
    mainClass.set("dev.m1tmc.agent.ClientInputFailureTests")
}

tasks.test {
    dependsOn(fabricRuntimeTests, clientClassLoaderTests, clientInputFailureTests)
}
