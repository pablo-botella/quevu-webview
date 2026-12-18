#!/bin/sh
# Makes ../quevu_android.dex from the sources in java: quevu-apk looks for
# that name in every package of a program. Needs JAVA_HOME and ANDROID_HOME,
# with platform 36 and build tools 36.1.0.
set -e
cd "$(dirname "$0")"
rm -rf out && mkdir out
"$JAVA_HOME/bin/javac" -Xlint:all,-options,-serial -Werror --release 8 -d out \
    -cp "$ANDROID_HOME/platforms/android-36/android.jar" \
    java/com/quevu/webview/*.java java/org/chromium/support_lib_boundary/*.java
"$JAVA_HOME/bin/java" -cp "$ANDROID_HOME/build-tools/36.1.0/lib/d8.jar" com.android.tools.r8.D8 \
    --release --min-api 26 --lib "$ANDROID_HOME/platforms/android-36/android.jar" --output out \
    $(find out -name '*.class')
mv out/classes.dex ../quevu_android.dex && rm -rf out
