/*
OFDM modem digital repeater

Copyright 2026 Ahmet Inan <inan@aicodix.de>
*/

#include <atomic>
#include <condition_variable>
#include <csignal>
#include <cerrno>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <iomanip>
#include <iostream>
#include <mutex>
#include <thread>
#include <fcntl.h>
#include <termios.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/un.h>
#include "decoder.hh"
#include "encoder.hh"

static std::atomic<bool> quit(false);

static void handler(int)
{
	quit = true;
}

static void base40_decoder(char *str, int64_t val, int len)
{
	for (int i = len-1; i >= 0; --i, val /= 40)
		str[i] = "  -/0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ"[val%40];
}

static int64_t base40_encoder(const char *str)
{
	int64_t acc = 0;
	for (char c = *str++; c; c = *str++) {
		acc *= 40;
		if (c == '-')
			acc += 2;
		else if (c == '/')
			acc += 3;
		else if (c >= '0' && c <= '9')
			acc += c - '0' + 4;
		else if (c >= 'a' && c <= 'z')
			acc += c - 'a' + 14;
		else if (c >= 'A' && c <= 'Z')
			acc += c - 'A' + 14;
		else if (c != ' ')
			return -1;
	}
	return acc;
}

// the call sign without the leading spaces
struct CallSign
{
	char str[10];
	CallSign(int64_t call_sign)
	{
		base40_decoder(str, call_sign, 9);
		str[9] = 0;
	}
	operator const char *() const
	{
		const char *s = str;
		while (*s == ' ')
			++s;
		return s;
	}
};

// reads raw 16 bit little endian samples from stdin on its own thread, so the capture keeps going while the
// decoder takes its time over a long frame, which can be seconds on a small computer. Waits when the ring is
// full, so a file loses nothing, and a sound card that has to wait reports its own overrun
struct Reader
{
	static const int size = 1 << 21;
	int16_t ring[size];
	std::mutex mutex;
	std::condition_variable filled, emptied;
	int64_t head = 0, tail = 0;
	bool eof = false;
	void run()
	{
		uint8_t buf[4096];
		int16_t samples[sizeof(buf) / 2 + 1];
		int carry = -1;
		while (true) {
			ssize_t got = read(0, buf, sizeof(buf));
			if (got < 0 && errno == EINTR)
				continue;
			if (got <= 0)
				break;
			int num = 0;
			for (ssize_t i = 0; i < got; ++i) {
				if (carry < 0) {
					carry = buf[i];
				} else {
					samples[num++] = carry | buf[i] << 8;
					carry = -1;
				}
			}
			std::unique_lock<std::mutex> lock(mutex);
			emptied.wait(lock, [this, num]{ return head - tail + num <= size; });
			for (int i = 0; i < num; ++i)
				ring[head++ % size] = samples[i];
			filled.notify_one();
		}
		std::lock_guard<std::mutex> lock(mutex);
		eof = true;
		filled.notify_one();
	}
	// up to max samples, waiting at most a tenth of a second for them, 0 if none, -1 after the end of the input.
	// Also gives how many samples are still waiting
	int take(int16_t *out, int max, int64_t &backlog)
	{
		std::unique_lock<std::mutex> lock(mutex);
		filled.wait_for(lock, std::chrono::milliseconds(100), [this]{ return head > tail || eof; });
		int num = std::min<int64_t>(max, head - tail);
		if (!num && eof)
			return -1;
		for (int i = 0; i < num; ++i)
			out[i] = ring[tail++ % size];
		backlog = head - tail;
		emptied.notify_one();
		return num;
	}
};

