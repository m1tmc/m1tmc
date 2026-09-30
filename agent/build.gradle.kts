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

    from(
        configurations.runtimeClasspath.get().map {
            if (it.isDirectory) it else zipTree(it)
        }
    )
}
