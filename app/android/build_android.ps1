# Builds Glint for Android (arm64-v8a) on a Windows PC with the Android SDK:
# curl for arm64 (static, HTTP only), the native library through ndk-build,
# GlintActivity.java through javac + d8, the resources (launcher icon, theme)
# and the APK through aapt2, zipalign and apksigner with a local debug key.
# Output: app/build/android/Glint-android.apk.
#
# Usage:
#   powershell -File app/android/build_android.ps1 [-RebuildDeps] [-RebuildNative]
#
# ndk-build runs every time and rebuilds what changed; -RebuildNative rebuilds
# all of the native code and the Java.
#
# Requires: Android SDK (sdkmanager packages: ndk;29.x, cmake;3.22.1,
# build-tools;34+, platforms;android-34+) and a JDK (JAVA_HOME or on PATH).

param(
    [switch]$RebuildDeps,
    [switch]$RebuildNative
)

$ErrorActionPreference = "Stop"
$proj = $PSScriptRoot                                  # app/android
$appDir = Split-Path -Parent $proj                     # app/
$deps = Join-Path $appDir "deps"

function Fail($msg) { Write-Host "ERROR: $msg" -ForegroundColor Red; exit 1 }

# --- SDK, NDK, build tools, JDK --------------------------------------------
$sdk = $env:ANDROID_HOME
if (-not $sdk) { $sdk = $env:ANDROID_SDK_ROOT }
if (-not $sdk) { $sdk = Join-Path $env:LOCALAPPDATA "Android\Sdk" }
if (-not (Test-Path $sdk)) { Fail "Android SDK not found (set ANDROID_HOME or install it at $sdk)" }

$ndkDir = Get-ChildItem (Join-Path $sdk "ndk") -Directory -ErrorAction SilentlyContinue |
    Sort-Object Name -Descending | Select-Object -First 1
if (-not $ndkDir) { Fail "No NDK installed. Run: sdkmanager `"ndk;29.0.14206865`"" }
$ndk = $ndkDir.FullName

$btDir = Get-ChildItem (Join-Path $sdk "build-tools") -Directory -ErrorAction SilentlyContinue |
    Sort-Object { [version]($_.Name -replace '[^0-9.].*$','') } -Descending | Select-Object -First 1
if (-not $btDir) { Fail "No build-tools installed (sdkmanager `"build-tools;34.0.0`")" }
$bt = $btDir.FullName

$platDir = Get-ChildItem (Join-Path $sdk "platforms") -Directory -ErrorAction SilentlyContinue |
    Where-Object { $_.Name -match '^android-\d+$' } |
    Sort-Object { [int]($_.Name -replace 'android-','') } -Descending | Select-Object -First 1
if (-not $platDir) { Fail "No platform installed (sdkmanager `"platforms;android-35`")" }
$androidJar = Join-Path $platDir.FullName "android.jar"

$java = $null
if ($env:JAVA_HOME) { $java = Join-Path $env:JAVA_HOME "bin\java.exe" }
if (-not $java -or -not (Test-Path $java)) {
    $cmd = Get-Command java.exe -ErrorAction SilentlyContinue
    if ($cmd) { $java = $cmd.Source } else { Fail "No JDK found (set JAVA_HOME or put java on PATH)" }
}
$javac = Join-Path (Split-Path -Parent $java) "javac.exe"
$keytool = Join-Path (Split-Path -Parent $java) "keytool.exe"

$cmakeDir = Get-ChildItem (Join-Path $sdk "cmake") -Directory -ErrorAction SilentlyContinue |
    Sort-Object Name -Descending | Select-Object -First 1
if (-not $cmakeDir) { Fail "No SDK cmake installed (sdkmanager `"cmake;3.22.1`")" }
$cmake = Join-Path $cmakeDir.FullName "bin\cmake.exe"
$ninja = Join-Path $cmakeDir.FullName "bin\ninja.exe"

