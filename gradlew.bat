@echo off
setlocal EnableExtensions
set "GRADLE_VERSION=9.6.1"
set "GRADLE_SHA256=9c0f7faeeb306cb14e4279a3e084ca6b596894089a0638e68a07c945a32c9e14"
if "%GRADLE_USER_HOME%"=="" set "GRADLE_USER_HOME=%USERPROFILE%\.gradle"
set "GRADLE_HOME_BASE=%GRADLE_USER_HOME%\ogx-bootstrap"
set "GRADLE_DIR=%GRADLE_HOME_BASE%\gradle-%GRADLE_VERSION%"
set "GRADLE_BIN=%GRADLE_DIR%\bin\gradle.bat"
set "GRADLE_ARCHIVE=%GRADLE_HOME_BASE%\gradle-%GRADLE_VERSION%-bin.zip"
set "GRADLE_PARTIAL=%GRADLE_ARCHIVE%.part"
set "GRADLE_URL=https://services.gradle.org/distributions/gradle-%GRADLE_VERSION%-bin.zip"

if exist "%GRADLE_BIN%" goto run_gradle
if not exist "%GRADLE_HOME_BASE%" mkdir "%GRADLE_HOME_BASE%"

echo Downloading Gradle %GRADLE_VERSION%...
powershell -NoProfile -ExecutionPolicy Bypass -Command ^
  "$ErrorActionPreference='Stop'; $url='%GRADLE_URL%'; $part='%GRADLE_PARTIAL%'; $archive='%GRADLE_ARCHIVE%'; $expected='%GRADLE_SHA256%'; $home='%GRADLE_HOME_BASE%'; $dir='%GRADLE_DIR%'; if (Test-Path $part) { Remove-Item -Force $part }; Invoke-WebRequest -Uri $url -OutFile $part; $actual=(Get-FileHash -Algorithm SHA256 $part).Hash.ToLowerInvariant(); if ($actual -ne $expected) { Remove-Item -Force $part; throw 'Gradle SHA-256 checksum mismatch.' }; Move-Item -Force $part $archive; $temp=Join-Path $home ('.install-' + [guid]::NewGuid().ToString('N')); New-Item -ItemType Directory -Force $temp | Out-Null; Expand-Archive -Force $archive $temp; $source=Join-Path $temp ('gradle-' + '%GRADLE_VERSION%'); if (!(Test-Path (Join-Path $source 'bin\gradle.bat'))) { throw 'Gradle executable missing from archive.' }; if (Test-Path $dir) { Remove-Item -Recurse -Force $dir }; Move-Item $source $dir; Remove-Item -Recurse -Force $temp; Remove-Item -Force $archive"
if errorlevel 1 exit /b 1

:run_gradle
call "%GRADLE_BIN%" %*
set "RESULT=%ERRORLEVEL%"
endlocal & exit /b %RESULT%
