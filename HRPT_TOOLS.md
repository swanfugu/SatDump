# SatDump 1.2.2 + HRPT tools

This is an **unofficial** version of [SatDump](https://github.com/SatDump/SatDump) 1.2.2, with a few additions.
Please do not report issues with it to the SatDump developers. Like SatDump, it is under the GPLv3 license, and the full source is in this repository.

## Fill Missing Data (METEOR HRPT, NOAA HRPT, MetOp AHRPT)
Lines lost to signal drop-outs are normally left out, so the image ends up shorter. With this option, an additional
"(Filled)" product is created with every line where it belongs. `Max Fill Lines` is the longest gap to interpolate. With 0, the default, all gaps are left black.

## Live GGAK (ELEKTRO-L, ARKTIKA-M)
The SKL and SKIF instruments are decoded and plotted live. CSV files and graphs are saved to the output folder.
The decoding comes from newer versions of SatDump. Scaling is empirical, so values are only indicative.

## Signal Monitor (Recorder > Processing)
Works with any live pipeline that reports SNR or lock.
- **Sound** > **Signal tone**: pitch follows the SNR, to aim an antenna by ear. Steady when locked, pulsing when not
- **Sound** > **Radio**: a few kHz of the actual signal, as on a SSB receiver. If it has a carrier (METEOR and NOAA HRPT, GGAK...), it is a whistle
  that slides with the doppler, and is retuned when it gets out of range. Other signals only sound like noise
- **Sound** > **Data**: the demodulated bits, like listening to a modem. Repeating patterns in the data are heard as a buzz, and it turns into noise without a signal
- **Loss Alarm**: three falling beeps when the signal is lost, two rising beeps when it is back
- **Signal Log**: writes `signal_log.csv` every second, with SNR, lock, and satellite / rotator position if tracking is used

## Automatic recovery after losing the signal (all PM and PSK modes)
Without a signal, the demodulator used to wander off in frequency, and could then get stuck on noise or interference until
processing was stopped and started again. It now remembers where the signal was, follows its doppler drift, and goes back there until it is recovered.
Can be disabled with `"carrier_watchdog": false` in the demodulator's parameters, in the pipeline file.

## Notes on the Windows version
- SDRplay : the official API has to be installed, as it is not included anymore
- LimeSDR USB : not supported, as the FX3 SDK it needs is not available for download anymore
