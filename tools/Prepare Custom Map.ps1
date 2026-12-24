[CmdletBinding()]
param(
    [Parameter(Mandatory)][ValidateSet('Project','Stage')] [string]$Action,
    [Parameter(Mandatory)] [string]$Source,
    [string]$Destination,
    [string]$GoalFolder,
    [ValidateSet('Item','Trigger')] [string]$GoalType,
    [ValidateRange(0,9)] [int]$GoalIndex
)
$ErrorActionPreference = 'Stop'
$sourcePath = (Resolve-Path -LiteralPath $Source).Path
$members = 'COOPMAP.LEV','COOPMAP.O','COOPMAP.INF','COOPMAP.GOL'

if ($Action -eq 'Project') {
    if (!(Test-Path -LiteralPath $sourcePath -PathType Container)) { throw 'Select the editable map directory.' }
    $title = (Split-Path -Leaf $sourcePath).Replace('"','')
    if (!$title) { throw 'Use a named map folder.' }
    $directory = $sourcePath.Replace('\','/')
    $project = Join-Path $sourcePath 'Co-op Map.ini'
    @("Name=`"$title`"","Path=`"$directory`"",'ProjectType="Levels"','Game="Dark Forces"','FeatureSet="Vanilla"','Flags=0') |
        Set-Content -LiteralPath $project -Encoding ascii
    if ($GoalType) {
        if (!$PSBoundParameters.ContainsKey('GoalIndex')) { throw 'Specify native GoalIndex 0 through 9.' }
        $goal = Join-Path $sourcePath 'COOPMAP.GOL'
        if (Test-Path -LiteralPath $goal) { throw 'This map already has a goal file. Keep it alongside the editor export.' }
        $kind = if ($GoalType -eq 'Item') { 'ITEM' } else { 'TRIG' }
        @('GOL 1.0',"GOAL: 0 ${kind}: $GoalIndex") | Set-Content -LiteralPath $goal -Encoding ascii
    }
    Write-Output "Open in The Force Engine editor: $project"
    exit
}

if (!$Destination) { throw 'Specify a fresh CoopMaps\Map-Name or legacy CoopCustom directory.' }
$output = [IO.Path]::GetFullPath($Destination)
$folderName = Split-Path -Leaf $output
$libraryName = Split-Path -Leaf (Split-Path -Parent $output)
$legacy = $folderName -eq 'CoopCustom'
$inLibrary = $libraryName -eq 'CoopMaps' -and $folderName -match '^[a-zA-Z0-9_-]{1,48}$'
if ((!$legacy -and !$inLibrary) -or (Test-Path -LiteralPath $output)) {
    throw 'Choose a new CoopMaps\Map-Name or legacy CoopCustom directory inside the game installation.'
}
$payload = @{}
if (Test-Path -LiteralPath $sourcePath -PathType Container) {
    foreach ($name in $members) {
        $path = Join-Path $sourcePath $name
        if (Test-Path -LiteralPath $path -PathType Leaf) { $payload[$name] = [IO.File]::ReadAllBytes($path) }
    }
}
else {
    $archive = $null
    try {
        if ([IO.Path]::GetExtension($sourcePath) -eq '.zip') {
            Add-Type -AssemblyName System.IO.Compression.FileSystem
            $archive = [IO.Compression.ZipFile]::OpenRead($sourcePath)
            $entries = @($archive.Entries | Where-Object { $_.Name -like '*.gob' })
            if ($entries.Count -ne 1 -or $entries[0].Length -gt 67108864) { throw 'Use one editor-made GOB per ZIP, up to 64 MB.' }
            $stream = $entries[0].Open()
            try {
                $buffer = [IO.MemoryStream]::new()
                $stream.CopyTo($buffer)
                $data = $buffer.ToArray()
            } finally { $stream.Dispose() }
        }
        elseif ([IO.Path]::GetExtension($sourcePath) -eq '.gob' -and (Get-Item -LiteralPath $sourcePath).Length -le 67108864) {
            $data = [IO.File]::ReadAllBytes($sourcePath)
        }
        else { throw 'Select the native file directory or an editor GOB/ZIP up to 64 MB.' }
        if ($data.Length -lt 12 -or [Text.Encoding]::ASCII.GetString($data,0,4) -ne "GOB`n") { throw 'Invalid GOB signature.' }
        $index = [BitConverter]::ToUInt32($data,4)
        if ($index -lt 8 -or $index -gt $data.Length-4) { throw 'Invalid GOB directory.' }
        $count = [BitConverter]::ToUInt32($data,$index)
        if ([long]$index+4+21L*$count -gt $data.Length) { throw 'Truncated GOB directory.' }
        for ($i=0;$i -lt $count;$i++) {
            $entry = $index+4+21*$i
            $name = [Text.Encoding]::ASCII.GetString($data,$entry+8,13).TrimEnd([char]0).ToUpperInvariant()
            if ($name -notin $members) { continue }
            if ($payload.ContainsKey($name)) { throw "Duplicate native map member $name." }
            $offset = [BitConverter]::ToUInt32($data,$entry)
            $length = [BitConverter]::ToUInt32($data,$entry+4)
            if ($offset -lt 8 -or $length -eq 0 -or [long]$offset+$length -gt $index) { throw "Invalid map member $name." }
            $bytes = [byte[]]::new($length)
            [Array]::Copy($data,$offset,$bytes,0,$length)
            $payload[$name] = $bytes
        }
    }
    finally { if ($archive) { $archive.Dispose() } }
}
if (!$payload.ContainsKey('COOPMAP.GOL') -and $GoalFolder) {
    $goal = Join-Path (Resolve-Path -LiteralPath $GoalFolder).Path 'COOPMAP.GOL'
    $payload['COOPMAP.GOL'] = [IO.File]::ReadAllBytes($goal)
}
foreach ($name in $members) {
    if (!$payload.ContainsKey($name) -or !$payload[$name].Length) { throw "Missing $name. Keep the GOL beside your editable map and pass -GoalFolder if the editor omitted it." }
}
$objects = [Text.Encoding]::ASCII.GetString($payload['COOPMAP.O'])
if (($objects -split '\r?\n' | Where-Object { $_ -match '^\s*(LOGIC|TYPE):\s*PLAYER\s*$' }).Count -ne 1) {
    throw 'Specify exactly one native Player / Eye in the object file.'
}
[IO.Directory]::CreateDirectory($output) | Out-Null
foreach ($name in $members) { [IO.File]::WriteAllBytes((Join-Path $output $name),$payload[$name]) }
Get-FileHash -Algorithm SHA256 -LiteralPath ($members | ForEach-Object { Join-Path $output $_ })

