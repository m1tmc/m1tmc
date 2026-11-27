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
    implementation("com.kohlschutter.junixsocket:junixsocket-common:2.11.1")
    runtimeOnly("com.kohlschutter.junixsocket:junixsocket-native-common:2.11.1")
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

tasks.compileJava { options.release.set(8) }

val compatibilityTest = sourceSets.create("compatibilityTest") {
    java.srcDir("src/test/java")
    java.include("dev/m1tmc/agent/AgentProtocolTests.java", "dev/m1tmc/agent/ClientInputTests.java",
        "dev/m1tmc/agent/ClientInputTestAgent.java", "dev/m1tmc/agent/ClientInputFailureTests.java",
        "dev/m1tmc/agent/ClientClassLoaderTests.java", "dev/m1tmc/agent/ClientProvisioningTests.java",
        "dev/m1tmc/agent/ClientMappingTests.java", "dev/m1tmc/agent/TestSockets.java",
        "dev/m1tmc/agent/TransportFailureTests.java",
        "dev/m1tmc/agent/LegacyMappingTests.java", "dev/m1tmc/agent/LegacyInputTests.java",
        "dev/m1tmc/agent/ClientLibraryCompatibilityTests.java", "dev/m1tmc/agent/NativeMouseInputTests.java",
        "dev/m1tmc/agent/EarlyGlfwMappingTests.java",
        "dev/m1tmc/agent/ClientInputBytecodeTests.java",
        "dev/m1tmc/agent/LegacyProvisioningTests.java", "dev/m1tmc/agent/FabricLoaderTests.java", "dev/m1tmc/agent/FabricCatalogTests.java",
        "org/lwjgl/input/Mouse.java", "org/lwjgl/opengl/Display.java",
        "dev/m1tmc/agent/fixture/IsolatedEncryption.java")
    resources.srcDir("src/test/resources")
    compileClasspath += sourceSets.main.get().output + configurations.compileClasspath.get()
}

tasks.named<JavaCompile>(compatibilityTest.compileJavaTaskName) { options.release.set(8) }

val compatibilityTestAgent = tasks.register<Jar>("compatibilityTestAgent") {
    dependsOn(compatibilityTest.classesTaskName)
    archiveFileName.set("compatibility-test-agent.jar")
    destinationDirectory.set(layout.buildDirectory.dir("test-agent"))
    from(compatibilityTest.output)
    from("src/test/resources/minecraft")
    manifest {
        attributes("Premain-Class" to "dev.m1tmc.agent.ClientInputTestAgent", "Can-Retransform-Classes" to "true")
    }
}

val compileBootstrap = tasks.register<JavaCompile>("compileBootstrap") {
    javaCompiler.set(javaToolchains.compilerFor { languageVersion.set(JavaLanguageVersion.of(21)) })
    source("src/bootstrap/java")
    classpath = files()
    destinationDirectory.set(layout.buildDirectory.dir("classes/java/bootstrap"))
    options.release.set(8)
}

val compileGeometryExtractor = tasks.register<JavaCompile>("compileGeometryExtractor") {
    javaCompiler.set(javaToolchains.compilerFor { languageVersion.set(JavaLanguageVersion.of(21)) })
    source("../data-generation/ExtractGeometry.java")
    classpath = configurations.compileClasspath.get()
    destinationDirectory.set(layout.buildDirectory.dir("classes/java/geometry"))
    options.release.set(17)
}