// keys the transmitter with the RTS or DTR line of a serial port
struct PushToTalk
{
	int fd = -1, line = 0;
	bool serial(const char *device, int which)
	{
		fd = open(device, O_RDWR | O_NOCTTY | O_NONBLOCK);
		if (fd < 0) {
			std::cerr << "Couldn't open \"" << device << "\" for PTT: " << strerror(errno) << std::endl;
			return false;
		}
		line = which;
		// the kernel drops both lines when the port closes, also when the repeater is killed, only with HUPCL
		termios tio;
		if (tcgetattr(fd, &tio) < 0) {
			std::cerr << "Couldn't get the settings of \"" << device << "\": " << strerror(errno) << std::endl;
			return false;
		}
		if (!(tio.c_cflag & HUPCL)) {
			tio.c_cflag |= HUPCL;
			if (tcsetattr(fd, TCSANOW, &tio) < 0) {
				std::cerr << "Couldn't set HUPCL of \"" << device << "\": " << strerror(errno) << std::endl;
				return false;
			}
		}
		// opening the port raises both lines
		int both = TIOCM_RTS | TIOCM_DTR;
		if (ioctl(fd, TIOCMBIC, &both) < 0) {
			std::cerr << "Couldn't clear RTS and DTR of \"" << device << "\": " << strerror(errno) << std::endl;
			return false;
		}
		return true;
	}
	void set(bool on)
	{
		if (fd >= 0 && ioctl(fd, on ? TIOCMBIS : TIOCMBIC, &line) < 0)
			std::cerr << "PTT: " << strerror(errno) << std::endl;
	}
};

struct Config
{
	int64_t call_sign = 0;
	int id_minutes = 10;
	int wait_ms = 500;
	int tail_ms = 300;
	int noise_symbols = 8;
	int hold_seconds = 60;
	int memory_kib = 1024;
	int timeout_seconds = 60;
	bool full_duplex = false;
	bool quiet = false;
	bool tone = false;
	int tone_dB = 0;
};

// where the repeater logs what it does: stderr, or nowhere with -q, as a stream without a buffer writes nothing
static std::ostream nowhere(nullptr);

// what the queue keeps of a frame in front of its payload and seeds
struct Header
{
	int64_t call_sign;
	uint64_t hash;
	int32_t oper_mode, length, symbols;
};

// the frame or ping the encoder sends, taken out of the queue or made up
struct Item : Header
{
	uint8_t data[Common::data_max];
	// the seed value of each symbol as received, so the encoder doesn't search again
	int8_t seeds[Common::symbols_max];
};

// a frame heard or repeated lately, to not repeat it again
struct Seen
{
	uint64_t hash;
	int64_t time;
};

template <typename value, typename cmplx, int rate>
struct Repeater
{
	typedef Decoder<value, cmplx, rate> decoder_type;
	typedef Encoder<value, cmplx, rate> encoder_type;
	static const int seen_max = 1024;
	// at most one distress signal in this many seconds
	static const int distress_seconds = 60;
	enum { idle, noise, frame, stop, tail };
	decoder_type decoder;
	encoder_type encoder;
	// the queue: one ring of bytes of the memory budget, made once, each frame a header, its payload and its
	// seeds, wrapping around at the end, so nothing is allocated or freed while running and no room is lost
	uint8_t *ring;
	int64_t ring_head = 0;
	int queued = 0;
	Seen seen[seen_max];
	Config conf;
	PushToTalk *ptt;
	// what the encoder sends, the frame at the head of the queue or the ping of the own call sign
	Item item;
	bool current_queued = false;
	// what the transmission sends: the frames of the queue, then the ping of the own call sign, if any
	bool from_queue = false, distress = false, pong = false;
	int own_ping = -1;
	int64_t memory_max, memory_used = 0;
	int phase = idle, countdown = 0, noise_left = 0, audio_pos = 0, audio_len = 0;
	int64_t now = 0, last_busy = 0, last_id = -1, last_distress = -1, keyed_at = 0;
	int sent = 0;
	bool keyed = false;

	std::ostream &log;