Write-Host "SDK:         $sdk"
Write-Host "NDK:         $($ndkDir.Name)"
Write-Host "Build tools: $($btDir.Name)"
Write-Host "Platform:    $($platDir.Name)"
Write-Host "JDK:         $java"

# --- 1. curl for arm64 ------------------------------------------------------
$curlLib = Join-Path $deps "android\arm64-v8a\lib\libcurl.a"
if ($RebuildDeps -or -not (Test-Path $curlLib)) {
    $tar = Join-Path $deps "src\curl-8.23.0.tar.xz"
    $src = Join-Path $deps "build\curl-8.23.0"
    if (-not (Test-Path $tar)) {
        Fail "curl source missing at $tar (it is pinned in app/build_deps.sh; download curl-8.23.0.tar.xz there)"
    }
    if (-not (Test-Path $src)) {
        New-Item -ItemType Directory -Force -Path (Join-Path $deps "build") | Out-Null
        tar -xf $tar -C (Join-Path $deps "build")
    }
    Write-Host "Building curl for arm64..."
    & $cmake -S $src -B (Join-Path $deps "build\curl-android") -G Ninja -DCMAKE_MAKE_PROGRAM=$ninja `
        -DCMAKE_TOOLCHAIN_FILE="$ndk\build\cmake\android.toolchain.cmake" `
        -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=android-26 -DCMAKE_BUILD_TYPE=Release `
        -DCMAKE_INSTALL_PREFIX=(Join-Path $deps "android\arm64-v8a") `
        -DBUILD_SHARED_LIBS=OFF -DBUILD_CURL_EXE=OFF -DBUILD_TESTING=OFF -DBUILD_EXAMPLES=OFF `
        -DCURL_USE_OPENSSL=OFF -DCURL_USE_SCHANNEL=OFF -DCURL_USE_LIBSSH2=OFF -DCURL_USE_LIBPSL=OFF `
        -DUSE_NGHTTP2=OFF -DCURL_DISABLE_LDAP=ON
    if ($LASTEXITCODE -ne 0) { Fail "cmake configure failed" }
    & $cmake --build (Join-Path $deps "build\curl-android") --target install
    if ($LASTEXITCODE -ne 0) { Fail "curl build failed" }
} else {
    Write-Host "curl for arm64: up to date"
}

# --- 2. Java -> classes.dex -------------------------------------------------
$stamp = Get-Date
$javaSrc = Join-Path $proj "java\za\co\raavivi\glint\GlintActivity.java"
$javaOut = Join-Path $proj "java\out"
$dexOut = Join-Path $proj "java\dex"
$dexFile = Join-Path $dexOut "classes.dex"
$javaStale = -not (Test-Path $dexFile)
if (-not $javaStale) { $javaStale = (Get-Item $javaSrc).LastWriteTimeUtc -gt (Get-Item $dexFile).LastWriteTimeUtc }
if ($RebuildNative -or $javaStale) {
    Remove-Item -Recurse -Force $javaOut, $dexOut -ErrorAction SilentlyContinue
    New-Item -ItemType Directory -Force -Path $javaOut, $dexOut | Out-Null
    Write-Host "Compiling GlintActivity.java..."
    & $javac -source 8 -target 8 -nowarn -classpath $androidJar -d $javaOut $javaSrc
    if ($LASTEXITCODE -ne 0) { Fail "javac failed" }
    Write-Host "Dexing..."
    $classes = Get-ChildItem $javaOut -Recurse -Filter *.class | ForEach-Object { $_.FullName }
    & (Join-Path $bt "d8.bat") --lib $androidJar --min-api 26 --output $dexOut @classes
    if ($LASTEXITCODE -ne 0) { Fail "d8 failed" }
} else {
    Write-Host "classes.dex: up to date"
}

