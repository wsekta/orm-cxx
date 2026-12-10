$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'
if (-not $env:GITHUB_ENV -or -not $env:RUNNER_TEMP) {
    throw 'Set GITHUB_ENV and RUNNER_TEMP before provisioning the SQL Server probe.'
}

$downloadDirectory = Join-Path $env:RUNNER_TEMP 'orm-cxx-sqlserver-probe'
New-Item -ItemType Directory -Path $downloadDirectory -Force | Out-Null

function Invoke-Installer {
    param([string] $FilePath, [string[]] $Arguments, [string] $Name)

    $process = Start-Process -FilePath $FilePath -ArgumentList $Arguments -Wait -PassThru -WindowStyle Hidden
    if ($process.ExitCode -notin @(0, 3010)) {
        throw "$Name failed with exit code $($process.ExitCode)."
    }
}

$driverName = 'ODBC Driver 18 for SQL Server'
$driver = Get-OdbcDriver -Name $driverName -Platform '64-bit' -ErrorAction SilentlyContinue
if (-not $driver) {
    $driverInstaller = Join-Path $downloadDirectory 'msodbcsql18.msi'
    Invoke-WebRequest -UseBasicParsing -Uri 'https://go.microsoft.com/fwlink/?linkid=2378279&clcid=0x409' `
        -OutFile $driverInstaller
    Invoke-Installer -FilePath 'msiexec.exe' -Name 'ODBC Driver 18 setup' -Arguments @(
        '/quiet', '/norestart', '/i', ('"{0}"' -f $driverInstaller), 'IACCEPTMSODBCSQLLICENSETERMS=YES'
    )
    $driver = Get-OdbcDriver -Name $driverName -Platform '64-bit'
}
$driverDll = Get-Item -LiteralPath $driver.Attribute['Driver']
Write-Host "$driverName $($driverDll.VersionInfo.ProductVersion)"

$password = 'Aa1!' + [guid]::NewGuid().ToString('N')
Write-Host "::add-mask::$password"
$port = 1433
$database = 'orm_cxx_probe'

# The 2022 Developer installer extracts its adjacent .box to ordinary setup media.
$mediaBase = 'https://download.microsoft.com/download/3/8/d/38de7036-2433-4207-8eae-06e247e17b25'
$mediaName = 'SQLServer2022-DEV-x64-ENU'
foreach ($extension in @('exe', 'box')) {
    $name = "$mediaName.$extension"
    Invoke-WebRequest -UseBasicParsing -Uri "$mediaBase/$name" -OutFile (Join-Path $downloadDirectory $name) `
        -TimeoutSec 600
}
$setupDirectory = Join-Path $downloadDirectory 'setup'
Invoke-Installer -FilePath (Join-Path $downloadDirectory "$mediaName.exe") -Name 'SQL Server media extraction' `
    -Arguments @('/qs', ('/x:"{0}"' -f $setupDirectory))

$runnerIdentity = [System.Security.Principal.WindowsIdentity]::GetCurrent().Name
Invoke-Installer -FilePath (Join-Path $setupDirectory 'setup.exe') -Name 'SQL Server 2022 Developer setup' `
    -Arguments @(
        '/Q', '/ACTION=Install', '/FEATURES=SQLEngine', '/INSTANCENAME=MSSQLSERVER',
        '/TCPENABLED=1', '/NPENABLED=0', '/UPDATEENABLED=0', '/IACCEPTSQLSERVERLICENSETERMS',
        '/SQLSVCACCOUNT="NT SERVICE\MSSQLSERVER"', ('/SQLSYSADMINACCOUNTS="{0}"' -f $runnerIdentity),
        '/SECURITYMODE=SQL', ('/SAPWD="{0}"' -f $password)
    )

Add-Type -AssemblyName System.Data
$connectionString = "Driver={$driverName};Server=tcp:127.0.0.1,$port;Database=master;" +
    "UID=sa;PWD=$password;Encrypt=yes;TrustServerCertificate=yes;ConnectRetryCount=0"
$connection = [System.Data.Odbc.OdbcConnection]::new($connectionString)
try {
    $ready = $false
    $lastSqlState = ''
    for ($attempt = 0; $attempt -lt 40; ++$attempt) {
        try {
            $connection.Open()
            $ready = $true
            break
        } catch [System.Data.Odbc.OdbcException] {
            $lastSqlState = $_.Exception.Errors[0].SQLState
            Start-Sleep -Seconds 2
        }
    }
    if (-not $ready) {
        throw "SQL Server 2022 did not accept a SQL login over TCP (SQLSTATE $lastSqlState)."
    }

    $command = $connection.CreateCommand()
    try {
        $command.CommandText = "CREATE DATABASE [$database] COLLATE Latin1_General_100_CI_AS_SC"
        $command.ExecuteNonQuery() | Out-Null
        $command.CommandText = "SELECT CONVERT(varchar(32), SERVERPROPERTY('ProductVersion'))"
        Write-Host "SQL Server $($command.ExecuteScalar())"
    } finally {
        $command.Dispose()
    }
} finally {
    $connection.Dispose()
}

@(
    'ORM_CXX_SQLSERVER_HOST=127.0.0.1'
    "ORM_CXX_SQLSERVER_PORT=$port"
    "ORM_CXX_SQLSERVER_DATABASE=$database"
    'ORM_CXX_SQLSERVER_USER=sa'
    "ORM_CXX_SQLSERVER_PASSWORD=$password"
    'ORM_CXX_SQLSERVER_TRUST_SERVER_CERTIFICATE=1'
) | Add-Content -LiteralPath $env:GITHUB_ENV -Encoding UTF8
