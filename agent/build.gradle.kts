// SPDX-License-Identifier: MPL-2.0

plugins {
    java
}

repositories {
    mavenCentral()
}

dependencies {
    implementation("net.bytebuddy:byte-buddy:1.18.14")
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

val clientInputTests = tasks.register<JavaExec>("clientInputTests") {
    dependsOn(tasks.testClasses, tasks.jar)
    javaLauncher.set(javaToolchains.launcherFor { languageVersion.set(JavaLanguageVersion.of(21)) })
    classpath = files(sourceSets.test.get().output, tasks.jar.flatMap { it.archiveFile })
    jvmArgs(
        "-javaagent:${tasks.jar.get().archiveFile.get().asFile.absolutePath}",
        "-Dm1tmc.agent.clientMappings=${layout.projectDirectory.file("src/test/resources/input-mappings.txt").asFile.absolutePath}",
        "-Dm1tmc.agent.clientRelease=input-fixture"
    )
    mainClass.set("dev.m1tmc.agent.ClientInputTests")
}

tasks.test {
    dependsOn(clientInputTests)
}
