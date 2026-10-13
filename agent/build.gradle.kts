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
}

tasks.jar {
    archiveFileName.set("m1tmc-agent.jar")

    manifest {
        attributes(
            "Premain-Class" to "dev.m1tmc.agent.M1tmcAgent",
            "Agent-Class" to "dev.m1tmc.agent.M1tmcAgent",
            "Can-Retransform-Classes" to "true"
        )
    }

    duplicatesStrategy = DuplicatesStrategy.EXCLUDE

    from(configurations.runtimeClasspath.get().map { dependency ->
        if (dependency.isDirectory) dependency else zipTree(dependency)
    })
}

val agentProtocolTests = tasks.register<JavaExec>("agentProtocolTests") {
    dependsOn(tasks.testClasses)
    javaLauncher.set(javaToolchains.launcherFor { languageVersion.set(JavaLanguageVersion.of(21)) })
    classpath = sourceSets.test.get().runtimeClasspath
    mainClass.set("dev.m1tmc.agent.AgentProtocolTests")
}

tasks.test {
    dependsOn(agentProtocolTests)
    failOnNoDiscoveredTests.set(false)
}
