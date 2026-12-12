import java.io.IOException

plugins {
    alias(libs.plugins.android.application)
    alias(libs.plugins.kotlin.android)
    alias(libs.plugins.kotlin.compose)
    alias(libs.plugins.kotlin.serialization)
}

fun String.runCommand(workingDir: File = File(".")): String? {
    try {
        val proc = ProcessBuilder(*trim().split("\\s".toRegex()).toTypedArray())
            .directory(workingDir)
            .redirectOutput(ProcessBuilder.Redirect.PIPE)
            .redirectError(ProcessBuilder.Redirect.PIPE)
            .start()
        proc.waitFor(1, TimeUnit.MINUTES)
        return proc.inputStream.bufferedReader().readText()
    } catch (e: IOException) {
        e.printStackTrace()
        return null
    }
}

fun getGitHash(): String? = "git log --format=%h -1".runCommand()?.trim()

val versionMajor: String? = System.getenv("EMULATOR_VERSION_MAJOR")
val versionMinor: String? = System.getenv("EMULATOR_VERSION_MINOR")

fun getVersionName(): String {
    if (versionMajor != null && versionMinor != null)
        return "$versionMajor.$versionMinor"
    return getGitHash() ?: "1.0"
}

fun getVersionCode(): Int = System.getenv("VERSION_CODE")?.toIntOrNull() ?: 1

android {
    namespace = "info.cemu.cemu"
    compileSdk = 35
    ndkVersion = "26.1.10909125"
    defaultConfig {
        applicationId = "info.cemu.cemu"
        minSdk = 31
        targetSdk = 35
        versionCode = getVersionCode()
        versionName = getVersionName()
        testInstrumentationRunner = "androidx.test.runner.AndroidJUnitRunner"
    }
    packaging {
        jniLibs.useLegacyPackaging = true
    }
    val keystoreFilePath: String? = System.getenv("ANDROID_KEYSTORE_FILE")
    signingConfigs {
        // Fixed key for test builds without release signing secrets (CI builds of forks).
        // The default debug key is generated per machine, so every CI build would have a different
        // signature and Android would refuse to update the installed app. This key is public and only
        // meant for test builds.
        create("ciTestSigningConfig") {
            storeFile = file("ci-test.keystore")
            storePassword = "cemu-ci-test"
            keyAlias = "cemu-ci"
            keyPassword = "cemu-ci-test"
        }
        if (keystoreFilePath != null) {
            create("releaseSigningConfig") {
                storeFile = file(keystoreFilePath)
                storePassword = System.getenv("ANDROID_KEY_STORE_PASSWORD")
                keyAlias = System.getenv("ANDROID_KEY_ALIAS")
                keyPassword = System.getenv("ANDROID_KEY_STORE_PASSWORD")
            }
        }
    }
    androidComponents {
        beforeVariants { variantBuilder ->
            if (variantBuilder.name == "release") {
                variantBuilder.enable = false
            }
        }
    }
    buildTypes {
        debug {
            applicationIdSuffix = ".debug"
        }
        create("githubRelease") {
            initWith(getByName("release"))
            isMinifyEnabled = true
            proguardFiles(
                getDefaultProguardFile("proguard-android-optimize.txt"),
                "proguard-rules.pro"
            )
            // Always build the native library optimized. Without a release keystore
            // (e.g. forks without signing secrets) the APK is signed with the fixed test key
            // so that each new build installs as an update, and the emulator core stays a Release build.
            signingConfig = if (keystoreFilePath != null)
                signingConfigs.getByName("releaseSigningConfig")
            else
                signingConfigs.getByName("ciTestSigningConfig")
            externalNativeBuild {
                cmake {
                    arguments.add("-DCMAKE_BUILD_TYPE=Release")
                }
            }
        }
    }
    compileOptions {
        sourceCompatibility(JavaVersion.VERSION_17)
        targetCompatibility(JavaVersion.VERSION_17)
    }
    externalNativeBuild {
        cmake {
            version = "3.22.1"
            path = file("../../../CMakeLists.txt")
        }
    }
    val versionArguments = if (versionMajor != null && versionMinor != null)
        arrayOf(
            "-DEMULATOR_VERSION_MAJOR=$versionMajor",
            "-DEMULATOR_VERSION_MINOR=$versionMinor"
        ) else emptyArray()
    val cmakeArguments = arrayOf(
        "-DANDROID_STL=c++_shared",
        "-DENABLE_VCPKG=ON",
        "-DVCPKG_TARGET_ANDROID=ON",
        "-DENABLE_SDL=OFF",
        "-DENABLE_WXWIDGETS=OFF",
        "-DENABLE_OPENGL=OFF",
        "-DENABLE_BLUEZ=OFF",
        "-DBUNDLE_SPEEX=ON",
        "-DENABLE_DISCORD_RPC=OFF",
        "-DENABLE_NSYSHID_LIBUSB=OFF",
        "-DENABLE_WAYLAND=OFF",
        "-DENABLE_HIDAPI=OFF"
    ) + versionArguments
    defaultConfig {
        externalNativeBuild {
            cmake {
                arguments.addAll(cmakeArguments)
                abiFilters("arm64-v8a")
            }
        }
    }
    buildFeatures {
        buildConfig = true
        dataBinding = true
        viewBinding = true
        compose = true
    }
    kotlinOptions {
        jvmTarget = "17"
    }
}

dependencies {
    implementation(libs.androidx.lifecycle.runtime.ktx)
    implementation(libs.kotlinx.serialization.json)
    implementation(libs.androidx.activity.compose)
    implementation(platform(libs.androidx.compose.bom))
    implementation(libs.androidx.ui)
    implementation(libs.androidx.ui.graphics)
    implementation(libs.androidx.ui.tooling.preview)
    implementation(libs.androidx.compose.material3)
    androidTestImplementation(platform(libs.androidx.compose.bom))
    androidTestImplementation(libs.androidx.ui.test.junit4)
    debugImplementation(libs.androidx.ui.tooling)
    debugImplementation(libs.androidx.ui.test.manifest)
    implementation(libs.okhttp)
    implementation(libs.okhttp.coroutines)
    implementation(libs.androidx.appcompat)
    implementation(libs.material)
    implementation(libs.androidx.navigation.fragment)
    implementation(libs.androidx.navigation.compose)
    implementation(libs.androidx.navigation.ui)
    implementation(libs.androidx.legacy.support.v4)
    implementation(libs.androidx.lifecycle.viewmodel.ktx)
    implementation(libs.androidx.core.ktx)
    testImplementation(libs.junit)
    androidTestImplementation(libs.androidx.junit)
    androidTestImplementation(libs.androidx.espresso.core)
}
