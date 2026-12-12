@echo off
setlocal
if "%~1"=="" goto usage
set "tool=%~f1"
if not exist "%tool%" goto usage
if not defined TEMP exit /b 1
set "root=%TEMP%\dism-test-%RANDOM%-%RANDOM%"
mkdir "%root%" || exit /b 1
pushd "%root%" || exit /b 1
mkdir "source tree" || goto failed
mkdir target || goto failed
echo ReactOS WIM round trip>"source tree\sample.txt"
"%tool%" /LogPath:dism.log /Capture-Image /CaptureDir:"source tree" /ImageFile:sample.wim /Name:Sample /CheckIntegrity || goto failed
"%tool%" /LogPath:dism.log /Get-WimInfo /WimFile:sample.wim /Index:1 || goto failed
"%tool%" /LogPath:dism.log /List-Image /ImageFile:sample.wim /Name:Sample || goto failed
"%tool%" /LogPath:dism.log /Apply-Image /ImageFile:sample.wim /Index:1 /ApplyDir:target /CheckIntegrity || goto failed
fc /b "source tree\sample.txt" target\sample.txt || goto failed
"%tool%" /LogPath:dism.log /Append-Image /CaptureDir:"source tree" /ImageFile:sample.wim /Name:Second || goto failed
"%tool%" /LogPath:dism.log /Export-Image /SourceImageFile:sample.wim /SourceIndex:2 /DestinationImageFile:export.wim || goto failed
"%tool%" /LogPath:dism.log /Delete-Image /ImageFile:sample.wim /Index:2 || goto failed
"%tool%" /LogPath:dism.log /Get-ImageInfo /ImageFile:sample.wim /Index:2 && goto failed
"%tool%" /LogPath:dism.log /Get-ImageInfo /ImageFile:export.wim /Index:1 || goto failed
popd
echo PASS. Test files in "%root%"
exit /b 0
:failed
popd
echo FAILED. Test files in "%root%"
exit /b 1
:usage
echo Usage: smoke.cmd path-to-built-dism.exe
exit /b 2