	Repeater(const Config &conf, PushToTalk *ptt) : conf(conf), ptt(ptt), memory_max(int64_t(conf.memory_kib) << 10), log(conf.quiet ? nowhere : std::cerr)
	{
		// touched once, so the system gives it all now and not when it fills up
		ring = new uint8_t[memory_max];
		std::memset(ring, 0, memory_max);
		for (int i = 0; i < seen_max; ++i)
			seen[i] = { 0, -1 };
	}
	void put(int64_t pos, const void *src, int64_t len)
	{
		const uint8_t *buf = static_cast<const uint8_t *>(src);
		for (int64_t i = 0; i < len; ++i)
			ring[(pos + i) % memory_max] = buf[i];
	}
	void get(int64_t pos, void *dst, int64_t len)
	{
		uint8_t *buf = static_cast<uint8_t *>(dst);
		for (int64_t i = 0; i < len; ++i)
			buf[i] = ring[(pos + i) % memory_max];
	}
	static uint64_t fnv1a(uint64_t hash, uint8_t byte)
	{
		return (hash ^ byte) * 0x100000001b3;
	}
	static uint64_t hash_of(int64_t call_sign, int oper_mode, const uint8_t *data, int length)
	{
		uint64_t hash = 0xcbf29ce484222325;
		for (int i = 0; i < 8; ++i)
			hash = fnv1a(hash, call_sign >> (8 * i));
		hash = fnv1a(hash, oper_mode);
		for (int i = 0; i < length; ++i)
			hash = fnv1a(hash, data[i]);
		return hash;
	}
	static int64_t cost(int length, int symbols)
	{
		return sizeof(Header) + length + symbols;
	}
	int64_t samples(int ms)
	{
		return int64_t(ms) * rate / 1000;
	}
	bool within(int64_t since, int seconds)
	{
		return since >= 0 && now - since < seconds * int64_t(rate);
	}
	// where the frame is among those heard or repeated lately, or else the oldest entry
	int find(uint64_t hash)
	{
		int oldest = 0;
		for (int i = 0; i < seen_max; ++i) {
			if (seen[i].time >= 0 && seen[i].hash == hash)
				return i;
			if (seen[i].time < seen[oldest].time)
				oldest = i;
		}
		return oldest;
	}
	// heard or repeated within the hold time, and if so, now again
	bool duplicate(uint64_t hash)
	{
		int i = find(hash);
		if (seen[i].hash != hash || !within(seen[i].time, conf.hold_seconds))
			return false;
		seen[i].time = now;
		return true;
	}
	void remember(uint64_t hash)
	{
		seen[find(hash)] = { hash, now };
	}
	void describe(int oper_mode, int length)
	{
		if (oper_mode >> 5)
			log << "mode " << oper_mode << ", " << (2 << (oper_mode >> 5)) << " symbols, efficiency index " << (oper_mode & 31) << ", " << length << " bytes";
		else
			log << "ping " << (oper_mode & 31);
	}
	void received(int64_t call_sign, int oper_mode, const uint8_t *data, int length, const int8_t *seeds = nullptr, int symbols = 0)
	{
		log << "received from " << CallSign(call_sign) << ": ";
		describe(oper_mode, length);
		if (call_sign == conf.call_sign) {
			log << ", own call sign, not repeated" << std::endl;
			return;
		}
		// pings are for the stations that hear them and never repeated, only a request gets an answer
		if (!(oper_mode >> 5)) {
			if ((oper_mode & 31) == Common::ping_request) {
				log << ", answering with a pong" << std::endl;
				pong = true;
			} else if ((oper_mode & 31) == Common::ping_distress) {
				log << ", distress signal, not repeated" << std::endl;
			} else {
				log << ", not repeated" << std::endl;
			}
			return;
		}
		uint64_t hash = hash_of(call_sign, oper_mode, data, length);
		if (duplicate(hash)) {
			log << ", repeated or heard within the last " << conf.hold_seconds << " seconds, not repeated" << std::endl;
			return;
		}
		// without the airtime to repeat what it hears, it runs out of memory and asks for airtime.
		// A dropped frame isn't remembered, so it is repeated when sent again
		if (memory_used + cost(length, symbols) > memory_max) {
			log << ", out of memory, dropped" << std::endl;
			if (!within(last_distress, distress_seconds))
				distress = true;
			return;
		}
		remember(hash);
		Header head = { call_sign, hash, oper_mode, length, symbols };
		int64_t tail = ring_head + memory_used;
		put(tail, &head, sizeof(head));
		put(tail + sizeof(head), data, length);
		put(tail + sizeof(head) + length, seeds, symbols);
		memory_used += cost(length, symbols);
		++queued;
		log << ", queued, " << queued << " waiting in " << (memory_used + 1023) / 1024 << " of " << memory_max / 1024 << " KiB" << std::endl;
	}
	void events(int events)
	{
		// a ping is reported when received
		if (events & decoder_type::read_meta && !(events & decoder_type::ping)) {
			log << "frame from " << CallSign(decoder.call_sign) << ": ";
			if (events & decoder_type::known_mode)
				describe(decoder.meta_mode, decoder.data_bytes);
			else
				log << "unsupported mode " << decoder.meta_mode;
			log << std::endl;
		}
		if (events & decoder_type::unsupported_call)
			log << "unsupported call sign" << std::endl;
		if (events & decoder_type::preamble_error)
			log << "preamble decoding error" << std::endl;
		if (events & decoder_type::payload_error)
			log << "payload decoding error" << std::endl;
		if (events & decoder_type::ping)
			received(decoder.call_sign, decoder.oper_mode, nullptr, 0);
		if (events & decoder_type::decoded_frame)
			received(decoder.call_sign, decoder.oper_mode, decoder.data, decoder.data_bytes, decoder.seeds, decoder.symbol_count + 1);
	}
	void key(bool on)
	{
		keyed = on;
		ptt->set(on);
		log << (on ? "transmitter on" : "transmitter off") << std::endl;
	}
	// samples on the air of a frame in the mode, from its leading noise to its closing guard interval
	static int64_t airtime(int oper_mode)
	{
		int symbols = oper_mode >> 5 ? 2 << (oper_mode >> 5) : 0;
		return int64_t(4 + symbols) * (rate / 300) * 41 + rate / 300;
	}
	// the time-out timer: a transmission takes another frame of the queue only if it ends within the time,
	// the first one always, so the channel is free again for others and a frame never stays stuck
	bool in_time()
	{
		if (!sent)
			return true;
		Header head;
		get(ring_head, &head, sizeof(Header));
		if (now - keyed_at + airtime(head.oper_mode) <= conf.timeout_seconds * int64_t(rate))
			return true;
		log << "time-out after " << sent << (sent == 1 ? " frame, " : " frames, ") << queued << " waiting" << std::endl;
		return false;
	}
	// the next frame or ping of the transmission into the encoder, false if none is left
	bool next_item()
	{
		if (from_queue && queued && !in_time())
			from_queue = false;
		if (from_queue && queued) {
			get(ring_head, static_cast<Header *>(&item), sizeof(Header));
			get(ring_head + sizeof(Header), item.data, item.length);
			get(ring_head + sizeof(Header) + item.length, item.seeds, item.symbols);
			current_queued = true;
			++sent;
		} else if (own_ping >= 0) {
			static_cast<Header &>(item) = { conf.call_sign, 0, own_ping, 0, 0 };
			own_ping = -1;
			current_queued = false;
		} else {
			return false;
		}
		encoder.setup(item.oper_mode);
		encoder.begin(item.data, item.length, item.call_sign, item.symbols ? item.seeds : nullptr);
		log << "transmitting " << CallSign(item.call_sign) << ": ";
		describe(item.oper_mode, item.length);
		log << std::endl;
		return true;
	}
	void finish_item()
	{
		if (!current_queued)
			return;
		remember(item.hash);
		int64_t size = cost(item.length, item.symbols);
		ring_head = (ring_head + size) % memory_max;
		memory_used -= size;
		--queued;
	}
	// the next samples of the transmission into the audio of the encoder: the leading noise, then the frames
	// back to back, each sync right after the last symbol of the frame before, then the end of the last
	void refill()
	{
		audio_pos = 0;
		audio_len = 0;
		while (!audio_len) {
			switch (phase) {
			case noise:
				if (noise_left) {
					// the noise doesn't depend on the mode, next_item() sets that up
					if (noise_left-- == conf.noise_symbols)
						encoder.start(0);
					else
						encoder.noise();
					audio_len = encoder.audio_len;
					break;
				}
				phase = frame;
				if (!next_item()) {
					encoder.stop();
					audio_len = encoder.audio_len;
					phase = stop;
				}
				break;
			case frame:
				audio_len = encoder.next();
				if (!audio_len) {
					finish_item();
					if (!next_item()) {
						encoder.stop();
						audio_len = encoder.audio_len;
						phase = stop;
					}
				}
				break;
			case stop:
				phase = tail;
				countdown = samples(conf.tail_ms);
				return;
			default:
				return;
			}
		}
	}
	// a distress signal is a ping of the own call sign, without the frames of the queue. Any ping of the own call
	// sign also identifies the repeater
	void transmit(bool help)
	{
		from_queue = !help;
		own_ping = -1;
		if (help) {
			own_ping = Common::ping_distress;
			last_distress = now;
			last_id = now;
		} else if (pong || (conf.id_minutes && !within(last_id, conf.id_minutes * 60))) {
			// the pong, or the identification at the end of a transmission, at most every so many minutes
			own_ping = Common::ping_normal;
			pong = false;
			last_id = now;
		}
		if (help)
			log << "out of memory, sending distress signal" << std::endl;
		key(true);
		keyed_at = now;
		sent = 0;
		// the first frame of a transmission comes after a long leading noise, so VOX and squelch don't cut it off
		phase = noise;
		noise_left = conf.noise_symbols;
		audio_pos = audio_len = 0;
	}
	// takes one sample of the receiver and gives one sample for the transmitter
	value step(value input)
	{
		++now;
		// a half duplex radio doesn't receive while it transmits
		int ev = decoder.feed(keyed && !conf.full_duplex ? 0 : input);
		if (ev)
			events(ev);
		if (ev || decoder.busy())
			last_busy = now;
		if (!(now % rate)) {
			// the decoder sums the power in the band until it is asked
			value level, ratio, flatness;
			decoder.listen(level, ratio, flatness);
		}
		if (phase == idle && distress) {
			// right away, as waiting for a free channel is what filled the memory
			distress = false;
			transmit(true);
		} else if (phase == idle && (queued || pong) && now - last_busy >= samples(conf.wait_ms)) {
			transmit(false);
		}
		if (phase == tail) {
			if (countdown--)
				return 0;
			key(false);
			phase = idle;
			// don't take the end of the own transmission for a free channel
			last_busy = now;
			return 0;
		}
		if (phase == idle)
			return 0;
		if (audio_pos >= audio_len)
			refill();
		if (audio_pos >= audio_len)
			return 0;
		return encoder.audio[audio_pos++];
	}
	// from the first sample of the leading noise to the last one of the transmission, without the tail
	bool on_air()
	{
		return phase != idle && phase != tail;
	}
	bool done()
	{
		return phase == idle && !queued && !distress && !pong && !decoder.busy();
	}
};

