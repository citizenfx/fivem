using module .\cfxBuildContext.psm1
using module .\cfxBuildTools.psm1
using module .\cfxSentry.psm1

function Invoke-UploadServerSymbols {
    param(
        [CfxBuildContext] $Context,
        [CfxBuildTools] $Tools,
        [string[]] $AdditionalSentryProjects = @()
    )

    $symbolUploader = $Tools.getSymbolUploader()
    $symstore = $Tools.getSymstore()
    $dump_syms = $Tools.getDumpSyms()

    $symUploadDir = $Context.getPathInBuildCache("symbols\sym-upload")

    Remove-Item -Force -Recurse $symUploadDir
    New-Item -ItemType Directory -Force $symUploadDir

    & $symstore add /o /f ($Context.MSBuildOutput) /s $symUploadDir /t "Cfx" /r
    Test-LastExitCode "Failed to upload symbols, symstore failed"
    
    $pdbs  = @(Get-ChildItem -Recurse -Filter "*.dll" -File ($Context.MSBuildOutput))
    $pdbs += @(Get-ChildItem -Recurse -Filter "*.exe" -File ($Context.MSBuildOutput))

    $pdbs = $pdbs.Where{ $_.BaseName -notin @("botan") }

    foreach ($pdb in $pdbs) {
        $outname = [io.path]::ChangeExtension($pdb.FullName, "sym")

        Start-Process $dump_syms -ArgumentList ($pdb.FullName) -RedirectStandardOutput $outname -Wait -WindowStyle Hidden
    }

    Push-Location $symUploadDir
        if ($Context.IsDryRun) {
            Write-Output "DRY RUN: Would upload symbols"
        } else {
            py -3 $symbolUploader $symUploadDir
            if ($LASTEXITCODE -ne 0) {
                $Context.addBuildWarning("Failed to upload symbols, upload_symbols.py failed")
            }
        }
    Pop-Location

    if ($Context.IsPublicBuild) {
        Invoke-SentryUploadDebugFiles -Context $Context -Tools $Tools -Path $symUploadDir

        foreach ($project in $AdditionalSentryProjects) {
            Invoke-SentryUploadDebugFiles -Context $Context -Tools $Tools -Path $symUploadDir -ProjectName $project
        }
    }
}
