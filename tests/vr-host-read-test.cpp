// The headset program's view as the game reads it (native/vr/host_read.hpp), offline, on one shared block seen through two views
// (the headset program's and the game's): a read caught mid-write gives the last whole view; a writer that stops mid-write
// gives no view once that view is over the limit (the frame goes flat, as before); a writer that comes back is read again;
// and with a writer racing the reader, every view read is whole and none is missing while the last one is young.
#include "host_read.hpp"
#include <atomic>
#include <cstdio>
#include <thread>

static int failed = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAILED line %d: %s\n", __LINE__, #c); ++failed; } } while (0)

using namespace xi12;
using native::HostRead;

// A view whose fields all say `n`, from its first to its last: a torn one mixes two.
static vr::HostState view(uint32_t n, int64_t qpc)
{
	vr::HostState h{};
	h.pid = 1;
	h.generation = h.space_generation = h.width = h.height = h.format = h.fake = h.presented = h.warped = n;
	h.enabled = 1;
	h.qpc = qpc;
	for (auto &eye : h.eyes)
		eye.pose.px = eye.fov.down = static_cast<float>(n);
	return h;
}
static bool whole(const vr::HostState &h, uint32_t n)
{
	return h.pid == 1 && h.generation == n && h.space_generation == n && h.width == n && h.fake == n && h.presented == n &&
		h.warped == n && h.eyes[0].pose.px == float(n) && h.eyes[1].fov.down == float(n);
}
static bool whole(const vr::HostState &h) { return whole(h, h.generation); }

int main()
{
	HANDLE mapping = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, sizeof(vr::Header), nullptr);
	auto *writer = static_cast<vr::Header *>(MapViewOfFile(mapping, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(vr::Header)));
	auto *game = static_cast<vr::Header *>(MapViewOfFile(mapping, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(vr::Header)));
	if (!writer || !game || writer == game)
	{
		std::printf("FAILED: no shared block\n");
		return 1;
	}
	LARGE_INTEGER frequency;
	QueryPerformanceFrequency(&frequency);
	auto ms = [&](double t) { return static_cast<int64_t>(t * frequency.QuadPart / 1000); };
	const int64_t limit = ms(100);
	HostRead reader;
	vr::HostState host{};

	// A view written whole is read.
	vr::publish(writer->host_sequence, writer->host, view(1, ms(1000)));
	CHECK(reader.read(*game, ms(1011), limit, host) == HostRead::Fresh && whole(host, 1));

	// The writer starts the next view and stops between its two counter steps, half of it written.
	InterlockedIncrement(&writer->host_sequence);
	const auto next = view(2, ms(1022));
	memcpy(&writer->host, &next, sizeof next / 2);
	CHECK(reader.read(*game, ms(1022), limit, host) == HostRead::Kept && whole(host, 1));
	CHECK(reader.run == 1);
	CHECK(reader.read(*game, ms(1100), limit, host) == HostRead::Kept && whole(host, 1));   // 100 ms after it was written
	CHECK(reader.run == 2);
	// It stays stopped: once the kept view is past the limit, no view (the frame goes flat); it is never shown older.
	CHECK(reader.read(*game, ms(1101), limit, host) == HostRead::None);
	CHECK(reader.read(*game, ms(5000), limit, host) == HostRead::None);

	// It comes back and finishes the write: the new view is read.
	memcpy(&writer->host, &next, sizeof next);
	InterlockedIncrement(&writer->host_sequence);
	CHECK(reader.read(*game, ms(5011), limit, host) == HostRead::Fresh && whole(host, 2));
	// ... and a later one.
	vr::publish(writer->host_sequence, writer->host, view(3, ms(5020)));
	CHECK(reader.read(*game, ms(5030), limit, host) == HostRead::Fresh && whole(host, 3));

	// A writer racing the reader, writing view after view without a pause (a harder race than the headset program's, which
	// writes once a refresh): every view read is whole, and none is missing while the last whole one is under the limit.
	std::atomic<bool> stop{false};
	std::thread race([&] {
		for (uint32_t n = 10; !stop.load(std::memory_order_relaxed); ++n)
			vr::publish(writer->host_sequence, writer->host, view(n, vr::qpc_now()));
	});
	HostRead racer;
	int fresh = 0, kept = 0, none = 0, torn = 0, missing = 0;
	for (int i = 0; i < 1000000; ++i)
	{
		const int64_t now = vr::qpc_now();
		const auto got = racer.read(*game, now, limit, host);
		(got == HostRead::Fresh ? fresh : got == HostRead::Kept ? kept : none)++;
		if (got != HostRead::None && !whole(host))
			++torn;
		if (got == HostRead::None && racer.last.pid && now - racer.last.qpc <= limit)
			++missing;
	}
	stop = true;
	race.join();
	CHECK(torn == 0);
	CHECK(missing == 0);
	CHECK(fresh > 0);
	UnmapViewOfFile(game);
	UnmapViewOfFile(writer);
	CloseHandle(mapping);
	std::printf("VR host read: %s; race: 1000000 reads against a writer without pause, %d read whole, %d kept, %d none, %d torn\n",
		failed ? "FAILED" : "passed", fresh, kept, none, torn);
	return failed;
}
