// Issue #11: RX reorder budget. The host-side reorder buffer clones RX
// batches behind a strict budget — 64 sessions x BA window slots under a
// global held cap of 128 batches, drained by the 100 ms gap poll. This test
// drives the actual RXReorder rules directly and asserts the budget can
// never be exceeded, held accounting never leaks, and every drain path
// (in-order, timeout, DELBA, BA generation change, key change) returns the
// held count to zero without releasing frames it must not release.
#pragma GCC diagnostic ignored "-Wreturn-type"
#define main fix085_reference_main
#include "test_fix085.cpp"
#undef main

namespace {
constexpr UInt16 kPeer = 7;

struct Harness {
	ConnectionState s{};
	Ath10k::RXReorder q{};
	std::vector<UInt16> delivered;

	void setup(UInt32 sessions, UInt16 window = 64, UInt16 start = 0) {
		base(s);
		s.firmwareReorder = false;
		for (UInt32 i = 0; i < sessions; ++i) {
			s.ba[i].peer = kPeer;s.ba[i].tid = static_cast<UInt8>(i);
			s.ba[i].window = window;s.ba[i].startValid = true;s.ba[i].startSeq = start;
		}
	}
	RXBatch rx(UInt16 seq, UInt8 tid) {
		UInt8 d[2048]{};
		htcWriteLE32(d + 4, 0x80000000);htcWriteLE32(d + 24, 18);htcWriteLE32(d + 32, 2 << 8);htcWriteLE32(d + 56, 0xc000);
		memcpy(d + 300, s.local, 6);memcpy(d + 306, s.bssid, 6);d[312] = 8;d[314] = 0x45;
		UInt8 *h = d + 236;htcWriteLE16(h, 0x0288);
		memcpy(h + 4, s.local, 6);memcpy(h + 10, s.bssid, 6);htcWriteLE16(h + 22, static_cast<UInt16>(seq << 4));
		d[260] = tid; // QoS control TID selects the BA session.
		RXBatch b;assert(appendRXBatch(s, b, d, sizeof(d), 1, kPeer));
		return b;
	}
	auto clone() { return [](const RXBatch &b) { return new RXBatch(b); }; }
	auto release() { return [this](RXBatch &b) { delivered.push_back(b.sequence); }; }
	auto destroy() { return [](RXBatch *p) { delete p; }; }
	UInt32 heldSum() const {
		UInt32 sum = 0;
		for (const auto &session : q.sessions) sum += session.pending;
		return sum;
	}
	void fill(UInt8 tid, UInt16 count, UInt64 now) {
		for (UInt16 n = 1; n <= count; ++n) {
			RXBatch b = rx(n, tid);
			q.receive(s, b, now, clone(), release(), destroy());
		}
	}
};

// The global held cap is 128 batches. Three window-64 sessions reach it and
// the next hold is dropped as overflow without disturbing the held state.
void budgetCap() {
	Harness h;h.setup(3);
	h.fill(0, 63, 1);h.fill(1, 63, 1);
	assert(h.q.held == 126);
	RXBatch b0=h.rx(1, 2);
	h.q.receive(h.s, b0, 1, h.clone(), h.release(), h.destroy());
	RXBatch b1=h.rx(2, 2);
	h.q.receive(h.s, b1, 1, h.clone(), h.release(), h.destroy());
	assert(h.q.held == 128 && h.heldSum() == 128);
	RXBatch b2=h.rx(3, 2);
	h.q.receive(h.s, b2, 1, h.clone(), h.release(), h.destroy());
	assert(h.q.held == 128 && h.q.overflow == 1 && h.heldSum() == 128);
	assert(h.s.rxReasons[ConnectionState::Allocation] == 1 && h.delivered.empty());
	// An in-order arrival at the window head releases immediately and then
	// drains its session contiguously; the budget stays untouched.
	const UInt32 overflowBefore = h.q.overflow;
	RXBatch b3=h.rx(0, 2);
	h.q.receive(h.s, b3, 2, h.clone(), h.release(), h.destroy());
	assert((h.delivered == std::vector<UInt16>{0, 1, 2}) && h.q.held == 126);
	assert(h.q.overflow == overflowBefore && h.q.queued == 128);
	h.q.reset(h.destroy());
	assert(h.q.held == 0 && h.q.queued == 128 && h.q.overflow == 1);
}

// A mixed stream of forward holds, duplicates, late arrivals and in-order
// drains keeps held == sum(pending) at every step; no path leaks a batch.
void budgetInvariants() {
	Harness h;h.setup(4);
	UInt64 now = 1;
	const UInt16 streams[][8] = {
		{1, 3, 2, 5, 4, 4095 - 1, 7, 6},
		{2, 1, 4, 3, 4095 - 1, 9, 8, 10},
		{1, 1, 2, 4, 3, 6, 5, 7},
		{5, 4, 6, 4095 - 1, 8, 7, 9, 10},
	};
	for (unsigned step = 0; step < 8; ++step) {
		for (UInt32 tid = 0; tid < 4; ++tid) {
			const UInt16 seq = streams[tid][step];
			const UInt32 overflowBefore = h.q.overflow, lateBefore = h.q.late, dupBefore = h.q.duplicates;
			RXBatch b4=h.rx(seq, static_cast<UInt8>(tid));
			h.q.receive(h.s, b4, now, h.clone(), h.release(), h.destroy());
			assert(h.q.overflow >= overflowBefore && h.q.late >= lateBefore && h.q.duplicates >= dupBefore);
			assert(h.q.held <= 128 && h.q.held == h.heldSum());
			++now;
		}
	}
	assert(h.q.queued == h.q.held + h.q.released);
	assert(h.q.held <= 128);
	h.q.reset(h.destroy());
	assert(h.q.held == 0 && h.heldSum() == 0);
}

// The 100 ms gap poll releases everything in sequence order exactly once and
// never before the gap elapses.
void timeoutDrain() {
	Harness h;h.setup(1);
	h.fill(0, 63, 1);
	assert(h.q.held == 63 && h.q.sessions[0].gapSince == 1);
	h.q.poll(h.s, 50, h.release(), h.destroy());
	assert(h.q.held == 63 && h.q.timeouts == 0);
	h.q.poll(h.s, 200, h.release(), h.destroy());
	assert(h.q.held == 0 && h.q.timeouts == 1 && h.q.holes == 1);
	assert(h.delivered.size() == 63);
	for (UInt16 n = 1; n <= 63; ++n)assert(h.delivered[n - 1] == n);
	// A second poll with nothing pending neither times out nor double counts.
	h.q.poll(h.s, 400, h.release(), h.destroy());
	assert(h.q.timeouts == 1 && h.delivered.size() == 63);
}

// DELBA (window cleared): buffered frames drain in order and the session is
// forgotten instead of timing out.
void delbaDrain() {
	Harness h;h.setup(1);
	h.fill(0, 10, 1);
	h.s.ba[0].window = 0; // DELBA clears the BA window.
	h.q.poll(h.s, 50, h.release(), h.destroy());
	assert(h.q.held == 0 && !h.q.sessions[0].initialized && h.delivered.size() == 10);
	for (UInt16 n = 1; n <= 10; ++n)assert(h.delivered[n - 1] == n);
}

// A reused BA slot (new generation) discards the old session's frames without
// releasing them and reinitializes from the new start sequence.
void generationChangeDiscards() {
	Harness h;h.setup(1);
	h.fill(0, 20, 1);
	const auto before = h.delivered;
	++h.s.ba[0].generation;
	RXBatch b5=h.rx(5, 0);
	h.q.receive(h.s, b5, 500, h.clone(), h.release(), h.destroy());
	assert(h.q.held == 1 && h.q.sessions[0].pending == 1);
	assert(h.q.sessions[0].generation == h.s.ba[0].generation);
	assert(h.delivered == before); // Old epoch frames destroyed, never released.
	// In-order continuation from the new epoch's head: 0 releases at once,
	// 5 and 6 stay buffered until the head walks over their holes.
	RXBatch b6=h.rx(0, 0);
	h.q.receive(h.s, b6, 501, h.clone(), h.release(), h.destroy());
	assert(h.delivered.size() == before.size() + 1 && h.delivered.back() == 0 && h.q.held == 1);
	RXBatch b7=h.rx(6, 0);
	h.q.receive(h.s, b7, 502, h.clone(), h.release(), h.destroy());
	RXBatch b8=h.rx(1, 0);
	h.q.receive(h.s, b8, 503, h.clone(), h.release(), h.destroy());
	RXBatch b9=h.rx(2, 0);
	h.q.receive(h.s, b9, 504, h.clone(), h.release(), h.destroy());
	RXBatch b10=h.rx(3, 0);
	h.q.receive(h.s, b10, 505, h.clone(), h.release(), h.destroy());
	RXBatch b11=h.rx(4, 0);
	h.q.receive(h.s, b11, 506, h.clone(), h.release(), h.destroy());
	assert(h.q.held == 0 && h.delivered.size() == before.size() + 7);
	assert(h.delivered.back() == 6);
	h.q.reset(h.destroy());
}

// A rekey discards buffered plaintext without releasing it and advances the
// window head past the discarded sequences (no post-rekey replay of the old
// epoch), keeping the BA session and stopping the gap timer.
void keyChangeDiscards() {
	Harness h;h.setup(1);
	h.fill(0, 30, 1);
	const auto before = h.delivered;
	h.q.discardForKeyChange(h.destroy());
	assert(h.q.held == 0 && h.q.sessions[0].initialized && h.q.sessions[0].pending == 0);
	// step() advances head unconditionally: one step over the (empty) head
	// slot plus one per discarded sequence walks head from 0 to 31.
	assert(h.q.sessions[0].head == 31 && h.q.sessions[0].gapSince == 0);
	assert(h.delivered == before);
	// The new epoch continues at the advanced head: sequence 31 delivers at
	// once, while an old-epoch replay is dropped as late.
	RXBatch b12 = h.rx(31, 0);
	h.q.receive(h.s, b12, 2, h.clone(), h.release(), h.destroy());
	assert(h.delivered.size() == before.size() + 1 && h.delivered.back() == 31);
	assert(h.q.held == 0 && h.q.sessions[0].head == 32);
	RXBatch b13 = h.rx(5, 0);
	h.q.receive(h.s, b13, 3, h.clone(), h.release(), h.destroy());
	assert(h.q.late == 1 && h.q.held == 0 && h.delivered.size() == before.size() + 1);
	h.q.reset(h.destroy());
}

// Late arrivals (outside the 2048 half-window) and slot duplicates never
// consume the budget or disturb held state.
void lateAndDuplicatesDoNotConsumeBudget() {
	Harness h;h.setup(1);
	h.fill(0, 10, 1);
	assert(h.q.held == 10);
	RXBatch b13=h.rx(3000, 0);
	h.q.receive(h.s, b13, 1, h.clone(), h.release(), h.destroy());
	assert(h.q.late == 1 && h.q.held == 10);
	RXBatch b14=h.rx(5, 0);
	h.q.receive(h.s, b14, 1, h.clone(), h.release(), h.destroy());
	assert(h.q.duplicates == 1 && h.q.held == 10 && h.delivered.empty());
	// The window slides past the hole when a far-forward frame arrives: the
	// while loop steps head from 0 to 7, releasing seq 1..6 in order (slot 0
	// is the pre-existing hole, counted once), then seq 70 lands in the
	// just-freed slot 6. Held = seq 7..10 plus the new frame.
	RXBatch b15=h.rx(70, 0);
	h.q.receive(h.s, b15, 2, h.clone(), h.release(), h.destroy());
	assert(h.q.held == 5 && h.q.sessions[0].head == 7);
	assert(h.delivered.size() == 6);
	for (UInt16 n = 1; n <= 6; ++n)assert(h.delivered[n - 1] == n);
	h.q.reset(h.destroy());
}

// Every held batch belongs to exactly one session slot bounded by the BA
// window; the 64-slot ring can never wrap into an overwrite of a held slot.
void perSessionBounds() {
	Harness h;h.setup(8);
	h.fill(0, 63, 1);h.fill(1, 63, 1);h.fill(2, 2, 1);
	assert(h.q.held == 128 && h.q.overflow == 0);
	for (const auto &session : h.q.sessions)
		if (session.initialized)assert(session.pending <= 63);
	// A fourth session cannot hold anything: the global budget is full. The
	// session itself is still initialized before the budget check rejects it.
	RXBatch b16=h.rx(1, 3);
	h.q.receive(h.s, b16, 1, h.clone(), h.release(), h.destroy());
	assert(h.q.overflow == 1 && h.q.held == 128 && h.q.sessions[3].initialized);
	assert(h.q.sessions[3].pending == 0);
	h.q.reset(h.destroy());
}
} // namespace

int main() {
	budgetCap();
	budgetInvariants();
	timeoutDrain();
	delbaDrain();
	generationChangeDiscards();
	keyChangeDiscards();
	lateAndDuplicatesDoNotConsumeBudget();
	perSessionBounds();
	printf("Issue #11 RX reorder budget tests passed (cap 128, overflow, timeout/DELBA/generation/key-change drains, invariants).\n");
	return 0;
}
