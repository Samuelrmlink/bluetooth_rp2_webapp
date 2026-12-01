# Android app — BTGW host

A foreground service runs the same Python host as `python3 -m host`, and a
WebView opens `http://127.0.0.1:8080/`. Chaquopy packages that package into
the APK. The gateway pages (`web/index.html`, `web/css/`, `web/js/`) are
copied into the APK at build time. `../btgw_printer/web` is embedded as an
app at `/apps/printer/` and `/printer/` when that directory exists on the
build machine. Settings → Web assets imports another zip; it is unpacked
under the app's files directory and served the same way. Nothing imported
is written to the board.

The phone reaches boards over Wi-Fi, not USB. There is no USB device filter.
mDNS uses a Wi-Fi multicast lock. Cleartext to loopback is allowed.

## Build

JDK 21 (the project compiles to Java 17 bytecode) and Android SDK platform
34, build-tools 34. No NDK. Chaquopy supplies the Python runtime for
`arm64-v8a` and `x86_64`. From `host/android/`:

```bash
export JAVA_HOME=/usr/lib/jvm/java-21-openjdk
echo "sdk.dir=$HOME/android-sdk" > local.properties
./gradlew :app:assembleDebug
```

The debug APK is `app/build/outputs/apk/debug/app-debug.apk`.

The desktop and macOS app is the same `python3 -m host` CLI, not this
Gradle project. macOS is not a separate build.