tasks.jar {
    dependsOn(compileBootstrap, compileGeometryExtractor)
    from(compileBootstrap.flatMap { it.destinationDirectory })
    from(compileGeometryExtractor.flatMap { it.destinationDirectory })
    archiveFileName.set("m1tmc-agent.jar")
    isPreserveFileTimestamps = false
    isReproducibleFileOrder = true

    manifest {
        attributes(
            "Premain-Class" to "dev.m1tmc.agent.AgentBootstrap",
            "Agent-Class" to "dev.m1tmc.agent.AgentBootstrap",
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

    from("third_party/junixsocket") {
        into("META-INF/m1tmc/junixsocket")
    }
    from("../data-generation") {
        include("LegacyGeometryMappings.json", "ExtractGeometry.java")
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

val agentAttachmentTests = tasks.register<JavaExec>("agentAttachmentTests") {
    dependsOn(tasks.testClasses, tasks.jar, clientInputTestAgent)
    javaLauncher.set(javaToolchains.launcherFor { languageVersion.set(JavaLanguageVersion.of(21)) })
    classpath = files(sourceSets.test.get().output, tasks.jar.flatMap { it.archiveFile })
    jvmArgs("-javaagent:${clientInputTestAgent.get().archiveFile.get().asFile.absolutePath}=artifact")
    mainClass.set("dev.m1tmc.agent.AgentProtocolTests")
    args("--attach")
}

tasks.test { dependsOn(agentAttachmentTests) }

val entityMappingBridgeTests = tasks.register<JavaExec>("entityMappingBridgeTests") {
    dependsOn(tasks.testClasses, tasks.jar)
    classpath = files(sourceSets.test.get().output, tasks.jar.flatMap { it.archiveFile })
    mainClass.set("dev.m1tmc.agent.EntityMappingBridgeTests")
}

tasks.test { dependsOn(entityMappingBridgeTests) }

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

for (family in listOf("historical", "modern")) {
    val familyTests = tasks.register<JavaExec>("${family}InputTests") {
        dependsOn(tasks.testClasses, tasks.jar, clientInputTestAgent)
        classpath = files(sourceSets.test.get().output, tasks.jar.flatMap { it.archiveFile })
        jvmArgs("-javaagent:${clientInputTestAgent.get().archiveFile.get().asFile.absolutePath}=$family")
        mainClass.set("dev.m1tmc.agent.ClientInputTests")
    }
    tasks.test { dependsOn(familyTests) }
}

tasks.register<JavaExec>("clientMappingTests") {
    dependsOn(tasks.testClasses, tasks.jar)
    classpath = files(sourceSets.test.get().output, tasks.jar.flatMap { it.archiveFile })
    providers.gradleProperty("clientLibraries").orNull?.let {
        classpath(files(it.split(File.pathSeparator)))
    }
    mainClass.set("dev.m1tmc.agent.ClientMappingTests")
    doFirst {
        args("--automatic", providers.gradleProperty("clientJar").get(), providers.gradleProperty("mappingCache").get())
    }
}

val agentDistributionTests = tasks.register<JavaExec>("agentDistributionTests") {
    dependsOn(tasks.testClasses, tasks.jar)
    classpath = files(sourceSets.test.get().output, tasks.jar.flatMap { it.archiveFile })
    mainClass.set("dev.m1tmc.agent.AgentDistributionTests")
    args(tasks.jar.get().archiveFile.get().asFile.absolutePath, rootProject.file("..").absolutePath)
}

tasks.test { dependsOn(agentDistributionTests) }

val namedClientProvisioningTests = tasks.register<JavaExec>("namedClientProvisioningTests") {
    dependsOn(tasks.testClasses, tasks.jar)
    classpath = files(sourceSets.test.get().output, tasks.jar.flatMap { it.archiveFile })
    mainClass.set("dev.m1tmc.agent.NamedClientProvisioningTests")
}

tasks.test { dependsOn(namedClientProvisioningTests) }

val compatibilityChecks = listOf(
    Triple("Protocol", "AgentProtocolTests", ""),
    Triple("Input", "ClientInputTests", "historical"),
    Triple("ClassLoader", "ClientClassLoaderTests", "isolated"),
    Triple("Failure", "ClientInputFailureTests", "incompatible"),
    Triple("Provisioning", "ClientProvisioningTests", "")
).map { (name, main, fixture) ->
    tasks.register<Exec>("compatibility${name}Tests") {
        dependsOn(compatibilityTestAgent, tasks.jar)
        doFirst {
            val runtime = providers.gradleProperty("compatibilityJava").get()
            val jar = tasks.jar.get().archiveFile.get().asFile.absolutePath
            val classpath = files(compatibilityTest.output, jar).asPath
            val command = mutableListOf(runtime)
            if (name == "Protocol") {
                command += "-javaagent:$jar"
            } else if (fixture.isNotEmpty()) {
                val family = if (name == "Input") providers.gradleProperty("compatibilityInputFamily").getOrElse(fixture) else fixture
                command += "-javaagent:${compatibilityTestAgent.get().archiveFile.get().asFile.absolutePath}=$family"
            }
            command += listOf("-cp", classpath, "dev.m1tmc.agent.$main")
            commandLine(command)
        }
    }
}

tasks.register("compatibilityTests") { dependsOn(compatibilityChecks) }

val legacyInputChecks = listOf("lwjgl17", "lwjgl18", "lwjgl112", "lwjglFailure").map { family ->
    tasks.register<Exec>("${family}Tests") {
        dependsOn(compatibilityTestAgent, tasks.jar)
        doFirst {
            commandLine(providers.gradleProperty("compatibilityJava").get(),
                "-javaagent:${compatibilityTestAgent.get().archiveFile.get().asFile.absolutePath}=$family",
                "-cp", files(compatibilityTest.output, tasks.jar.get().archiveFile).asPath,
                "dev.m1tmc.agent.LegacyInputTests", if (family == "lwjglFailure") "failure" else "input")
        }
    }
}
tasks.register("legacyInputTests") { dependsOn(legacyInputChecks) }

for (family in listOf("glfwEarly", "glfwTargets", "glfw113", "glfw113Type", "glfw113Failure", "glfwButtons", "glfwNamed", "sdlTargets")) {
    tasks.register<Exec>("${family}Tests") {
        dependsOn(compatibilityTestAgent, tasks.jar)
        doFirst {
            commandLine(providers.gradleProperty("compatibilityJava").get(),
                "-javaagent:${compatibilityTestAgent.get().archiveFile.get().asFile.absolutePath}=$family",
                "-cp", files(compatibilityTest.output, tasks.jar.get().archiveFile).asPath,
                "dev.m1tmc.agent.LegacyInputTests", if (family.endsWith("Failure")) "failure" else "input")
        }
    }
}

val legacyProvisioningTests = tasks.register<JavaExec>("legacyProvisioningTests") {
    dependsOn(tasks.testClasses, tasks.jar)
    classpath = files(sourceSets.test.get().output, tasks.jar.flatMap { it.archiveFile })
    mainClass.set("dev.m1tmc.agent.LegacyProvisioningTests")
}
tasks.test { dependsOn(legacyProvisioningTests) }

val clientArtifactTestAgent = tasks.register<Jar>("clientArtifactTestAgent") {
    dependsOn(compatibilityTest.classesTaskName)
    archiveFileName.set("artifact-test-agent.jar")
    destinationDirectory.set(layout.buildDirectory.dir("test-agent"))
    from(compatibilityTest.output.classesDirs) { exclude("org/lwjgl/**") }
    manifest {
        attributes("Premain-Class" to "dev.m1tmc.agent.ClientInputTestAgent", "Can-Retransform-Classes" to "true")
    }
}

tasks.register<Exec>("fabricLoaderTests") {
    dependsOn(tasks.jar, clientArtifactTestAgent)
    doFirst {
        val runtime = providers.gradleProperty("compatibilityJava").orNull
            ?: javaToolchains.launcherFor { languageVersion.set(JavaLanguageVersion.of(21)) }.get().executablePath.asFile.absolutePath
        val libraries = providers.gradleProperty("fabricLibraries").get().split(File.pathSeparator)
        val classpath = files(clientArtifactTestAgent.get().archiveFile, tasks.jar.get().archiveFile, libraries).asPath
        val command = mutableListOf(runtime, "-javaagent:${clientArtifactTestAgent.get().archiveFile.get().asFile.absolutePath}=artifact",
            "-cp", classpath, "dev.m1tmc.agent.FabricLoaderTests",
            providers.gradleProperty("clientJar").get(), providers.gradleProperty("mappingCache").get())
        if (providers.gradleProperty("fabricProtocolChecks").getOrElse("false").toBoolean()) {
            command += "--protocol"
        }
        commandLine(command)
    }
}

val fabricCatalogTests = tasks.register<JavaExec>("fabricCatalogTests") {
    dependsOn(tasks.testClasses, tasks.jar)
    classpath = files(sourceSets.test.get().output, tasks.jar.flatMap { it.archiveFile })
    mainClass.set("dev.m1tmc.agent.FabricCatalogTests")
}

tasks.test { dependsOn(fabricCatalogTests) }

for ((taskName, main) in listOf("clientLibraryCompatibilityTests" to "ClientLibraryCompatibilityTests",
        "nativeMouseInputTests" to "NativeMouseInputTests")) {
    tasks.register<Exec>(taskName) {
        dependsOn(tasks.jar, clientArtifactTestAgent)
        doFirst {
            val libraries = providers.gradleProperty("clientLibraries").get().split(File.pathSeparator)
            val command = mutableListOf(providers.gradleProperty("compatibilityJava").get())
            if (taskName == "nativeMouseInputTests") {
                command += "-Djava.library.path=${providers.gradleProperty("nativeLibraries").get()}"
                command += "-javaagent:${clientArtifactTestAgent.get().archiveFile.get().asFile.absolutePath}=lwjgl18"
            }
            command += listOf("-cp", files(libraries, clientArtifactTestAgent.get().archiveFile, tasks.jar.get().archiveFile).asPath,
                "dev.m1tmc.agent.$main")
            if (taskName == "nativeMouseInputTests") {
                command += providers.gradleProperty("nativeIpcTest").get()
            } else {
                command += listOf(providers.gradleProperty("clientJar").get(), providers.gradleProperty("mappingCache").get())
            }
            commandLine(command)
        }
    }
}