// keys the transmitter by a 12 kHz sine on the right channel. Its period in samples is that of 300 Hz, as is the
// length of every symbol, so it starts and ends at a zero
template <typename value, int rate>
struct Tone
{
	static const int period = rate / 300;
	value sine[period];
	int pos = 0;
	Tone(int dB)
	{
		value amplitude = std::pow(value(10), dB / value(20));
		for (int i = 0; i < period; ++i)
			sine[i] = amplitude * std::sin(DSP::Const<value>::TwoPi() * (i * 40 % period) / period);
	}
	value step(bool on)
	{
		if (!on) {
			pos = 0;
			return 0;
		}
		value sample = sine[pos];
		if (++pos >= period)
			pos = 0;
		return sample;
	}
};

// tells systemd that samples still flow through, for a service with WatchdogSec, by a datagram to the socket
// systemd names, a path or an abstract name after an @, so a repeater whose audio hangs is started again
struct Watchdog
{
	int fd = -1;
	sockaddr_un addr;
	socklen_t len = 0;
	Watchdog()
	{
		const char *name = std::getenv("NOTIFY_SOCKET");
		if (!name || (name[0] != '/' && name[0] != '@'))
			return;
		size_t num = std::strlen(name);
		if (num >= sizeof(addr.sun_path))
			return;
		std::memset(&addr, 0, sizeof(addr));
		addr.sun_family = AF_UNIX;
		std::memcpy(addr.sun_path, name, num);
		if (name[0] == '@')
			addr.sun_path[0] = 0;
		len = offsetof(sockaddr_un, sun_path) + num;
		fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
	}
	void alive()
	{
		static const char msg[] = "WATCHDOG=1";
		if (fd >= 0)
			sendto(fd, msg, sizeof(msg) - 1, MSG_NOSIGNAL, reinterpret_cast<sockaddr *>(&addr), len);
	}
};

