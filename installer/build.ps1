# Builds AirTizen-Installer.exe with the C# compiler that is part of Windows; nothing to install.
# -Test builds and runs the self-test instead; -Draw <folder> also saves pictures of the window.
param([string]$Out = "$PSScriptRoot\bin\AirTizen-Installer.exe", [switch]$Test, [string]$Draw)
$ErrorActionPreference = 'Stop'
$net = "$env:WINDIR\Microsoft.NET\Framework64\v4.0.30319"
$refs = 'System.Core', 'System.Xml', 'System.Xml.Linq', 'System.IO.Compression', 'System.Web.Extensions', 'System.Xaml', 'WPF\WindowsBase', 'WPF\PresentationCore', 'WPF\PresentationFramework' |
    ForEach-Object { "/r:$net\$_.dll" }
$common = @('/nologo', '/codepage:65001', '/warnaserror', '/optimize', "/res:$PSScriptRoot\Window.xaml,Window.xaml", "/res:$PSScriptRoot\..\app\icon.png,icon.png") + $refs
if ($Test -or $Draw) {
    $exe = Join-Path ([IO.Path]::GetTempPath()) "AirTizen-SelfTest-$PID.exe"
    & "$net\csc.exe" @common /target:exe /main:AirTizen.Installer.SelfTest "/out:$exe" "$PSScriptRoot\Core.cs" "$PSScriptRoot\App.cs" "$PSScriptRoot\SelfTest.cs"
    if ($LASTEXITCODE) { exit 1 }
    try { & $exe @($Draw | Where-Object { $_ }); $code = $LASTEXITCODE } finally { Remove-Item $exe }
    exit $code
}
& "$net\csc.exe" @common /target:winexe "/win32icon:$PSScriptRoot\icon.ico" "/win32manifest:$PSScriptRoot\app.manifest" "/out:$Out" "$PSScriptRoot\Core.cs" "$PSScriptRoot\App.cs"
exit $LASTEXITCODE
