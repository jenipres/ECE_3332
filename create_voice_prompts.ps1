# Run: powershell -ExecutionPolicy Bypass -File .\create_voice_prompts.ps1
# Generates original synthetic Windows voices, then applies a subtle low,
# metallic character effect in pure Python. No actor audio or voice clone used.
Add-Type -AssemblyName System.Speech
$root = Join-Path $PSScriptRoot 'prompts_plain'
New-Item -ItemType Directory -Force -Path $root | Out-Null
$format=[System.Speech.AudioFormat.SpeechAudioFormatInfo]::new(16000,[System.Speech.AudioFormat.AudioBitsPerSample]::Sixteen,[System.Speech.AudioFormat.AudioChannel]::Mono)
$lines=@{
 'yes_sir' = 'Yes, sir.'
 'recording_started' = 'Recording started.'
 'recording_done' = 'Recording done.'
 'playback_complete' = 'Playback complete.'
 'no_memo' = 'No recording is saved.'
 'status' = 'System status displayed.'
 'unknown' = 'Command not recognized.'
 'error' = 'Unable to complete the request.'
 'photo_taken' = 'Picture taken.'
}
foreach($k in $lines.Keys){
 $s=New-Object System.Speech.Synthesis.SpeechSynthesizer
 $s.Rate = -2
 $dest=Join-Path $root ($k+'.wav')
 $s.SetOutputToWaveFile($dest,$format)
 $s.Speak($lines[$k])
 $s.Dispose()
 Write-Host "Generated $dest"
}
py (Join-Path $PSScriptRoot 'style_voice_prompts.py')
if ($LASTEXITCODE -ne 0) { Write-Warning 'Voice processing failed; copy WAV files from prompts_plain to prompts instead.' }