// gives up when asked to quit, as a player that hangs would keep it waiting forever with the transmitter keyed
static bool write_all(const uint8_t *ptr, size_t left)
{
	while (left && !quit) {
		ssize_t done = write(1, ptr, left);
		if (done < 0 && errno == EINTR)
			continue;
		if (done <= 0)
			return false;
		ptr += done;
		left -= done;
	}
	return true;
}

template <typename value>
static uint8_t *put_sample(uint8_t *out, value sample)
{
	int v = std::nearbyint(std::min(std::max(value(32767) * sample, value(-32768)), value(32767)));
	*out++ = v & 255;
	*out++ = (v >> 8) & 255;
	return out;
}

template <typename value, typename cmplx, int rate>
int repeat(const Config &conf, PushToTalk *ptt)
{
	// never deleted, as its thread may still wait for input when this returns
	auto *reader = new Reader;
	std::thread thread(&Reader::run, reader);
	thread.detach();
	auto *repeater = new Repeater<value, cmplx, rate>(conf, ptt);
	const int chunk = 4096;
	static int16_t input[chunk];
	// two channels with the tone
	static uint8_t output[4 * chunk];
	Tone<value, rate> tone(conf.tone_dB);
	int64_t backlog = 0, flowed = 0;
	Watchdog watchdog;
	bool end = false;
	int status = 0;
	while (!quit) {
		int num = chunk;
		if (!end) {
			num = reader->take(input, chunk, backlog);
			if (num < 0) {
				end = true;
				num = chunk;
				backlog = 0;
			}
		}
		if (end) {
			for (int i = 0; i < num; ++i)
				input[i] = 0;
			if (repeater->done())
				break;
		}
		uint8_t *out = output;
		for (int i = 0; i < num; ++i) {
			value sample = repeater->step(input[i] / value(32768));
			// the output is paced by the input. When the decoder fell behind the input, while not transmitting,
			// give up some silence, so the delay doesn't stay
			if (repeater->phase == repeater->idle && !repeater->keyed && backlog > rate / 4)
				continue;
			out = put_sample(out, sample);
			if (conf.tone)
				out = put_sample(out, tone.step(repeater->on_air()));
		}
		if (out != output && !write_all(output, out - output)) {
			std::cerr << "Couldn't write output: " << strerror(errno) << std::endl;
			status = 1;
			break;
		}
		// a second of input decoded and its output written
		if (!end && (flowed += num) >= rate) {
			flowed -= rate;
			watchdog.alive();
		}
	}
	if (repeater->keyed)
		repeater->key(false);
	return status;
}

