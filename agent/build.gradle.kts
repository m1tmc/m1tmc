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

tasks.compileJava {
    options.release.set(8)
}

val compileBootstrap = tasks.register<JavaCompile>("compileBootstrap") {
    javaCompiler.set(javaToolchains.compilerFor(java.toolchain))
    source("src/bootstrap/java")
    classpath = files()
    destinationDirectory.set(layout.buildDirectory.dir("classes/java/bootstrap"))
    options.release.set(8)
}

val compileGeometryExtractor = tasks.register<JavaCompile>("compileGeometryExtractor") {
    javaCompiler.set(javaToolchains.compilerFor(java.toolchain))
    source("../data-generation/ExtractGeometry.java")
    classpath = configurations.compileClasspath.get()
    destinationDirectory.set(layout.buildDirectory.dir("classes/java/geometry"))
    options.release.set(17)
}

val compatibilityTest = sourceSets.create("compatibilityTest") {
    java.srcDir("src/test/java")
    java.include(
        "com/m1tmc/agent/AgentProtocolTests.java",
        "com/m1tmc/agent/client/ClientInputTests.java",
        "com/m1tmc/agent/client/ClientInputTestAgent.java",
        "com/m1tmc/agent/client/ClientInputFailureTests.java",
        "com/m1tmc/agent/client/ClientClassLoaderTests.java",
        "com/m1tmc/agent/client/ClientProvisioningTests.java",
        "com/m1tmc/agent/client/ClientMappingTests.java",
        "com/m1tmc/agent/TestSockets.java",
        "com/m1tmc/agent/client/TransportFailureTests.java",
        "com/m1tmc/agent/client/LegacyMappingTests.java",
        "com/m1tmc/agent/client/LegacyInputTests.java",
        "com/m1tmc/agent/client/LegacyInputMappings.java",
        "com/m1tmc/agent/client/ClientLibraryCompatibilityTests.java",
        "com/m1tmc/agent/client/NativeMouseInputTests.java",
        "com/m1tmc/agent/client/EarlyGlfwMappingTests.java",
        "com/m1tmc/agent/client/ClientInputBytecodeTests.java",
        "com/m1tmc/agent/client/LegacyProvisioningTests.java",
        "com/m1tmc/agent/client/FabricLoaderTests.java",
        "com/m1tmc/agent/client/FabricCatalogTests.java",
        "org/lwjgl/input/Mouse.java",
        "org/lwjgl/opengl/Display.java",
        "com/m1tmc/agent/fixture/IsolatedEncryption.java"
    )

    resources.srcDir("src/test/resources")
    compileClasspath += sourceSets.main.get().output + configurations.compileClasspath.get()
}

tasks.named<JavaCompile>(compatibilityTest.compileJavaTaskName) {
    options.release.set(8)
}

val communityVersion = Regex("""project\(m1tmc VERSION (\d+\.\d+\.\d+) LANGUAGES CXX\)""")
    .find(providers.fileContents(layout.projectDirectory.file("../CMakeLists.txt")).asText.get())
    ?.groupValues?.get(1) ?: error("Missing Community project version")

