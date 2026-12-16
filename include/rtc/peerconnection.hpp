/**
 * Copyright (c) 2019 Paul-Louis Ageneau
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 */

#ifndef RTC_PEER_CONNECTION_H
#define RTC_PEER_CONNECTION_H

#include "candidate.hpp"
#include "common.hpp"
#include "configuration.hpp"
#include "datachannel.hpp"
#include "description.hpp"
#include "reliability.hpp"
#include "track.hpp"

#include <chrono>
#include <functional>
#include <future>

namespace rtc {

namespace impl {

struct PeerConnection;
struct IceUdpMuxListener;

}

struct RTC_CPP_EXPORT DataChannelInit {
	Reliability reliability = {};
	bool negotiated = false;
	optional<uint16_t> id = nullopt;
	string protocol = "";
};

struct RTC_CPP_EXPORT LocalDescriptionInit {
    optional<string> iceUfrag;
    optional<string> icePwd;
};

// What the SCTP association reports about itself
struct SctpStats {
	std::chrono::milliseconds rtt{0}; // Smoothed round trip time, 0 until sampled or under 1 ms
	std::chrono::milliseconds rto{0}; // Retransmission timeout
	uint32_t congestionWindow = 0;    // Bytes
	uint32_t peerReceiveWindow = 0;   // Bytes
	uint32_t unackedChunks = 0;       // DATA chunks sent and not acknowledged yet
	uint32_t pendingChunks = 0;       // Received chunks waiting for reassembly or ordering
	uint32_t dataTimeouts = 0;        // Retransmission timer expiries since the association started
	uint32_t sendQueueBytes = 0;      // Accepted for sending and not acknowledged yet, sent or not
	uint32_t sendBufferSize = 0;      // Bytes the send queue may hold before sending would block
	uint32_t receiveQueueBytes = 0;   // Received bytes waiting for reassembly or ordering
	uint32_t fastRetransmits = 0;     // Packets sent by fast retransmit, after gap reports
	uint32_t retransmittedChunks = 0; // DATA chunks sent again, by fast retransmit or timeout
	uint32_t gapSacks = 0;            // SACKs received that reported gaps
	uint32_t duplicateTsnsReceived = 0; // DATA chunks received that had arrived already
	uint64_t packetsSent = 0;
	uint64_t messagesSent = 0;
	uint64_t packetsRetransmitted = 0;
	uint64_t bytesRetransmitted = 0;  // DATA and I-DATA payload bytes
	uint64_t packetsReceived = 0;
	uint64_t messagesReceived = 0;
};

class RTC_CPP_EXPORT PeerConnection final : CheshireCat<impl::PeerConnection> {
	friend struct impl::IceUdpMuxListener;
public:
	enum class State : int {
		New = RTC_NEW,
		Connecting = RTC_CONNECTING,
		Connected = RTC_CONNECTED,
		Disconnected = RTC_DISCONNECTED,
		Failed = RTC_FAILED,
		Closed = RTC_CLOSED
	};

	enum class IceState : int {
		New = RTC_ICE_NEW,
		Checking = RTC_ICE_CHECKING,
		Connected = RTC_ICE_CONNECTED,
		Completed = RTC_ICE_COMPLETED,
		Failed = RTC_ICE_FAILED,
		Disconnected = RTC_ICE_DISCONNECTED,
		Closed = RTC_ICE_CLOSED
	};

	enum class GatheringState : int {
		New = RTC_GATHERING_NEW,
		InProgress = RTC_GATHERING_INPROGRESS,
		Complete = RTC_GATHERING_COMPLETE
	};

	enum class SignalingState : int {
		Stable = RTC_SIGNALING_STABLE,
		HaveLocalOffer = RTC_SIGNALING_HAVE_LOCAL_OFFER,
		HaveRemoteOffer = RTC_SIGNALING_HAVE_REMOTE_OFFER,
		HaveLocalPranswer = RTC_SIGNALING_HAVE_LOCAL_PRANSWER,
		HaveRemotePranswer = RTC_SIGNALING_HAVE_REMOTE_PRANSWER,
	};