static bool number(const char *str, int min, int max, int &result)
{
	char *end;
	long v = std::strtol(str, &end, 10);
	if (*str == 0 || *end != 0 || v < min || v > max)
		return false;
	result = v;
	return true;
}

static void usage(const char *name)
{
	std::cerr << "usage: " << name << " [OPTIONS] RATE CALLSIGN < RECEIVER > TRANSMITTER" << std::endl;
	std::cerr << "raw signed 16 bit little endian mono samples at RATE of 44100 or 48000 Hz in and out, stereo out with -P" << std::endl;
	std::cerr << "  -i MINUTES  identify with a ping 0 of CALLSIGN at the end of a transmission, at most every MINUTES (10, 0 never)" << std::endl;
	std::cerr << "  -w MS       wait until the channel was free for MS milliseconds before transmitting (500)" << std::endl;
	std::cerr << "  -t MS       keep the transmitter keyed MS milliseconds after the audio, longer than the output buffer (300)" << std::endl;
	std::cerr << "  -n SYMBOLS  start each transmission with SYMBOLS of leading noise of 41/300 seconds each, for VOX and squelch (8)" << std::endl;
	std::cerr << "  -m KIB      keep at most KIB kibibytes of frames waiting for airtime (1024)" << std::endl;
	std::cerr << "  -T SECONDS  start no frame that would end a transmission more than SECONDS after keying, the first aside (60)" << std::endl;
	std::cerr << "  -s SECONDS  don't repeat a frame heard or repeated within the last SECONDS (60)" << std::endl;
	std::cerr << "  -f          full duplex: keep receiving while transmitting" << std::endl;
	std::cerr << "  -q          quiet: log nothing but errors" << std::endl;
	std::cerr << "  -R DEVICE   key with the RTS line of serial DEVICE" << std::endl;
	std::cerr << "  -D DEVICE   key with the DTR line of serial DEVICE" << std::endl;
	std::cerr << "  -P DB       key with a 12 kHz tone on the right channel, at DB from -60 to 0 of a full scale sine, -6 is about as loud as a frame" << std::endl;
}

