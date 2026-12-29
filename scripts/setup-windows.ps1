# iPadLink Windows One-Time Setup Script
# Checks Apple Devices/usbmuxd, Parsec VDD driver, writes custom iPad Air M3 resolutions
# into HKLM\SOFTWARE\Parsec\vdd (max 5 slots: 0..4), and verifies Windows 11 BLE Peripheral role.
# Does NOT add iPadLink to Windows Startup.

[CmdletBinding()]
param(
    [switch]$SkipRegistry
)

$ErrorActionPreference = "Continue"

function Write-Step([string]$msg) {
    Write-Host "`n==> $msg" -ForegroundColor Cyan
}

function Test-IsAdmin {
    $identity = [Security.Principal.WindowsIdentity]::GetCurrent()
    $principal = New-Object Security.Principal.WindowsPrincipal($identity)
    return $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
}

Write-Host "=====================================================" -ForegroundColor Green
Write-Host "  iPadLink - Windows Kurulum & Doğrulama Yardımcısı" -ForegroundColor Green
Write-Host "=====================================================" -ForegroundColor Green

# 1. Check Apple Mobile Device Service / usbmuxd (127.0.0.1:27015)
Write-Step "1/3: Apple Devices / usbmuxd kontrol ediliyor (127.0.0.1:27015)..."
$usbmuxOk = $false
try {
    $tcp = New-Object System.Net.Sockets.TcpClient
    $async = $tcp.BeginConnect("127.0.0.1", 27015, $null, $null)
    if ($async.AsyncWaitHandle.WaitOne(1200, $false) -and $tcp.Connected) {
        $usbmuxOk = $true
    }
    $tcp.Close()
} catch {}

if ($usbmuxOk) {
    Write-Host "  [OK] usbmuxd (127.0.0.1:27015) çalışıyor." -ForegroundColor Green
} else {
    Write-Host "  [!] usbmuxd erişilemiyor!" -ForegroundColor Yellow
    Write-Host "      Microsoft Store'dan 'Apple Devices' (Apple Aygıtları) veya iTunes kurup iPad'i USB ile bağlayın ve 'Bu Bilgisayara Güven' onayını verin." -ForegroundColor Yellow
}

# 2. Check Parsec Virtual Display Driver (Root\Parsec\VDA)
Write-Step "2/3: Parsec VDD (WHQL sanal monitör sürücüsü) kontrol ediliyor..."
$vddDev = Get-PnpDevice -ErrorAction SilentlyContinue | Where-Object {
    $_.HardwareID -contains "Root\Parsec\VDA" -or $_.FriendlyName -like "*Parsec Virtual Display*"
}

if ($vddDev) {
    $statusText = ($vddDev | Select-Object -ExpandProperty Status) -join ", "
    Write-Host "  [OK] Parsec VDD bulundu (Durum: $statusText)." -ForegroundColor Green
} else {
    Write-Host "  [!] Parsec VDD kurulu değil!" -ForegroundColor Yellow
    Write-Host "      Resmi sürücüyü indirip kurun: https://github.com/nomi-san/parsec-vdd/releases" -ForegroundColor Yellow
    Write-Host "      (WHQL imzalıdır; Windows Test Modu gerekmez, Vanguard/FACEIT gibi anti-cheat'leri etkilemez.)" -ForegroundColor Yellow
}

