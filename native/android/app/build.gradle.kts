// alinkbetweenscreens's Android app (README.md, Releases):
//   native/android> gradlew assembleRelease -Palbw.sdl2=<SDL2 source> -Palbw.zstd=<zstd source> -Palbw.png=<libpng source>
// The program (native/CMakeLists.txt) is libmain.so, run by SDL's activity (AlbwActivity), with libSDL2.so and
// libshaderc_shared.so (the vertex shader compiler, from the NDK's own shaderc: buildShaderc below). Nothing of
// the game is in it: the native code is built on a PC from the player's dump (Build for Android in alinkbetweenscreens's
// launcher there) and copied into the app's user folder with the game file.
plugins {
    id("com.android.application")
}

// alinkbetweenscreens's version, as the PC builds have it (native/CMakeLists.txt)
val albwVersion: String = Regex("""set\(ALBW_NATIVE_VERSION "([^"]+)"\)""")
    .find(rootProject.file("../CMakeLists.txt").readText())?.groupValues?.get(1) ?: error("no ALBW_NATIVE_VERSION")
val albwVersionCode: Int = albwVersion.split(".").map { it.toIntOrNull() ?: 0 }.let {
    it.getOrElse(0) { 0 } * 10000 + it.getOrElse(1) { 0 } * 100 + it.getOrElse(2) { 0 }
}

fun albwPath(name: String): String {
    val env = "ALBW_" + name.uppercase()
    val value = (project.findProperty("albw.$name") as String?) ?: System.getenv(env)
        ?: error("albw.$name is needed: -Palbw.$name=<folder> (or $env)")
    return file(value).absolutePath.replace('\\', '/')
}
val sdlSource = albwPath("sdl2")
val jobs = (project.findProperty("albw.jobs") as String?) ?: "8"   // this PC resets under all-core builds

android {
    namespace = "io.github.gminustwo.albw"
    compileSdk = 35
    ndkVersion = "27.3.13750724"

    defaultConfig {
        applicationId = "io.github.gminustwo.albw"
        minSdk = 29
        targetSdk = 35
        versionCode = albwVersionCode
        versionName = albwVersion
        ndk {
            abiFilters += listOf("arm64-v8a")   // the native code is built for it (build_module.py --target android-arm64)
        }
        externalNativeBuild {
            cmake {
                arguments(
                    "-DALBW_SDL2_SOURCE=$sdlSource",
                    "-DALBW_ZSTD_SOURCE=${albwPath("zstd")}",
                    "-DALBW_PNG_SOURCE=${albwPath("png")}",
                    "-DANDROID_STL=c++_static",
                    "-DANDROID_SUPPORT_FLEXIBLE_PAGE_SIZES=ON",   // 16 KB pages (Android 15)
                    "-DCMAKE_JOB_POOLS=albw=$jobs",
                    "-DCMAKE_JOB_POOL_COMPILE=albw",
                    "-DCMAKE_JOB_POOL_LINK=albw",
                )
                // the program, and libadrenotools' loader and hooks (a GPU driver the player installed: native/CMakeLists.txt)
                targets("alinkbetweenscreens", "albw_adrenotools", "albw_hook_impl", "albw_main_hook")
            }
        }
    }

    externalNativeBuild {
        cmake {
            path = file("../../CMakeLists.txt")
            version = "3.31.6"
        }
    }

    sourceSets {
        named("main") {
            java.srcDirs("src/main/java", "$sdlSource/android-project/app/src/main/java")   // SDL's Java side
            assets.srcDir(layout.buildDirectory.dir("generated/sysdata-assets"))   // sysdata/ (below)
        }
    }

    // ALBW_ANDROID_KEYSTORE (+ _PASS, _ALIAS): the release key; without it the debug key
    val keystore = System.getenv("ALBW_ANDROID_KEYSTORE")
    signingConfigs {
        if (keystore != null) {
            create("release") {
                storeFile = file(keystore)
                storePassword = System.getenv("ALBW_ANDROID_KEYSTORE_PASS")
                keyAlias = System.getenv("ALBW_ANDROID_KEY_ALIAS") ?: "alinkbetweenscreens"
                keyPassword = System.getenv("ALBW_ANDROID_KEYSTORE_PASS")
            }
        }
    }
    buildTypes {
        release {
            isMinifyEnabled = false
            signingConfig = signingConfigs.findByName("release") ?: signingConfigs.getByName("debug")
        }
    }

    // The native libraries unpacked into the app's native library folder when it is installed: libadrenotools loads its
    // hooks from there by name (a GPU driver the player installed), which it cannot do inside the APK
    packaging {
        jniLibs.useLegacyPackaging = true
    }

    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_17
        targetCompatibility = JavaVersion.VERSION_17
    }
}

// shaderc as the NDK has it (../shaderc/Android.mk): libshaderc_shared.so beside libmain.so, which runtime/pica_vsgen.c
// loads to compile the game's vertex shaders. Without it they ran on the GPU's interpreter, a few frames a second on a
// phone (#37). Built into build/shaderc (a minute or two the first time), again when the NDK or the makefiles change.
val shadercOut = layout.buildDirectory.dir("shaderc").get().asFile
val buildShaderc = tasks.register<Exec>("buildShaderc") {
    val ndk = androidComponents.sdkComponents.ndkDirectory
    val makefiles = file("../shaderc")
    inputs.dir(makefiles)
    inputs.property("ndk", android.ndkVersion)
    outputs.dir(File(shadercOut, "libs"))
    doFirst {
        val windows = System.getProperty("os.name").startsWith("Windows")
        commandLine(
            ndk.get().file(if (windows) "ndk-build.cmd" else "ndk-build").asFile.absolutePath,
            "NDK_PROJECT_PATH=null",
            "APP_BUILD_SCRIPT=" + File(makefiles, "Android.mk").absolutePath,
            "NDK_APPLICATION_MK=" + File(makefiles, "Application.mk").absolutePath,
            "NDK_OUT=" + File(shadercOut, "obj").absolutePath,
            "NDK_LIBS_OUT=" + File(shadercOut, "libs").absolutePath,
            "-j$jobs",
        )
    }
}
android.sourceSets.named("main") { jniLibs.srcDir(File(shadercOut, "libs")) }
tasks.named("preBuild") { dependsOn(buildShaderc) }

// alinkbetweenscreens-<version>-android-arm64.apk, as the release names it
android.applicationVariants.configureEach {
    outputs.configureEach {
        (this as com.android.build.gradle.internal.api.BaseVariantOutputImpl).outputFileName =
            "alinkbetweenscreens-$albwVersion-android-arm64${if (buildType.name == "release") "" else "-" + buildType.name}.apk"
    }
}

// The open-source 3DS system archives (externals/open_source_archives: the Mii data, the bad word list, the font) as the
// APK's assets/sysdata/: the game unpacks them into its user/sysdata/ at its start (native/runtime/sysdata.c)
val sysdataAssets = tasks.register<Copy>("sysdataAssets") {
    from("../../../externals/open_source_archives") { include("*.romfs", "README.md", "OFL-Montserrat.txt") }
    into(layout.buildDirectory.dir("generated/sysdata-assets/sysdata"))
}
tasks.named("preBuild") { dependsOn(sysdataAssets) }
