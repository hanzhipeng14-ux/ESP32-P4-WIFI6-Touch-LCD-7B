param([Parameter(Mandatory=$true)][string]$JavaHome,[Parameter(Mandatory=$true)][string]$CompilerJar,[Parameter(Mandatory=$true)][string]$BuildTools,[Parameter(Mandatory=$true)][string]$AndroidJar,[Parameter(Mandatory=$true)][string]$KeyStore,[string]$Output=(Join-Path $PSScriptRoot 'out'))
$ErrorActionPreference='Stop'
function Run([string]$exe,[string[]]$arguments){& $exe @arguments;if($LASTEXITCODE-ne 0){throw "Failed: $exe"}}
New-Item -ItemType Directory -Force -Path $Output,(Join-Path $Output 'classes'),(Join-Path $Output 'dex')|Out-Null
$env:JAVA_HOME=$JavaHome
Run (Join-Path $BuildTools 'aapt2.exe') @('link','-o',(Join-Path $Output 'base.apk'),'--manifest',(Join-Path $PSScriptRoot 'AndroidManifest.xml'),'-I',$AndroidJar)
Run (Join-Path $JavaHome 'bin\java.exe') @('-jar',$CompilerJar,'-encoding','UTF-8','-source','1.8','-target','1.8','-bootclasspath',$AndroidJar,'-d',(Join-Path $Output 'classes'),(Join-Path $PSScriptRoot 'src\com\p4jk\phonegps\MainActivity.java'),(Join-Path $PSScriptRoot 'src\com\p4jk\phonegps\GpsService.java'),(Join-Path $PSScriptRoot 'compiler-stubs\java\lang\invoke\LambdaMetafactory.java'))
$classes=@(Get-ChildItem (Join-Path $Output 'classes\com') -Filter '*.class' -Recurse|ForEach-Object FullName)
Run (Join-Path $BuildTools 'd8.bat') (@('--lib',$AndroidJar,'--min-api','26','--output',(Join-Path $Output 'dex'))+$classes)
$zip=[IO.Compression.ZipFile]::Open((Join-Path $Output 'base.apk'),[IO.Compression.ZipArchiveMode]::Update)
try{[IO.Compression.ZipFileExtensions]::CreateEntryFromFile($zip,(Join-Path $Output 'dex\classes.dex'),'classes.dex')|Out-Null}finally{$zip.Dispose()}
Run (Join-Path $BuildTools 'zipalign.exe') @('-f','4',(Join-Path $Output 'base.apk'),(Join-Path $Output 'aligned.apk'))
if(!(Test-Path -LiteralPath $KeyStore)){
 $rsa=[Security.Cryptography.RSA]::Create(2048)
 $req=[Security.Cryptography.X509Certificates.CertificateRequest]::new('CN=P4 GPS Test',$rsa,[Security.Cryptography.HashAlgorithmName]::SHA256,[Security.Cryptography.RSASignaturePadding]::Pkcs1)
 $cert=$req.CreateSelfSigned([DateTimeOffset]::Now.AddDays(-1),[DateTimeOffset]::Now.AddYears(10))
 [IO.File]::WriteAllBytes($KeyStore,$cert.Export([Security.Cryptography.X509Certificates.X509ContentType]::Pkcs12,'android'));$cert.Dispose();$rsa.Dispose()
}
Run (Join-Path $BuildTools 'apksigner.bat') @('sign','--ks-type','PKCS12','--ks',$KeyStore,'--ks-pass','pass:android','--key-pass','pass:android','--out',(Join-Path $Output 'P4-Phone-GPS-test.apk'),(Join-Path $Output 'aligned.apk'))
Run (Join-Path $BuildTools 'apksigner.bat') @('verify','--verbose',(Join-Path $Output 'P4-Phone-GPS-test.apk'))
