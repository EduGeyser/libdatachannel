#include "impl/sctppacketstats.hpp"

#include <array>
#include <cassert>

namespace {

std::array<std::byte, 32> chunk(uint8_t kind, uint32_t tsn, uint8_t size) {
	std::array<std::byte, 32> packet{};
	packet[12] = std::byte(kind);
	packet[15] = std::byte(size);
	for (int i = 0; i < 4; ++i)
		packet[16 + i] = std::byte((tsn >> (24 - 8 * i)) & 0xff);
	return packet;
}

void send(rtc::impl::SctpPacketStats &stats, uint32_t tsn) {
	const auto packet = chunk(0, tsn, 20);
	stats.sent(packet.data(), packet.size());
}

void acknowledge(rtc::impl::SctpPacketStats &stats, uint32_t tsn) {
	const auto packet = chunk(3, tsn, 16);
	stats.received(packet.data(), 28);
}

} // namespace

int main() {
	rtc::impl::SctpPacketStats stats;
	send(stats, UINT32_MAX - 1);
	send(stats, UINT32_MAX);
	send(stats, 0);
	send(stats, 1);
	acknowledge(stats, UINT32_MAX);
	acknowledge(stats, UINT32_MAX - 1); // stale
	acknowledge(stats, 15); // acknowledges a TSN the sender never issued
	send(stats, 2);
	send(stats, UINT32_MAX); // cumulatively acknowledged before the wrap
	send(stats, 0); // still in flight after the wrap

	const auto burst = stats.counts().value();
	assert(burst.packetsSent == 7);
	assert(burst.packetsReceived == 3);
	assert(burst.packetsRetransmitted == 2);
	assert(burst.bytesRetransmitted == 8);

	acknowledge(stats, 2);
	acknowledge(stats, 2); // duplicate
	send(stats, 3);
	send(stats, 2);
	const auto afterAck = stats.counts().value();
	assert(afterAck.packetsSent == 9);
	assert(afterAck.packetsReceived == 5);
	assert(afterAck.packetsRetransmitted == 3);
	assert(afterAck.bytesRetransmitted == 12);

	rtc::impl::SctpPacketStats gaps;
	send(gaps, UINT32_MAX - 1);
	send(gaps, 0);
	acknowledge(gaps, 0);
	send(gaps, UINT32_MAX); // first successful output of this TSN, despite the observed SACK
	send(gaps, UINT32_MAX);
	assert(gaps.counts().value().packetsRetransmitted == 1);
}