# --- 3. Native library through ndk-build ------------------------------------
# Always run: ndk-build is incremental. Skipping it whenever a libglint.so
# existed packaged the old library after every source change.
$so = Join-Path $proj "libs\arm64-v8a\libglint.so"
$ndkBuild = Join-Path $ndk "ndk-build.cmd"
$force = @()
if ($RebuildNative) { $force = @("-B") }
Write-Host "Building libglint.so (ndk-build)..."
& $ndkBuild @force NDK_PROJECT_PATH=$proj APP_BUILD_SCRIPT="$proj\jni\Android.mk" `
    NDK_APPLICATION_MK="$proj\jni\Application.mk" NDK_OUT="$proj\obj" NDK_LIBS_OUT="$proj\libs"
if ($LASTEXITCODE -ne 0) { Fail "ndk-build failed" }
if (-not (Test-Path $so)) { Fail "ndk-build did not produce $so" }

# --- 4. APK: link, add dex + .so, align, sign -------------------------------
$build = Join-Path $appDir "build\android"
New-Item -ItemType Directory -Force -Path $build | Out-Null
$base = Join-Path $build "base.apk"
$unaligned = Join-Path $build "Glint-unaligned.apk"
$aligned = Join-Path $build "Glint-aligned.apk"
$apk = Join-Path $build "Glint-android.apk"

$aapt2 = Join-Path $bt "aapt2.exe"
$resZip = Join-Path $build "res.zip"
Write-Host "Compiling resources (launcher icon, theme)..."
Remove-Item $resZip -ErrorAction SilentlyContinue
& $aapt2 compile --dir (Join-Path $proj "res") -o $resZip
if ($LASTEXITCODE -ne 0) { Fail "aapt2 compile failed" }

Write-Host "Linking resources..."
& $aapt2 link -o $base -I $androidJar `
    --manifest (Join-Path $proj "AndroidManifest.xml") `
    --min-sdk-version 26 --target-sdk-version 35 $resZip
if ($LASTEXITCODE -ne 0) { Fail "aapt2 link failed" }

Write-Host "Adding classes.dex and libglint.so..."
Copy-Item $base $unaligned -Force
Add-Type -AssemblyName System.IO.Compression.FileSystem | Out-Null
$zip = [System.IO.Compression.ZipFile]::Open($unaligned, "Update")
try {
    [System.IO.Compression.ZipFileExtensions]::CreateEntryFromFile($zip, (Join-Path $dexOut "classes.dex"), "classes.dex") | Out-Null
    [System.IO.Compression.ZipFileExtensions]::CreateEntryFromFile($zip, $so, "lib/arm64-v8a/libglint.so") | Out-Null
} finally {
    $zip.Dispose()
}

Write-Host "Aligning..."
& (Join-Path $bt "zipalign.exe") -f 4 $unaligned $aligned
if ($LASTEXITCODE -ne 0) { Fail "zipalign failed" }

# A local debug key, created once.
$ksDir = Join-Path $env:USERPROFILE ".android"
$ks = Join-Path $ksDir "debug.keystore"
if (-not (Test-Path $ks)) {
    New-Item -ItemType Directory -Force -Path $ksDir | Out-Null
    Write-Host "Creating debug keystore..."
    & $keytool -genkeypair -keystore $ks -alias androiddebugkey -storepass android -keypass android `
        -keyalg RSA -keysize 2048 -validity 10000 -dname "CN=Android Debug,O=Android,C=US"
    if ($LASTEXITCODE -ne 0) { Fail "keytool failed" }
}

Write-Host "Signing..."
& (Join-Path $bt "apksigner.bat") sign --ks $ks --ks-pass pass:android --key-pass pass:android --out $apk $aligned
if ($LASTEXITCODE -ne 0) { Fail "apksigner failed" }

Remove-Item $base, $unaligned, $aligned, $resZip -ErrorAction SilentlyContinue
Write-Host ""
Write-Host "Done: $apk" -ForegroundColor Green
Write-Host "Install: adb install -r `"$apk`"   (or copy it to the device)"
