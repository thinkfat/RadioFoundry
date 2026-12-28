<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 The RadioFoundry Authors -->

# DB25-D PRO Codec 2 bench test

## Initial decoder

The timed decoder ran on the C-SKY soft-float build from the Codec 2 worktree. DebugLink started the job over the
programming cable with the RAM-only TX limit set to block. The input was 104 consecutive Codec 2 3200 frames encoded
from the repository's `test_transmission.pcm` synthesized speech by an external reference encoder.

| Measurement | Result |
|---|---:|
| Frames decoded | 104 |
| Decode time, minimum | 218.311 ms |
| Decode time, mean | 328.526 ms |
| Decode time, maximum | 520.256 ms |
| Frames at or above 20 ms | 104 |
| Minimum free stack on the benchmark task | 920 bytes |
| Predecoded speaker blocks played | 104 |
| Longest interval between speaker callbacks | 20.054 ms |
| Speaker callback gaps over 30 ms | 0 |
| Change in the modem's speaker queue underrun counter | 0 |

The timing pass measured the floating-point reference decoder with the speaker off. The playback pass switched
temporarily to idle FM and fed the predecoded samples to the speaker path. Playback continuity measures the PCM path.
The owner reported that the speech was clearly audible, with no clarity problems.

Real-time decoding needs a faster synthesis implementation before those measurements can be combined.