# Write custom iPad Air M3 resolutions (Parsec VDD supports up to 5 slots: 0..4)
if (-not $SkipRegistry) {
    if (Test-IsAdmin) {
        Write-Host "`n  iPad Air M3 özel çözünürlükleri HKLM\SOFTWARE\Parsec\vdd altına yazılıyor..." -ForegroundColor Cyan
        $modes = @(
            @{ Index = 0; Width = 2360; Height = 1640; Hz = 60; Label = "iPad Air 11 M3 Doğal" },
            @{ Index = 1; Width = 2732; Height = 2048; Hz = 60; Label = "iPad Air 13 M3 Doğal" },
            @{ Index = 2; Width = 1920; Height = 1334; Hz = 60; Label = "iPad Air 11 Dengeli" },
            @{ Index = 3; Width = 2048; Height = 1536; Hz = 60; Label = "iPad Air 13 Dengeli" },
            @{ Index = 4; Width = 1480; Height = 1028; Hz = 60; Label = "iPad Air Hızlı/Düşük Gecikme" }
        )

        $baseKey = "HKLM:\SOFTWARE\Parsec\vdd"
        if (-not (Test-Path $baseKey)) {
            New-Item -Path $baseKey -Force | Out-Null
        }

        foreach ($m in $modes) {
            $subKey = "$baseKey\$($m.Index)"
            if (-not (Test-Path $subKey)) {
                New-Item -Path $subKey -Force | Out-Null
            }
            New-ItemProperty -Path $subKey -Name "width"  -PropertyType DWord -Value $m.Width  -Force | Out-Null
            New-ItemProperty -Path $subKey -Name "height" -PropertyType DWord -Value $m.Height -Force | Out-Null
            New-ItemProperty -Path $subKey -Name "hz"     -PropertyType DWord -Value $m.Hz     -Force | Out-Null
            Write-Host "    [$($m.Index)] $($m.Width)x$($m.Height)@$($m.Hz)Hz ($($m.Label))" -ForegroundColor Green
        }
        Write-Host "  [OK] Değişikliklerin aktif olması için Parsec Virtual Display Adapter'ı Aygıt Yöneticisi'nden yeniden başlatın (veya PC'yi yeniden başlatın)." -ForegroundColor Green
    } else {
        Write-Host "  [!] Özel çözünürlükleri kayıt defterine eklemek için bu betiği 'Yönetici olarak çalıştır' ile açın." -ForegroundColor Yellow
    }
}

# 3. Check Windows 11 Bluetooth LE Peripheral Role (required for Mod 2 BLE HID mouse/keyboard control)
Write-Step "3/3: Windows 11 Bluetooth LE Peripheral Role (Mod 2 fare/klavye) kontrol ediliyor..."
try {
    Add-Type -AssemblyName System.Runtime.WindowsRuntime
    $asTaskGeneric = ([System.WindowsRuntimeSystemExtensions].GetMethods() | Where-Object {
        $_.Name -eq 'AsTask' -and $_.GetParameters().Count -eq 1 -and $_.GetParameters()[0].ParameterType.Name -eq 'IAsyncOperation`1'
    })[0]
    function Await-WinRT($WinRtTask, $ResultType) {
        $asTask = $asTaskGeneric.MakeGenericMethod($ResultType)
        $netTask = $asTask.Invoke($null, @($WinRtTask))
        $netTask.Wait(-1) | Out-Null
        return $netTask.Result
    }
    [Windows.Devices.Bluetooth.BluetoothAdapter, Windows.Devices.Bluetooth, ContentType = WindowsRuntime] | Out-Null
    $adapter = Await-WinRT ([Windows.Devices.Bluetooth.BluetoothAdapter]::GetDefaultAsync()) ([Windows.Devices.Bluetooth.BluetoothAdapter])
    if ($null -eq $adapter) {
        Write-Host "  [!] Bluetooth adaptörü bulunamadı. Mod 2 görüntü ve ses yine USB üzerinden çalışır; yalnızca PC'den iPad fare/klavye kontrolü devre dışı kalır." -ForegroundColor Yellow
    } elseif ($adapter.IsPeripheralRoleSupported) {
        Write-Host "  [OK] BLE Peripheral Role DESTEKLENİYOR (PC, iPad'e Bluetooth Fare/Klavye olabilir)." -ForegroundColor Green
    } else {
        Write-Host "  [!] Bluetooth adaptörü BLE Peripheral Role desteklemiyor. Mod 2 görüntü ve ses USB üzerinden çalışmaya devam eder." -ForegroundColor Yellow
    }
} catch {
    Write-Host "  [!] BLE kontrolü yapılamadı: $($_.Exception.Message)" -ForegroundColor Yellow
}

Write-Host "`nKurulum kontrolü tamamlandı. (Otomatik Windows başlangıcı eklenmedi; istediğinizde iPadLink.exe çalıştırın.)" -ForegroundColor Green