	// Why the connection closed, as far as this side can tell; see rtcCloseReason
	enum class CloseReason : int {
		None = RTC_CLOSE_REASON_NONE,
		Local = RTC_CLOSE_REASON_LOCAL,
		RemoteShutdown = RTC_CLOSE_REASON_REMOTE_SHUTDOWN,
		RemoteAbort = RTC_CLOSE_REASON_REMOTE_ABORT,
		SctpTimeout = RTC_CLOSE_REASON_SCTP_TIMEOUT,
		IceFailed = RTC_CLOSE_REASON_ICE_FAILED,
		TransportFailed = RTC_CLOSE_REASON_TRANSPORT_FAILED
	};

	PeerConnection();
	PeerConnection(Configuration config);
	~PeerConnection();

	void close();
	// Initiate force closure without blocking; ready after final transport destruction.
	std::shared_future<void> closeAsync();
	void closeAsync(std::function<void()> callback);
	// External threads only: initiate closure and wait at most timeout for teardown.
	bool closeAndWait(std::chrono::milliseconds timeout);

	const Configuration *config() const;
	State state() const;
	IceState iceState() const;
	GatheringState gatheringState() const;
	SignalingState signalingState() const;
	CloseReason closeReason() const;
	bool negotiationNeeded() const;
	bool hasMedia() const;
	optional<Description> localDescription() const;
	optional<Description> remoteDescription() const;
	size_t remoteMaxMessageSize() const;
	optional<string> localAddress() const;
	optional<string> remoteAddress() const;
	uint16_t maxDataChannelId() const;
	bool getSelectedCandidatePair(Candidate *local, Candidate *remote);

	void setLocalDescription(Description::Type type = Description::Type::Unspec, LocalDescriptionInit init = {});
	void gatherLocalCandidates(std::vector<IceServer> additionalIceServers = {});
	void setRemoteDescription(Description description);
	void addRemoteCandidate(Candidate candidate);

	// For specific use cases only
	Description createOffer();
	Description createAnswer();

	void setMediaHandler(shared_ptr<MediaHandler> handler);
	shared_ptr<MediaHandler> getMediaHandler();

	[[nodiscard]] shared_ptr<DataChannel> createDataChannel(string label,
	                                                        DataChannelInit init = {});
	void onDataChannel(std::function<void(std::shared_ptr<DataChannel> dataChannel)> callback);

	[[nodiscard]] shared_ptr<Track> addTrack(Description::Media description);
	void onTrack(std::function<void(std::shared_ptr<Track> track)> callback);

	void onLocalDescription(std::function<void(Description description)> callback);
	void onLocalCandidate(std::function<void(Candidate candidate)> callback);
	void onStateChange(std::function<void(State state)> callback);
	void onIceStateChange(std::function<void(IceState state)> callback);
	void onGatheringStateChange(std::function<void(GatheringState state)> callback);
	// Each time ICE selects another pair, including a renomination after the connection is up
	void onSelectedCandidatePairChange(
	    std::function<void(Candidate local, Candidate remote)> callback);
	void onSignalingStateChange(std::function<void(SignalingState state)> callback);

	void resetCallbacks();
	CertificateFingerprint remoteFingerprint();

	// Stats
	void clearStats();
	size_t bytesSent();
	size_t bytesReceived();
	optional<std::chrono::milliseconds> rtt();
	optional<std::chrono::milliseconds> iceRtt();
	optional<SctpStats> sctpStats();
};

RTC_CPP_EXPORT std::ostream &operator<<(std::ostream &out, PeerConnection::State state);
RTC_CPP_EXPORT std::ostream &operator<<(std::ostream &out, PeerConnection::IceState state);
RTC_CPP_EXPORT std::ostream &operator<<(std::ostream &out, PeerConnection::GatheringState state);
RTC_CPP_EXPORT std::ostream &operator<<(std::ostream &out, PeerConnection::SignalingState state);

} // namespace rtc

#endif
