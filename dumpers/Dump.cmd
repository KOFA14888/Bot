@echo off

:: ================================================================================
:: Uploaded to @imguisource_bot
:: Sub: t.me/ImGui_Source_FIXNEY (ImGui Source)
:: Sub: t.me/il2cpp_src (shit src 🧨)
:: ================================================================================

if "%~1"=="" (
 echo Drop ARM libunity.so or APK on this file.
 pause
 exit /b 1
)
python "%~dp0dump.py" "%~f1"
set "rc=%errorlevel%"
pause
exit /b %rc%
