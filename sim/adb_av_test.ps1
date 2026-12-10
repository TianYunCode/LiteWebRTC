param(
    [string]$Serial = '121624048Y101016',
    [string]$Device = 'DeepEye_1001',
    [ValidateRange(1, 5)][int]$Rounds = 1,
    [ValidateRange(5, 60)][int]$DwellSeconds = 8
)
$ErrorActionPreference = 'Stop'
# Test fixture only. Run with the matching native simulator online and the App
# on its device list. Never operates pairing, deletion or device settings.
function Ui {
    & adb -s $Serial shell uiautomator dump /sdcard/lite-av-validation.xml | Out-Null
    if ($LASTEXITCODE -ne 0) { throw 'Cannot read phone UI' }
    [xml]((& adb -s $Serial shell cat /sdcard/lite-av-validation.xml) -join '')
}
function Bounds($Node) {
    if ($Node.GetAttribute('bounds') -notmatch '^\[(\d+),(\d+)\]\[(\d+),(\d+)\]$') { throw 'Bad UI bounds' }
    @([int]$Matches[1], [int]$Matches[2], [int]$Matches[3], [int]$Matches[4])
}
function Tap($Node) {
    $box = Bounds $Node
    & adb -s $Serial shell input tap ([int](($box[0] + $box[2]) / 2)) ([int](($box[1] + $box[3]) / 2))
    if ($LASTEXITCODE -ne 0) { throw 'ADB tap failed' }
}
try {
    for ($round = 1; $round -le $Rounds; $round++) {
        foreach ($mode in @('preview', 'call')) {
            $ui = Ui
            $identity = $ui.SelectNodes('//node[@text]') | Where-Object { $_.GetAttribute('text') -eq $Device } | Select-Object -First 1
            if (-not $identity) { throw "Expected device list containing $Device; no navigation attempted" }
            $location = Bounds $identity
            $buttonText = if ($mode -eq 'preview') { '预览' } else { '通话' }
            $candidates = @($ui.SelectNodes('//node[@text]') | Where-Object {
                if ($_.GetAttribute('text') -ne $buttonText) { return $false }
                $b = Bounds $_
                $b[1] -ge $location[3] -and $b[1] -lt $location[3] + 400
            })
            if ($candidates.Count -ne 1) { throw "Ambiguous $mode button for $Device" }
            Tap $candidates[0]
            $heading = if ($mode -eq 'preview') { '实时画面' } else { '视频通话' }
            $opened = $false
            for ($attempt = 0; $attempt -lt 4; $attempt++) {
                Start-Sleep -Seconds 1
                $ui = Ui
                if (@($ui.SelectNodes('//node[@text]') | Where-Object { $_.GetAttribute('text') -eq $heading }).Count) {
                    $opened = $true
                    break
                }
            }
            if (-not $opened) { throw "$mode did not enter expected screen" }
            Start-Sleep -Seconds $DwellSeconds
            $ui = Ui
            $fps = $ui.SelectNodes('//node[@text]') | Where-Object { $_.GetAttribute('text') -match '^\d+ fps$' } | Select-Object -First 1
            if (-not $fps -or $fps.GetAttribute('text') -notmatch '^[1-9]\d* fps$') { throw "$mode has no advancing FPS indicator" }
            $end = @($ui.SelectNodes('//node[@content-desc]') | Where-Object { $_.GetAttribute('content-desc') -eq '结束当前会话' })
            if ($end.Count -ne 1) { throw 'Expected one end-session control' }
            Write-Output "PASS round=$round mode=$mode device=$Device fps=$($fps.GetAttribute('text'))"
            Tap $end[0]
            Start-Sleep -Seconds 1
            $ui = Ui
            if (-not @($ui.SelectNodes('//node[@text]') | Where-Object { $_.GetAttribute('text') -eq $Device }).Count) {
                throw 'End session did not return to device list'
            }
            Write-Output "PASS round=$round mode=$mode returned-to-device-list"
        }
    }
} finally {
    & adb -s $Serial shell rm /sdcard/lite-av-validation.xml | Out-Null
}
