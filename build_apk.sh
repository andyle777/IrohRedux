#!/bin/bash
# build_apk.sh <version> <version-code> [out-dir]
# Manual APK build (no Gradle daemon): aapt2 + javac + d8 + zipalign + apksigner.
# Assumes the payload for <version> is already staged by stage_payload.sh
# (assets + jniLibs in the project) and the tree is untouched.
# Out dir defaults to ~/workspace/iroh-redux-releases/<version>; the
# 1.1.1 patched rebuild goes to .../1.1.1-patched/ instead, so the
# original release assets stay identifiable.
#
# 1.1.1 patch (Fix Spec 2.6, Fix B): the Node runtime ships as
# lib/arm64-v8a/libnode.so and the manifest declares
# android:extractNativeLibs="true", so the installer extracts it
# into nativeLibraryDir — the manual pipeline's equivalent of
# useLegacyPackaging=true is zipping lib/ stored (-0) below plus
# that manifest attribute. Nothing is ever stripped in this
# pipeline, so there is no keepDebugSymbols equivalent to set.
#
# MainActivity variant (1.1.0 patch): the shared pipeline's default
# is the server build (1.1.1 — the phone is a local server, see
# SERVER.md). The 1.1.0 / 1.0.1 APKs use the serve-free variant:
# APK_MAINACTIVITY=plain selects MainActivity.plain.java (Fix B
# only, no serve startup, no socket). The variant is copied to the
# build dir under the MainActivity.java name so javac sees the
# public class it expects. Default is server, so a plain
# build_apk.sh invocation keeps building the 1.1.1 APK exactly
# as before.
set -euo pipefail
VERSION="$1"; VCODE="$2"
OUT="${3:-$HOME/workspace/iroh-redux-releases/$VERSION}"
W=~/workspace/iroh-redux-releases/_work/apk-app
BT=~/android-sdk/build-tools/34.0.0
AJAR=~/android-sdk/platforms/android-34/android.jar
export PATH=~/jdk17/bin:$PATH
export JAVA_HOME=~/jdk17

rm -rf "$W/build-manual/gen" "$W/build-manual/classes" "$W/build-manual/dex" "$W/build-manual/apk"
mkdir -p "$W/build-manual/gen" "$W/build-manual/classes" "$W/build-manual/dex" "$W/build-manual/apk" "$OUT"

echo "== aapt2 compile =="
"$BT/aapt2" compile --dir "$W/app/src/main/res" -o "$W/build-manual/compiled-res.zip"

echo "== aapt2 link (version $VERSION code $VCODE) =="
"$BT/aapt2" link -o "$W/build-manual/apk/base.apk" \
  --manifest "$W/app/src/main/AndroidManifest.xml" -I "$AJAR" \
  --java "$W/build-manual/gen" \
  --min-sdk-version 24 --target-sdk-version 34 \
  --version-code "$VCODE" --version-name "$VERSION" \
  "$W/build-manual/compiled-res.zip"

echo "== MainActivity variant: ${APK_MAINACTIVITY:-server} =="
MAIN_SRC="$W/app/src/main/java/com/irohredux/app/MainActivity.java"
if [ "${APK_MAINACTIVITY:-server}" = "plain" ]; then
  MAIN_SRC="$W/app/src/main/java/com/irohredux/app/MainActivity.plain.java"
fi
cp "$MAIN_SRC" "$W/build-manual/MainActivity.java"

echo "== javac =="
~/jdk17/bin/javac -J-Xmx256m -encoding UTF-8 -cp "$AJAR" -d "$W/build-manual/classes" \
  "$W/build-manual/gen/com/irohredux/app/R.java" \
  "$W/build-manual/MainActivity.java"

echo "== d8 =="
"$BT/d8" --release --output "$W/build-manual/dex" --lib "$AJAR" --min-api 24 \
  $(find "$W/build-manual/classes" -name "*.class")

echo "== payload manifest (hardening step 4) =="
# Regenerate the build-time SHA-256 manifest over assets/iroh so
# the copy zipped into this APK always matches the assets tree
# zipped alongside it. MainActivity verifies the extracted tree
# against it at startup and fails closed on any mismatch.
python3 "$W/../gen_payload_manifest.py"

echo "== assemble =="
cp "$W/build-manual/apk/base.apk" "$W/build-manual/apk/unsigned.apk"
cd "$W/build-manual/dex" && zip -q "$W/build-manual/apk/unsigned.apk" classes.dex
cd "$W/app/src/main" && zip -q -r "$W/build-manual/apk/unsigned.apk" assets
cd "$W/app/src/main" && zip -q -0 -r "$W/build-manual/apk/unsigned.apk" lib

echo "== zipalign =="
"$BT/zipalign" -p -f 4 "$W/build-manual/apk/unsigned.apk" "$W/build-manual/apk/aligned.apk"

echo "== keystore (debug, created once) =="
KS="$W/debug.keystore"
if [ ! -f "$KS" ]; then
  keytool -genkeypair -keystore "$KS" -alias androiddebugkey \
    -storepass android -keypass android -keyalg RSA -keysize 2048 -validity 10000 \
    -dname "CN=Android Debug,O=Android,C=US" 2>&1 | tail -1
fi

echo "== apksigner =="
"$BT/apksigner" sign --ks "$KS" --ks-pass pass:android --key-pass pass:android \
  --out "$OUT/iroh-$VERSION.apk" "$W/build-manual/apk/aligned.apk"
"$BT/apksigner" verify --verbose "$OUT/iroh-$VERSION.apk"

echo "== result =="
ls -la "$OUT/iroh-$VERSION.apk"
"$BT/aapt2" dump badging "$OUT/iroh-$VERSION.apk" | head -8