tasks.jar {
    dependsOn(compileBootstrap, compileGeometryExtractor)
    from(compileBootstrap.flatMap { it.destinationDirectory })
    from(compileGeometryExtractor.flatMap { it.destinationDirectory })
    archiveFileName.set("m1tmc-agent.jar")
    isPreserveFileTimestamps = false
    isReproducibleFileOrder = true

    manifest {
        attributes(
            "Implementation-Title" to "m1tmc Java agent",
            "Implementation-Version" to communityVersion,
            "Premain-Class" to "com.m1tmc.agent.AgentBootstrap",
            "Agent-Class" to "com.m1tmc.agent.AgentBootstrap",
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

    from(configurations.runtimeClasspath.map { dependencies ->
        dependencies.map { if (it.isDirectory) it else zipTree(it) }
    })
}

val clientInputTestAgent = tasks.register<Jar>("clientInputTestAgent") {
    dependsOn(tasks.testClasses)
    archiveFileName.set("input-test-agent.jar")
    destinationDirectory.set(layout.buildDirectory.dir("test-agent"))
    from(sourceSets.test.get().output)
    from("src/test/resources/minecraft")

    manifest {
        attributes("Premain-Class" to "com.m1tmc.agent.client.ClientInputTestAgent", "Can-Retransform-Classes" to "true")
    }
}

val compatibilityTestAgent = tasks.register<Jar>("compatibilityTestAgent") {
    dependsOn(compatibilityTest.classesTaskName)
    archiveFileName.set("compatibility-test-agent.jar")
    destinationDirectory.set(layout.buildDirectory.dir("test-agent"))
    from(compatibilityTest.output)
    from("src/test/resources/minecraft")

    manifest {
        attributes("Premain-Class" to "com.m1tmc.agent.client.ClientInputTestAgent", "Can-Retransform-Classes" to "true")
    }
}

val clientArtifactTestAgent = tasks.register<Jar>("clientArtifactTestAgent") {
    dependsOn(compatibilityTest.classesTaskName)
    archiveFileName.set("artifact-test-agent.jar")
    destinationDirectory.set(layout.buildDirectory.dir("test-agent"))
    from(compatibilityTest.output.classesDirs) {
        exclude("org/lwjgl/**")
    }

    manifest {
        attributes("Premain-Class" to "com.m1tmc.agent.client.ClientInputTestAgent", "Can-Retransform-Classes" to "true")
    }
}

val clientRuntimeTestAgent = tasks.register<Jar>("clientRuntimeTestAgent") {
    dependsOn(tasks.testClasses)
    archiveFileName.set("runtime-test-agent.jar")
    destinationDirectory.set(layout.buildDirectory.dir("test-agent"))
    from(sourceSets.test.get().output)

    manifest {
        attributes("Agent-Class" to "com.m1tmc.agent.client.ClientRuntimeTests", "Can-Retransform-Classes" to "true")
    }
}

tasks.withType<JavaExec>().configureEach {
    dependsOn(tasks.testClasses, tasks.jar)
    javaLauncher.set(javaToolchains.launcherFor(java.toolchain))
    classpath = files(sourceSets.test.get().output, tasks.jar.flatMap { it.archiveFile })
}

val agentProtocolTests = tasks.register<JavaExec>("agentProtocolTests") {
    jvmArgs("-javaagent:${tasks.jar.get().archiveFile.get().asFile.absolutePath}")
    mainClass.set("com.m1tmc.agent.AgentProtocolTests")
}

val agentAttachmentTests = tasks.register<JavaExec>("agentAttachmentTests") {
    dependsOn(clientInputTestAgent)
    jvmArgs("-javaagent:${clientInputTestAgent.get().archiveFile.get().asFile.absolutePath}=artifact")
    mainClass.set("com.m1tmc.agent.AgentProtocolTests")
    args("--attach")
}

val agentDistributionTests = tasks.register<JavaExec>("agentDistributionTests") {
    mainClass.set("com.m1tmc.agent.AgentDistributionTests")
    args(tasks.jar.get().archiveFile.get().asFile.absolutePath, rootProject.file("..").absolutePath, communityVersion)
}

val clientInputTests = tasks.register<JavaExec>("clientInputTests") {
    dependsOn(clientInputTestAgent)
    jvmArgs("-javaagent:${clientInputTestAgent.get().archiveFile.get().asFile.absolutePath}")
    mainClass.set("com.m1tmc.agent.client.ClientInputTests")
}

val clientClassLoaderTests = tasks.register<JavaExec>("clientClassLoaderTests") {
    dependsOn(clientInputTestAgent)
    jvmArgs("-javaagent:${clientInputTestAgent.get().archiveFile.get().asFile.absolutePath}=isolated")
    mainClass.set("com.m1tmc.agent.client.ClientClassLoaderTests")
}

val clientInputFailureTests = tasks.register<JavaExec>("clientInputFailureTests") {
    dependsOn(clientInputTestAgent)
    jvmArgs("-javaagent:${clientInputTestAgent.get().archiveFile.get().asFile.absolutePath}=incompatible")
    mainClass.set("com.m1tmc.agent.client.ClientInputFailureTests")
}

val inputFamilyTests = listOf("historical", "modern").map { family ->
    tasks.register<JavaExec>("${family}InputTests") {
        dependsOn(clientInputTestAgent)
        jvmArgs("-javaagent:${clientInputTestAgent.get().archiveFile.get().asFile.absolutePath}=$family")
        mainClass.set("com.m1tmc.agent.client.ClientInputTests")
    }
}

val clientProvisioningTests = tasks.register<JavaExec>("clientProvisioningTests") {
    mainClass.set("com.m1tmc.agent.client.ClientProvisioningTests")
}

val namedClientProvisioningTests = tasks.register<JavaExec>("namedClientProvisioningTests") {
    mainClass.set("com.m1tmc.agent.client.NamedClientProvisioningTests")
}

val legacyProvisioningTests = tasks.register<JavaExec>("legacyProvisioningTests") {
    mainClass.set("com.m1tmc.agent.client.LegacyProvisioningTests")
}

val entityMappingBridgeTests = tasks.register<JavaExec>("entityMappingBridgeTests") {
    mainClass.set("com.m1tmc.agent.client.EntityMappingBridgeTests")
}

val fabricRuntimeTests = tasks.register<JavaExec>("fabricRuntimeTests") {
    mainClass.set("com.m1tmc.agent.client.FabricRuntimeTests")
}

val fabricCatalogTests = tasks.register<JavaExec>("fabricCatalogTests") {
    mainClass.set("com.m1tmc.agent.client.FabricCatalogTests")
}

tasks.test {
    dependsOn(
        agentProtocolTests,
        agentAttachmentTests,
        agentDistributionTests,
        clientInputTests,
        clientClassLoaderTests,
        clientInputFailureTests,
        inputFamilyTests,
        clientProvisioningTests,
        namedClientProvisioningTests,
        legacyProvisioningTests,
        entityMappingBridgeTests,
        fabricRuntimeTests,
        fabricCatalogTests
    )

    failOnNoDiscoveredTests.set(false)
}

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

            command += listOf("-cp", classpath, "com.m1tmc.agent.${if (name == "Protocol") "" else "client."}$main")

            commandLine(command)
        }
    }
}

