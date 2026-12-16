/**
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 */

#ifndef RTC_IMPL_SCTP_PACKET_STATS_H
#define RTC_IMPL_SCTP_PACKET_STATS_H

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <map>
#include <mutex>
#include <optional>

namespace rtc::impl {

class SctpPacketStats {
public:
	struct Counts {
		uint64_t packetsSent = 0;
		uint64_t packetsReceived = 0;
		uint64_t packetsRetransmitted = 0;
		uint64_t bytesRetransmitted = 0;
	};

	void sent(const std::byte *data, size_t length) noexcept {
		if (length < 12 || !mAvailable)
			return;
		try {
			std::lock_guard lock(mMutex);
			++mCounts.packetsSent;
			bool retransmission = false;
			// A 12-byte common header precedes the chunks. Chunk length excludes padding.
			for (size_t offset = 12; length - offset >= 4;) {
				const auto *chunk = data + offset;
				const auto kind = std::to_integer<unsigned>(chunk[0]);
				const auto size = (std::to_integer<size_t>(chunk[2]) << 8) | std::to_integer<size_t>(chunk[3]);
				const auto padded = (size + 3) & ~size_t(3);
				if (size < 4 || padded > length - offset)
					break;
				offset += padded;

				// DATA and I-DATA carry a transmission sequence number before their payload.
				if ((kind == 0 && size >= 16) || (kind == 64 && size >= 20)) {
					uint32_t tsn = 0;
					for (int i = 4; i < 8; ++i)
						tsn = (tsn << 8) | std::to_integer<uint32_t>(chunk[i]);
					if (alreadySent(tsn)) {
						retransmission = true;
						mCounts.bytesRetransmitted += size - (kind == 0 ? 16 : 20);
					}
				}
			}
			if (retransmission)
				++mCounts.packetsRetransmitted;
		} catch (...) {
			// Observing a packet already accepted by the lower transport cannot fail its send.
			mAvailable = false;
		}
	}

	void received(const std::byte *, size_t length) noexcept {
		if (length >= 12)
			++mPacketsReceived;
	}

	std::optional<Counts> counts() const {
		std::lock_guard lock(mMutex);
		if (!mAvailable)
			return std::nullopt;
		Counts result = mCounts;
		result.packetsReceived = mPacketsReceived;
		return result;
	}

private:
	bool alreadySent(uint32_t tsn) {
		// Unwrap around the most recent TSN. RFC 9260 uses a half-range comparison for TSNs.
		constexpr uint64_t cycle = uint64_t(1) << 32;
		const uint32_t forward = tsn - static_cast<uint32_t>(mHighestTsn.value_or(tsn));
		const uint64_t base = mHighestTsn.value_or(cycle + tsn);
		const uint64_t position = forward < cycle / 2 ? base + forward : base - (cycle - forward);
		if (!mHighestTsn || position > *mHighestTsn)
			mHighestTsn = position;

		// Coalesce consecutive output TSNs. An unseen gap can still be filled even if a
		// received packet claimed to acknowledge it. No receive payload updates this history.
		while (!mSentRanges.empty() && mSentRanges.begin()->second <= *mHighestTsn - cycle / 2)
			mSentRanges.erase(mSentRanges.begin());
		auto next = mSentRanges.upper_bound(position);
		if (next != mSentRanges.begin()) {
			auto previous = std::prev(next);
			if (previous->second >= position)
				return true;
			if (previous->second + 1 == position) {
				previous->second = position;
				if (next != mSentRanges.end() && next->first == position + 1) {
					previous->second = next->second;
					mSentRanges.erase(next);
				}
				return false;
			}
		}
		if (next != mSentRanges.end() && next->first == position + 1) {
			auto range = mSentRanges.extract(next);
			range.key() = position;
			mSentRanges.insert(std::move(range));
		} else {
			mSentRanges.emplace_hint(next, position, position);
		}
		return false;
	}

	mutable std::mutex mMutex;
	std::atomic<bool> mAvailable = true;
	std::atomic<uint64_t> mPacketsReceived = 0;
	Counts mCounts;
	std::optional<uint64_t> mHighestTsn;
	std::map<uint64_t, uint64_t> mSentRanges;
};

} // namespace rtc::impl

#endif
