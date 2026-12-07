# Shows today's row of docs/project/weeks/<ISO week>.md as a Windows notification that stays
# on screen until it is dismissed. Read-only: it never changes the repo.
#
#   powershell -ExecutionPolicy Bypass -File tools/project/remind.ps1 [-Date 2026-12-08] [-DryRun]
#
# ASCII only on purpose: Windows PowerShell 5.1 misreads UTF-8 scripts without a BOM.
param(
    [datetime]$Date = (Get-Date),
    [switch]$DryRun
)
$ErrorActionPreference = 'Stop'
$inv  = [Globalization.CultureInfo]::InvariantCulture
$repo = Split-Path (Split-Path $PSScriptRoot -Parent) -Parent

# The ISO week is the week of this week's Thursday.
$thursday = $Date.Date.AddDays(3 - (([int]$Date.DayOfWeek + 6) % 7))
$week     = '{0}-W{1:00}' -f $thursday.Year, ([math]::Floor(($thursday.DayOfYear - 1) / 7) + 1)
$file     = Join-Path $repo "docs/project/weeks/$week.md"

$title = 'Traveo: no plan for today'
$body  = "Write docs/project/weeks/$week.md, or it's a rest day."

if (Test-Path $file) {
    $day = $Date.ToString('ddd', $inv) + ' ' + $Date.Day
    $row = Get-Content $file -Encoding UTF8 |
        Where-Object { $_ -match ('^\|\s*\*\*' + $day + '\*\*\s*\|') } |
        Select-Object -First 1
    if ($row) {
        $cells = $row.Trim().Trim('|').Split('|')
        $time  = $cells[1].Trim()
        $task  = ($cells[2..($cells.Count - 1)] -join '|').Trim()
        if ("$time $task" -match '^\W*Off\b' -or $task -match '^\W*Off\b') {
            if ($DryRun) { "$week $day | off, nothing to show" }
            exit 0
        }
        if ($task.Contains([string][char]0x2705)) {
            $title = "Traveo: today's task is already done"
            $body  = "Free evening, or pull tomorrow's task (hard stop 22:30)."
        } else {
            $title = "Traveo: $time"
            $body  = $task -replace '\*\*|~~|`', ''
            if ($body.Length -gt 160) { $body = $body.Substring(0, 157) + '...' }
        }
    }
}

if ($DryRun) { "$week | $title | $body"; exit 0 }

[void][Windows.UI.Notifications.ToastNotificationManager, Windows.UI.Notifications, ContentType = WindowsRuntime]
[void][Windows.Data.Xml.Dom.XmlDocument, Windows.Data.Xml.Dom, ContentType = WindowsRuntime]
$t = [Security.SecurityElement]::Escape($title)
$b = [Security.SecurityElement]::Escape($body)
$xml = New-Object Windows.Data.Xml.Dom.XmlDocument
# scenario="reminder" keeps the toast on screen; Windows honours it only if there is a button.
$xml.LoadXml(@"
<toast scenario="reminder">
  <visual><binding template="ToastGeneric"><text>$t</text><text>$b</text></binding></visual>
  <actions>
    <input id="snooze" type="selection" defaultInput="15">
      <selection id="15" content="15 minutes"/><selection id="60" content="1 hour"/>
    </input>
    <action activationType="system" arguments="snooze" hint-inputId="snooze" content=""/>
    <action activationType="system" arguments="dismiss" content=""/>
  </actions>
  <audio src="ms-winsoundevent:Notification.Reminder"/>
</toast>
"@)
$appId    = '{1AC14E77-02E7-4E5D-B744-2EB1AE5198B7}\WindowsPowerShell\v1.0\powershell.exe'
$notifier = [Windows.UI.Notifications.ToastNotificationManager]::CreateToastNotifier($appId)
$notifier.Show((New-Object Windows.UI.Notifications.ToastNotification $xml))
"shown ($($notifier.Setting)): $title | $body"