The build option and command replies are documented in [DebugLink](../../../spec/debuglink.md#314-audio_probe).

## Decoder optimization

Every run used the same 104-frame fixture and the same TX-blocked setup. The benchmark task timed the work
on the radio. The host started the test and read its results.

| Build | Spectrum mean | Harmonics mean | Synthesis mean | Decode mean | Decode maximum | Late frames |
|---|---:|---:|---:|---:|---:|---:|
| Profiled floating-point reference | 157.93 ms | 52.81 ms | 116.57 ms | 334.56 ms | 520.67 ms | 104 |
| Fixed-point forward FFT | 10.71 ms | 51.89 ms | 116.08 ms | 186.52 ms | 364.23 ms | 104 |
| Forward and inverse FFTs | 4.56 ms | 23.59 ms | 1.98 ms | 30.79 ms | 53.59 ms | 104 |
| FFTs and fixed-point harmonic preparation | 4.27 ms | 1.95 ms | 1.77 ms | 8.73 ms | 18.89 ms | 0 |
| FFTs and fixed-point harmonic preparation, repeat | 4.42 ms | 2.07 ms | 2.10 ms | 9.15 ms | 17.55 ms | 0 |

With both FFTs, the harmonic preparation stage includes the power calculation across the bins. The final
build uses fixed-point reciprocals, gain and phase for that stage. Both runs met the 20 ms decode deadline.
The benchmark task had at least 1,480 bytes of free stack on its 5,120-byte stack. These measurements cover an
idle modem, with playback tested separately.

Speaker playback of the final build delivered all 104 predecoded blocks. The longest interval between
callbacks was 20.046 ms, with zero callback gaps over 30 ms and no change in the speaker underrun counter.

## Paced speaker playback

Build `ab2f97b5` decoded 15 repeats of the 104-frame fixture while the speaker callback consumed a two-block
PCM queue. The radio started on an idle FM channel with the RAM-only TX limit set to block.

| Measurement | Result |
|---|---:|
| Frames decoded | 1,560 |
| PCM blocks delivered | 1,560 |
| Decode time, minimum | 6.851 ms |
| Decode time, mean | 10.162 ms |
| Decode time, maximum | 24.739 ms |
| Frames at or above 20 ms | 45 (2.9%) |
| Minimum free stack on the benchmark task | 1,144 bytes |
| Longest interval between speaker callbacks | 20.079 ms |
| Speaker callback gaps over 30 ms | 0 |
| PCM queue underruns | 0 |
| Producer queue timeouts | 0 |
| Change in the modem's speaker queue underrun counter | 0 |

All blocks reached the speaker path over 31.2 seconds of audio. The run failed the benchmark's requirement that each
decode finish in under 20 ms. The queue absorbed the longer decodes for this fixture. Decode timings use elapsed
time, which includes preemption by other tasks.

## Task-switch profile

Build `7ca035a0` timed the same fixture with the speaker off, then with the two-block PCM queue feeding the
speaker. TX stayed blocked on the idle FM channel throughout both runs.

| Measurement | Speaker off | Paced playback |
|---|---:|---:|
| Frames decoded | 104 | 1,560 |
| Longest elapsed decode | 28.923 ms | 25.871 ms |
| Time switched out during the longest decode | 21.628 ms | 18.133 ms |
| Maximum time with the decoder task selected | 7.840 ms | 8.811 ms |
| Frames with elapsed time at or above 20 ms | 1 | 94 |
| Frames still at or above 20 ms after subtracting time switched out | 0 | 0 |

All 1,560 PCM blocks reached the speaker path. The longest speaker callback interval was 20.213 ms, and there
were no callback gaps over 30 ms, underruns in either queue, or producer timeouts. Task switches accounted
for every 20 ms overrun in these runs. The remaining decode time includes interrupt service while the decoder
task was selected. These runs used the benchmark task's low priority and an idle FM receiver.

## Benchmark priority

Build `0e581d27` raised the benchmark task from priority 1 to 2, above housekeeping and below the radio
and audio tasks. The same fixture ran with TX blocked on the same idle FM channel.

| Measurement | Speaker off | Paced playback |
|---|---:|---:|
| Frames decoded | 104 | 1,560 |
| Longest elapsed decode | 20.122 ms | 21.592 ms |
| Time switched out during the longest decode | 12.788 ms | 13.581 ms |
| Maximum time with the decoder task selected | 7.693 ms | 8.264 ms |
| Frames with elapsed time at or above 20 ms | 1 | 81 |
| Frames still at or above 20 ms after subtracting time switched out | 0 | 0 |

All 1,560 PCM blocks reached the speaker path. The longest interval between callbacks was 20.128 ms, with
zero callback gaps over 30 ms, underruns in either queue, or producer timeouts. Compared with the preceding
priority-1 trial, the worst elapsed decode during playback fell from 25.871 ms to 21.592 ms, and the number
of elapsed decodes at or above 20 ms fell from 94 to 81. Every remaining overrun involved preemption.

## DebugLink polling comparison

Three consecutive paced runs used build `0e581d27`, the same idle FM channel with TX blocked, and 15 repeats
of the same fixture. The host either waited 33 seconds before requesting the result or polled every 250 ms.

| Run | Longest elapsed decode | Frames at or above 20 ms | Maximum time with the decoder task selected |
|---|---:|---:|---:|
| Quiet link | 20.535 ms | 18 | 8.162 ms |
| Status polling | 20.277 ms | 1 | 8.547 ms |
| Quiet link, repeat | 16.896 ms | 0 | 8.135 ms |

Each run delivered all 1,560 PCM blocks with zero callback gaps over 30 ms, queue underruns, or producer
timeouts. All decodes took less than 20 ms after subtracting time switched out. The two quiet runs differed
by 18 deadline misses, and the polled run fell between them. The measurements do not establish an effect
from polling.

## Task attribution

Build `b8bf9ddf` kept the benchmark at priority 2 and recorded which tasks were selected while it was switched
out. Two runs used the same idle FM channel with TX blocked and 15 repeats of the same fixture.

| Measurement | Quiet link | Status polling |
|---|---:|---:|
| Longest elapsed decode | 21.015 ms | 15.868 ms |
| Time switched out during the longest decode | 12.731 ms | 8.028 ms |
| Radio control task time during the longest decode | 11.416 ms | 7.263 ms |
| Frames at or above 20 ms | 63 | 0 |
| Frames still at or above 20 ms after subtracting time switched out | 0 | 0 |

In the quiet run the radio task accounted for 711.620 ms across all late frames, or 91% of the time attributed
to other tasks. Input accounted for 34.257 ms, DMR for 12.262 ms, the host for 12.104 ms, and audio for 7.964 ms.
Time attributed to a task includes interrupts serviced while it was selected. Both runs delivered all 1,560
blocks with zero callback gaps over 30 ms, queue underruns, or producer timeouts.

## Radio poll phases

Build `24890891` labeled radio task phases in the same scheduler trace. Two runs used the same idle FM
channel, priority-2 decoder, and TX block, with 15 repeats of the same fixture.

| Measurement | Quiet link | Status polling |
|---|---:|---:|
| Longest elapsed decode | 18.960 ms | 22.573 ms |
| Time switched out during the longest decode | 12.177 ms | 14.958 ms |
| Time in the remaining radio poll during the longest decode | 8.906 ms | 9.216 ms |
| Time in the hardware status read during the longest decode | 0.696 ms | 0.663 ms |
| Frames at or above 20 ms | 0 | 25 |
| Frames still at or above 20 ms after subtracting time switched out | 0 | 0 |

Across the 25 late frames, the remaining poll accounted for 230.564 ms of attributed time switched out.
The status read accounted for 16.737 ms, APRS for 6.185 ms, the volume poll for 0.580 ms, and the battery
poll for 0.376 ms. The remainder includes several paths in the main poll that the trace does not yet
distinguish. Both runs delivered all 1,560 blocks with zero callback gaps over 30 ms, queue underruns, or
producer timeouts.

## Receive-state processing

Build `f5364e8a` split the main radio poll into smaller phases while keeping the channel, fixture, TX block,
and task priorities from the previous test.

| Measurement | Quiet link | Status polling |
|---|---:|---:|
| Longest elapsed decode | 17.399 ms | 23.041 ms |
| Time switched out during the longest decode | 9.566 ms | 14.564 ms |
| Receive-state phase during the longest decode | 5.557 ms | 8.863 ms |
| Frames at or above 20 ms | 0 | 46 |
| Frames still at or above 20 ms after subtracting time switched out | 0 | 0 |

Receive-state processing accounted for 406.653 ms across the 46 late frames. This phase starts after the
status and signal-level work and includes scan, roaming, and squelch. The hardware status read accounted
for 29.776 ms across those frames. Both runs delivered all 1,560 blocks with zero callback gaps over 30 ms,
queue underruns, or producer timeouts.

## Scan time in the receive phase

Build `8fb6c4d0` split receive-state processing into scan, roaming, squelch, and the remaining work. The
polled pass delivered all 1,560 blocks with zero callback gaps over 30 ms, queue underruns, or producer
timeouts. There were 46 decodes at or above 20 ms elapsed, and none at or above 20 ms after subtracting
time switched out.

| Measurement | Result |
|---|---:|
| Longest elapsed decode | 21.919 ms |
| Time switched out during the longest decode | 14.187 ms |
| Scan phase during the longest decode | 9.114 ms |
| Scan phase time across all 46 late frames | 417.689 ms |
| Maximum decode time with the decoder task selected | 8.479 ms |

Roaming and squelch accounted for zero attributed time in the late frames. The view immediately after
the run showed dual watch active. The radio's idle state alone does not establish that the receiver
stayed on a fixed channel during these tests.

## Fixed-channel comparison

Two paced passes on build `8fb6c4d0` used the same fixture, 250 ms DebugLink status polling, and TX block.
The first pass used the existing dual-watch pair. For the second, dual watch was stopped on its selected FM
channel, and the scan view confirmed it stayed off. The pair and selected side were restored afterward.

| Measurement | Dual watch | Fixed channel |
|---|---:|---:|
| Longest elapsed decode | 22.878 ms | 12.424 ms |
| Time switched out during the longest decode | 14.637 ms | 4.414 ms |
| Time attributed to scan during the longest decode | 9.132 ms | 0.017 ms |
| Maximum decode time with the decoder task selected | 8.522 ms | 8.359 ms |
| Frames at or above 20 ms | 4 | 0 |
| Frames still at or above 20 ms after subtracting time switched out | 0 | 0 |

Both passes delivered all 1,560 blocks with zero callback gaps over 30 ms, queue underruns, or producer
timeouts. The fixed-channel decoder met the 20 ms deadline throughout the fixture.

## Encoder loopback

Build `705935b5` encoded the 104-frame PCM fixture on the radio and decoded its own frames, with the speaker off, TX
blocked, and dual watch stopped on an FM channel. It then played the decoded PCM three times. Build `d24c4517` had
restarted during the same test: the offline encoder kept the idle task from feeding the watchdog. `705935b5`
waits 20 ms between frames, outside the measurements.

| Measurement | Encoder | Decoder |
|---|---:|---:|
| Mean time per frame | 278.0 ms | 8.0 ms |
| Longest time | 302.8 ms | 10.8 ms |
| Frames at or above 20 ms | 102 | 0 |

| Encoder stage | Mean per frame | Share |
|---|---:|---:|
| Pitch and voicing | 231.4 ms | 83% |
| Windowing and LPC | 14.0 ms | 5% |
| LSP search and packing | 32.6 ms | 12% |

All three playbacks delivered 104 blocks with zero callback gaps over 30 ms or queue underruns. The benchmark task had
1,444 bytes of stack free. The owner heard the playback and reported clear speech.

These timings are for the floating-point encoder. It is too slow for real-time voice.

## Integer encoder

Build `52920787` moved the pitch search, LPC autocorrelation, and LSP root search to integers. The loopback test ran
again with the same fixture, the speaker off, TX blocked, and dual watch stopped on an FM channel.

| Measurement | Floating point | Integer |
|---|---:|---:|
| Mean encode time per frame | 278.0 ms | 9.5 ms |
| Longest encode | 302.8 ms | 15.1 ms |
| Frames at or above 20 ms | 102 | 0 |
| Pitch and voicing, mean | 231.4 ms | 5.8 ms |
| Windowing and LPC, mean | 14.0 ms | 1.7 ms |
| LSP search and packing, mean | 32.6 ms | 2.0 ms |

The times are elapsed, so they include other tasks that ran during a frame. All three playbacks of the decoded result
delivered 104 blocks with zero callback gaps over 30 ms or queue underruns. The benchmark task had 1,444 bytes of
stack free. The owner reported that the speech was clear. Encoding ran offline: the test did not take live microphone audio or run the modem's transmit path.

## Live microphone

Build `023e64e4` recorded 10 s of the owner speaking, with TX blocked and dual watch stopped on an FM
channel. Each 20 ms block went through the radio's microphone gain and was encoded as it arrived. Playback then
decoded the kept frames live.

| Measurement | Encode while recording | Decode while playing |
|---|---:|---:|
| Frames | 500 | 500 |
| Mean time per frame | 9.5 ms | 8.9 ms |
| Longest time | 14.3 ms | 12.0 ms |
| Frames at or above 20 ms | 0 | 0 |
| Callback gaps over 30 ms | 0 | 0 |

No microphone block was lost, and the longest time from a block's arrival to its encoded frame was 14.5 ms. Playback had
no queue underruns or producer timeouts. The input peaked at 11,254 of 32,767 before the microphone gain and 17,848
after it. The owner heard the recording played back on the connected microphone's built-in speaker. The modem's
transmit path was not running.
