param(
    [string[]]$Scopes = @("domain", "application", "app", "agent")
)

$root = Split-Path -Parent $PSScriptRoot
$violations = @()

foreach ($scope in $Scopes) {
    $scopeRoot = Join-Path $root "src\$scope"
    if (-not (Test-Path -LiteralPath $scopeRoot)) {
        continue
    }

    $forbidden = switch ($scope) {
        "domain" {
            @("app/", "application/", "infrastructure/", "platform/", "storage/", "ui/")
        }
        "application" {
            @("app/", "infrastructure/", "platform/", "storage/", "ui/")
        }
        "app" {
            @("platform/", "ui/")
        }
        "agent" {
            @("platform/", "ui/")
        }
        default {
            @()
        }
    }

    if ($forbidden.Count -eq 0) {
        continue
    }

    Get-ChildItem -LiteralPath $scopeRoot -Recurse -File -Include *.cpp,*.hpp |
        Select-String -Pattern '^\s*#include\s+"([^"]+)"' |
        ForEach-Object {
            $included = $_.Matches[0].Groups[1].Value
            foreach ($prefix in $forbidden) {
                if ($included.StartsWith($prefix, [StringComparison]::OrdinalIgnoreCase)) {
                    $violations += "$($_.Path.Replace($root + '\', '')):$($_.LineNumber): $included"
                }
            }
        }
}

if ($violations.Count -gt 0) {
    Write-Error ("Layering violations:`n" + ($violations -join "`n"))
    exit 1
}

Write-Output "Layering check passed: $($Scopes -join ', ')"
