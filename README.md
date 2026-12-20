
<img src="icon.svg" width="192" alt="ROBUSTO's logo: a rattlesnake coiled round a cup of espresso, its head on the rim and its rattle raised behind the cup">

### ROBUSTO OFDM modem

A robust OFDM data modem for audio channels, such as voice radios, sound cards and a speaker to a microphone: 2400 Hz wide, with polar codes and BPSK to QAM256, from 0.1 to 14 kb/s.
It is the modem of [Rattlechan](https://github.com/aicodix/rattlechan), and the successor of NEXT, the `next` branch of [aicodix/modem](https://github.com/aicodix/modem): the two can't decode each other's frames.

Try it in the browser: [aicodix.github.io/robusto](https://aicodix.github.io/robusto/)

Quick start:

Create file ```uncoded.dat``` with ```2048``` bits of random data:

```
dd if=/dev/urandom of=uncoded.dat bs=1 count=256
```

Encode file ```uncoded.dat``` to ```encoded.wav``` [WAV](https://en.wikipedia.org/wiki/WAV) audio file with 48000 Hz sample rate and 32 bit float samples, in a frame of at most 2 seconds:

```
./encode encoded.wav 48000 32 ANONYMOUS 2 uncoded.dat
```

Start recording to ```recorded.wav``` audio file and stop after 5 seconds:

```
sox -d -c 1 -e float recorded.wav
```

Start playing ```encoded.wav``` audio file:

```
play encoded.wav
```

Decode ```recorded.wav``` audio file to ```decoded.dat``` file:

```
./decode recorded.wav decoded.dat
```

Compare original ```uncoded.dat``` with ```decoded.dat```:

```
diff -s uncoded.dat decoded.dat
```

### Stream Audio

This currently works on macOS and Linux only.

Stream live audio into the decoder:

```
sox -q -d -c 1 -e float -t wav - | ./decode - decoded.dat
```

Stream audio out of the encoder:

```
./encode - 48000 32 ANONYMOUS 2 uncoded.dat | play -q -
```

### Supported Modes

All modes need a bandwidth of 2400 Hz.
The encoder picks the mode from SECONDS and the length of the input: the lowest efficiency index, the most robust mode, that carries all of the input in a frame of at most SECONDS, and of those the shortest frame, from the BPSK modes only for a negative SECONDS.
An input that no mode carries in at most SECONDS is refused.
The decoder writes the whole payload of the mode, so a shorter input comes back padded with zeros.
The code bits of a frame are split into polar codewords of up to 65536 bits, each with its own 32 bit CRC, and interleaved across the whole frame.
QAM64 frames always have three codewords, or six in the longest frames, the others a power of two of them.

These are the frames for each number of payload symbols, and the SECONDS for which they are the longest allowed:

| Symbols | Duration |  SECONDS |
| ------- | -------- | -------- |
|       4 |     1.0s |        1 |
|       8 |     1.5s |        2 |
|      16 |     2.6s |   3 .. 4 |
|      32 |     4.8s |   5 .. 9 |
|      64 |     9.2s | 10 .. 17 |
|     128 |    17.9s | 18 .. 35 |
|     256 |    35.4s | 36 .. 60 |

These are the efficiencies, the payload grows with the number of symbols.
The bitrate is that of the payload symbols, each 41/300 seconds long, without the three symbols of sync and preamble before them.
The threshold is the noise level of `awgn` from [disorders](https://github.com/aicodix/disorders) at which half of the frames of 32 symbols decode on AWGN with CFO and SFO, a higher level is more noise.

| Index | Modulation | Code rate | Bits per tone | Payload per symbol |  Bitrate | Threshold |
| ----- | ---------- | --------- | ------------- | ------------------ | -------- | --------- |
|     0 | QPSK       |      3/16 |         0.375 |                12B |  0.7kb/s |      -1.0 |
|     1 | QPSK       |      4/16 |           0.5 |                16B |  0.9kb/s |      -1.9 |
|     2 | QPSK       |      5/16 |         0.625 |                20B |  1.2kb/s |      -2.8 |
|     3 | QPSK       |      6/16 |          0.75 |                24B |  1.4kb/s |      -3.6 |
|     4 | QPSK       |      8/16 |             1 |                32B |  1.9kb/s |      -4.8 |
|     5 | QPSK       |      9/16 |         1.125 |                36B |  2.1kb/s |      -5.5 |
|     6 | QPSK       |     10/16 |          1.25 |                40B |  2.3kb/s |      -6.2 |
|     7 | QPSK       |     12/16 |           1.5 |                48B |  2.8kb/s |      -7.6 |
|     8 | QPSK       |     13/16 |         1.625 |                52B |  3.0kb/s |      -8.3 |
|     9 | QAM16      |      7/16 |          1.75 |                56B |  3.3kb/s |      -9.1 |
|    10 | QAM16      |      8/16 |             2 |                64B |  3.7kb/s |      -9.8 |
|    11 | QAM16      |      9/16 |          2.25 |                72B |  4.2kb/s |     -10.8 |
|    12 | QAM16      |     10/16 |           2.5 |                80B |  4.7kb/s |     -11.7 |
|    13 | QAM16      |     11/16 |          2.75 |                88B |  5.2kb/s |     -12.6 |
|    14 | QAM16      |     12/16 |             3 |                96B |  5.6kb/s |     -13.4 |
|    15 | QAM16      |     13/16 |          3.25 |               104B |  6.1kb/s |     -14.6 |
|    16 | QAM16      |     14/16 |           3.5 |               112B |  6.6kb/s |     -15.8 |
|    17 | QAM64      |     11/16 |         4.125 |               132B |  7.7kb/s |     -17.7 |
|    18 | QAM64      |     12/16 |           4.5 |               144B |  8.4kb/s |     -18.8 |
|    19 | QAM64      |     13/16 |         4.875 |               156B |  9.1kb/s |     -20.1 |
|    20 | QAM64      |     14/16 |          5.25 |               168B |  9.8kb/s |     -21.5 |
|    21 | QAM256     |     11/16 |           5.5 |               176B | 10.3kb/s |     -22.2 |
|    22 | QAM256     |     12/16 |             6 |               192B | 11.2kb/s |     -23.7 |
|    23 | QAM256     |     13/16 |           6.5 |               208B | 12.2kb/s |     -25.2 |
|    24 | QAM256     |     14/16 |             7 |               224B | 13.1kb/s |     -26.8 |
|    25 | QAM256     |     15/16 |           7.5 |               240B | 14.0kb/s |     -28.9 |

The BPSK modes are for bad channels and only picked on request, with a negative SECONDS for the encoder, or with "BPSK only" on the page:

```
./encode encoded.wav 48000 32 ANONYMOUS -5 uncoded.dat
```

Their low rates survive fast fading, 6/16 and 8/16 are for phase noise.
Decoded are the frames of 32 symbols out of 64 on a [Watterson](https://github.com/aicodix/disorders) channel with a delay of 2 ms and a spread of 0.5 or 1 Hz, without noise:

| Index | Code rate | Bits per tone | Payload per symbol |  Bitrate | Decoded at 0.5 Hz | Decoded at 1 Hz |
| ----- | --------- | ------------- | ------------------ | -------- | ----------------- | --------------- |
|    26 |      1/16 |        0.0625 |                 2B |  0.1kb/s |               95% |             66% |
|    27 |      2/16 |         0.125 |                 4B |  0.2kb/s |               92% |             58% |
|    28 |      3/16 |        0.1875 |                 6B |  0.4kb/s |               89% |             52% |
|    29 |      4/16 |          0.25 |                 8B |  0.5kb/s |               89% |             50% |
|    30 |      6/16 |         0.375 |                12B |  0.7kb/s |               88% |             42% |
|    31 |      8/16 |           0.5 |                16B |  0.9kb/s |               89% |             42% |

### Pings

A ping is a frame without payload, only the call sign and a value from 0 to 31, as robust as a frame can be and about half a second long:

```
./encode ping.wav 48000 32 ANONYMOUS 0 7
```

The decoder reports it as ```ping 7 received``` and writes no output file for it.

These values have a meaning, the others are unassigned:

| Value | Meaning |
| ----- | ------- |
|     0 | A normal ping, to be ignored: it only says who is on the air |
|     1 | A request: every station that hears it answers with a pong, a ping 0 of its own call sign |
|    31 | A distress signal: the station runs out of memory for lack of airtime |

### PTT by Tone

A radio interface can key the transmitter by a tone instead of VOX: the left channel carries the frame, the right one a 12 kHz sine for as long as the transmission lasts, from the start of the leading noise to the end of the last symbol.
The transmitter is released as soon as the interface notices the end of the tone, which can be much sooner than VOX does, and also when the program dies or the cable falls out.
On the page, turn on "PTT by 12 kHz tone" before playing.
If the radio takes longer to key than the leading noise lasts, the start of the frame is lost: make the noise longer with its slider. "test" plays only that noise, with the tone if it is on, for setting levels without sending a frame.
Saved WAV files keep their single channel without the tone.
The level of the tone is in dB of a full scale sine. At the default of -6 dB it has about the power of the frame.

### Digital Repeater

`repeat` is a store and forward repeater, a digipeater, that runs until stopped, for example on a Raspberry Pi with a USB sound card between two radios or a single one.
It reads the receiver as raw signed 16 bit little endian mono samples from stdin and writes the same to stdout for the transmitter, or stereo with PTT by tone, a sample out for each sample in, silence while it doesn't transmit.
It decodes every frame, and once the channel was free for a while sends each again exactly as it came, in the same mode and with the same call sign and payload. It keeps the seed value of each symbol it received and tries it first when sending, so a frame from this encoder goes out with the very seeds it was sent with, encoded about 24 times faster than with a search of its own.
Frames waiting go out seamlessly, each sync right after the last symbol of the frame before, in one transmission that starts with a long leading noise, 8 symbols or about 1.1 seconds by default (`-n`), so VOX and squelch don't cut off the first frame.
It receives seamless frames just as well.
A time-out timer ends a transmission after 60 seconds (`-T`): it starts another frame only if that ends within the time, the first one always, and the frames left wait for the next free channel, so others get the channel back.
It doesn't repeat frames with its own call sign, nor one it heard or repeated within the last 60 seconds, so two repeaters within range of each other don't send the same frame back and forth.
Pings are for the stations that hear them, so it never repeats them, of any value: it answers a ping 1 with a pong, a ping 0 of its own call sign, and ignores all others.
At the end of a transmission it identifies with a ping 0 of its own call sign, at most every 10 minutes, or never with `-i 0`.
Frames wait in a ring of 1 MiB of memory (`-m`), taken once at start, so the repeater uses the same memory however long it runs, about 14 MB in all, most of it the decoder. That holds about 18 minutes of airtime in the densest mode, far more in the robust ones, and at least 15 of the largest frames of 64 KiB.
Without the airtime to send them, it drops the frames that no longer fit and sends a distress signal right away, without waiting for a free channel: a ping 31 of its own call sign, at most once a minute.
As a half duplex radio can't receive while it transmits, the decoder hears silence then, unless asked for full duplex with `-f`.

Build it on the Pi with ```make CXX="g++ -march=native" repeat``` and run it between `arecord` and `aplay`, here with PTT on the RTS line of the serial port of the interface:

```
arecord -q -D plughw:CARD=Device -t raw -f S16_LE -r 48000 -c 1 | ./repeat -R /dev/ttyUSB0 48000 N0CALL | aplay -q -D plughw:CARD=Device -t raw -f S16_LE -r 48000 -c 1 --buffer-time=200000
```

The transmitter stays keyed 300 milliseconds after the audio by default, which has to be longer than the buffer of `aplay`.
Use `-D` for the DTR line, `-P` for PTT by tone, or none of them for VOX.
With `-P` the output has two channels, so `aplay` needs `-c 2`. The tone goes through the same buffers as the frames, so it keys and releases in step with them, and `-t` only says how long the receiver stays muted after the audio:

```
arecord -q -D plughw:CARD=Device -t raw -f S16_LE -r 48000 -c 1 | ./repeat -P -6 48000 N0CALL | aplay -q -D plughw:CARD=Device -t raw -f S16_LE -r 48000 -c 2 --buffer-time=200000
```

The transmitter is keyed right before the leading noise.
However the repeater ends, killed or stopped by the watchdog too, the kernel drops RTS and DTR when it closes the port, which the repeater makes sure of with HUPCL. Check that once with the interface at hand: ```sudo systemctl kill -s KILL repeat``` while it transmits has to unkey the radio.
`./repeat` without arguments lists all options.
It logs to stderr and stops when `arecord` or `aplay` does, so let `systemd` start it again, for example with `/etc/systemd/system/repeat.service`:

```
[Unit]
Description=ROBUSTO repeater
After=sound.target

[Service]
ExecStart=/bin/sh -c 'arecord -q -D plughw:CARD=Device -t raw -f S16_LE -r 48000 -c 1 | /usr/local/bin/repeat -R /dev/ttyUSB0 48000 N0CALL | aplay -q -D plughw:CARD=Device -t raw -f S16_LE -r 48000 -c 1 --buffer-time=200000'
DynamicUser=yes
SupplementaryGroups=audio dialout
Restart=always
RestartSec=5
WatchdogSec=30
NotifyAccess=all

[Install]
WantedBy=multi-user.target
```

With `WatchdogSec` the repeater tells `systemd` after every second of audio that went through it, so a sound card that hangs without an error, which `arecord` or `aplay` would wait on forever, gets it started again after 30 seconds. `NotifyAccess=all` lets it tell, as the shell is the main process of the service.

Enable it with ```sudo systemctl enable --now repeat``` and follow it with ```journalctl -fu repeat```.

The repeater never writes a file, but the journal may: it keeps its log on the SD card when `/var/log/journal` exists.
To keep the whole journal in RAM, at most 16 MiB of it, gone at each boot, put this into `/etc/systemd/journald.conf.d/volatile.conf` and run ```sudo systemctl restart systemd-journald```:

```
[Journal]
Storage=volatile
RuntimeMaxUse=16M
```

If `rsyslog` is installed, it copies the journal into `/var/log` too, so remove it.
With `-q` the repeater logs nothing but errors, which needs no setup at all, but leaves nothing to look at when a site misbehaves.

### Simulating

Prerequisite: [disorders](https://github.com/aicodix/disorders)

Encode ```uncoded.dat``` to audio signal, add [multipath](https://en.wikipedia.org/wiki/Multipath_propagation), [CFO, SFO](https://en.wikipedia.org/wiki/Carrier_frequency_offset), [AWGN](https://en.wikipedia.org/wiki/Additive_white_Gaussian_noise), decode and compare:

```
./encode - 48000 32 ANONYMOUS 2 uncoded.dat | ../disorders/multipath - - ../disorders/multipath.txt 10 | ../disorders/cfo - - 234.567 | ../disorders/sfo - - 147 | ../disorders/awgn - - -20 | ./decode - - | diff -q -s uncoded.dat -
```