int main(int argc, char **argv)
{
	Config conf;
	PushToTalk ptt;
	int opt;
	while ((opt = getopt(argc, argv, "i:w:t:n:m:T:s:fqR:D:P:")) != -1) {
		bool good = true;
		switch (opt) {
		case 'i':
			good = number(optarg, 0, 1440, conf.id_minutes);
			break;
		case 'w':
			good = number(optarg, 0, 60000, conf.wait_ms);
			break;
		case 't':
			good = number(optarg, 0, 10000, conf.tail_ms);
			break;
		case 'n':
			good = number(optarg, 1, 30, conf.noise_symbols);
			break;
		case 'm':
			good = number(optarg, 1, 4194304, conf.memory_kib);
			break;
		case 'T':
			good = number(optarg, 1, 3600, conf.timeout_seconds);
			break;
		case 's':
			good = number(optarg, 0, 86400, conf.hold_seconds);
			break;
		case 'f':
			conf.full_duplex = true;
			break;
		case 'q':
			conf.quiet = true;
			break;
		case 'R':
		case 'D':
			if (ptt.fd >= 0) {
				std::cerr << "Only one serial port for PTT." << std::endl;
				return 1;
			}
			if (!ptt.serial(optarg, opt == 'R' ? TIOCM_RTS : TIOCM_DTR))
				return 1;
			break;
		case 'P':
			good = number(optarg, -60, 0, conf.tone_dB);
			conf.tone = true;
			break;
		default:
			good = false;
		}
		if (!good) {
			usage(argv[0]);
			return 1;
		}
	}
	if (argc - optind != 2) {
		usage(argv[0]);
		return 1;
	}
	int rate = std::atoi(argv[optind]);
	conf.call_sign = base40_encoder(argv[optind + 1]);
	if (conf.call_sign <= 0 || conf.call_sign >= 262144000000000L) {
		std::cerr << "Unsupported call sign." << std::endl;
		return 1;
	}

	struct sigaction sa;
	std::memset(&sa, 0, sizeof(sa));
	sa.sa_handler = handler;
	sigaction(SIGINT, &sa, nullptr);
	sigaction(SIGTERM, &sa, nullptr);
	signal(SIGPIPE, SIG_IGN);
#ifdef F_SETPIPE_SZ
	// a small pipe to the player, so the delay to the transmitter stays short
	fcntl(1, F_SETPIPE_SZ, 4096);
#endif
	ptt.set(false);

	std::cerr << std::fixed << std::setprecision(1);
	typedef float value;
	typedef DSP::Complex<value> cmplx;
	switch (rate) {
	case 44100:
		return repeat<value, cmplx, 44100>(conf, &ptt);
	case 48000:
		return repeat<value, cmplx, 48000>(conf, &ptt);
	}
	std::cerr << "Unsupported sample rate." << std::endl;
	return 1;
}