tasks.register("compatibilityTests") {
    dependsOn(compatibilityChecks)
}

val legacyInputChecks = listOf("lwjgl17", "lwjgl18", "lwjgl112", "lwjglFailure").map { family ->
    tasks.register<Exec>("${family}Tests") {
        dependsOn(compatibilityTestAgent, tasks.jar)

        doFirst {
            commandLine(
                providers.gradleProperty("compatibilityJava").get(),
                "-javaagent:${compatibilityTestAgent.get().archiveFile.get().asFile.absolutePath}=$family",
                "-cp",
                files(compatibilityTest.output, tasks.jar.get().archiveFile).asPath,
                "com.m1tmc.agent.client.LegacyInputTests",
                if (family == "lwjglFailure") "failure" else "input"
            )
        }
    }
}

tasks.register("legacyInputTests") {
    dependsOn(legacyInputChecks)
}

for (family in listOf("glfwEarly", "glfwTargets", "glfw113", "glfw113Type", "glfw113Failure", "glfwButtons", "glfwNamed", "sdlTargets")) {
    tasks.register<Exec>("${family}Tests") {
        dependsOn(compatibilityTestAgent, tasks.jar)

        doFirst {
            commandLine(
                providers.gradleProperty("compatibilityJava").get(),
                "-javaagent:${compatibilityTestAgent.get().archiveFile.get().asFile.absolutePath}=$family",
                "-cp",
                files(compatibilityTest.output, tasks.jar.get().archiveFile).asPath,
                "com.m1tmc.agent.client.LegacyInputTests",
                if (family.endsWith("Failure")) "failure" else "input"
            )
        }
    }
}

tasks.register<JavaExec>("clientMappingTests") {
    providers.gradleProperty("clientLibraries").orNull?.let {
        classpath(files(it.split(File.pathSeparator)))
    }

    mainClass.set("com.m1tmc.agent.client.ClientMappingTests")

    doFirst {
        args("--automatic", providers.gradleProperty("clientJar").get(), providers.gradleProperty("mappingCache").get())
    }
}

tasks.register<Exec>("fabricLoaderTests") {
    dependsOn(tasks.jar, clientArtifactTestAgent)

    doFirst {
        val runtime = providers.gradleProperty("compatibilityJava").orNull
            ?: javaToolchains.launcherFor(java.toolchain).get().executablePath.asFile.absolutePath
        val libraries = providers.gradleProperty("fabricLibraries").get().split(File.pathSeparator)
        val classpath = files(clientArtifactTestAgent.get().archiveFile, tasks.jar.get().archiveFile, libraries).asPath
        val command = mutableListOf(
            runtime,
            "-javaagent:${clientArtifactTestAgent.get().archiveFile.get().asFile.absolutePath}=artifact",
            "-cp",
            classpath,
            "com.m1tmc.agent.client.FabricLoaderTests",
            providers.gradleProperty("clientJar").get(),
            providers.gradleProperty("mappingCache").get()
        )

        if (providers.gradleProperty("fabricProtocolChecks").getOrElse("false").toBoolean()) {
            command += "--protocol"
        }

        commandLine(command)
    }
}

val artifactChecks = listOf(
    "clientLibraryCompatibilityTests" to "ClientLibraryCompatibilityTests",
    "nativeMouseInputTests" to "NativeMouseInputTests"
)

for ((taskName, main) in artifactChecks) {
    tasks.register<Exec>(taskName) {
        dependsOn(tasks.jar, clientArtifactTestAgent)

        doFirst {
            val libraries = providers.gradleProperty("clientLibraries").get().split(File.pathSeparator)
            val command = mutableListOf(providers.gradleProperty("compatibilityJava").get())

            if (taskName == "nativeMouseInputTests") {
                command += "-Djava.library.path=${providers.gradleProperty("nativeLibraries").get()}"
                command += "-javaagent:${clientArtifactTestAgent.get().archiveFile.get().asFile.absolutePath}=lwjgl18"
            }

            command += listOf(
                "-cp",
                files(libraries, clientArtifactTestAgent.get().archiveFile, tasks.jar.get().archiveFile).asPath,
                "com.m1tmc.agent.client.$main"
            )

            if (taskName == "nativeMouseInputTests") {
                command += providers.gradleProperty("nativeIpcTest").get()
            } else {
                command += listOf(providers.gradleProperty("clientJar").get(), providers.gradleProperty("mappingCache").get())
            }

            commandLine(command)
        }
    }
}

val clientRuntimeTests = tasks.register<JavaExec>("clientRuntimeTests") {
    dependsOn(clientRuntimeTestAgent)
    mainClass.set("com.m1tmc.agent.client.ClientRuntimeTests")

    doFirst {
        args(providers.gradleProperty("clientPid").get(), clientRuntimeTestAgent.get().archiveFile.get().asFile.absolutePath)
    }
}
