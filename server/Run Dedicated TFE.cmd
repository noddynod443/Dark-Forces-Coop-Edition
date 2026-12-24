@echo off
setlocal
cd /d "%~dp0"
set "TFE_SERVER_CONFIG=%~1"
if not defined TFE_SERVER_CONFIG set "TFE_SERVER_CONFIG=%~dp0DedicatedCampaign.cfg"
set "TFE_SERVER_DIAGNOSTICS="
if /I "%~2"=="--diagnostics" set "TFE_SERVER_DIAGNOSTICS=--coop-diagnostics"
"%~dp0TheForceEngine.exe" -gDark --coop-dedicated "%TFE_SERVER_CONFIG%" %TFE_SERVER_DIAGNOSTICS%
exit /b %errorlevel%
