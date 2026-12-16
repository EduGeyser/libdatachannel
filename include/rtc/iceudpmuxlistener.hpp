/**
 * Copyright (c) 2025 Alex Potsides
 * Copyright (c) 2025 Paul-Louis Ageneau
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 */

#ifndef RTC_ICE_UDP_MUX_LISTENER_H
#define RTC_ICE_UDP_MUX_LISTENER_H

#include "common.hpp"
#include "peerconnection.hpp"
#include "stunudpmuxmonitor.hpp"

namespace rtc {

namespace impl {

struct IceUdpMuxListener;

} // namespace impl

struct IceUdpMuxRequest {
	string localUfrag;
	string remoteUfrag;
	string remoteAddress;
	uint16_t remotePort;
	uint64_t id = 0; // Zero for the legacy notification-only listener.
	string localAddress; // Present on a shared endpoint
};

struct IceUdpMuxListenerConfiguration {
	uint16_t port = 0;
	optional<string> bindAddress;
	unsigned int maxPendingRequests = 256;
	unsigned int requestTimeoutMs = 5000;
	bool sharedEndpoint = false;
};

struct IceUdpMuxAdmissionKey {
	string ufragPrefix;
	binary secret;
};

// A key's password is BASE64(HMAC-SHA256(secret, context || local ufrag)[0..24]).
struct IceUdpMuxAdmission {
	binary context;
	std::vector<IceUdpMuxAdmissionKey> keys;
};

struct IceUdpMuxListenerStats {
	uint64_t received = 0;
	uint64_t rejected = 0;
	uint64_t notifications = 0;
	uint64_t duplicates = 0;
	unsigned int agents = 0;
	unsigned int mappedTuples = 0;
	unsigned int pendingRequests = 0;
	uint64_t bytesReceived = 0, sent = 0, bytesSent = 0;
	uint64_t unroutable = 0, unauthenticated = 0, pendingDropped = 0, replayed = 0, expired = 0;
	uint64_t applicationRejected = 0, relayDropped = 0, relayFiltered = 0;
};

// Owns an unaccepted peer. Destruction rejects its request and closes the peer;
// accept() transfers the peer to the caller. Keeps the listener implementation alive.
class RTC_CPP_EXPORT PreparedIceUdpMuxPeer final {
public:
	PreparedIceUdpMuxPeer(PreparedIceUdpMuxPeer &&other) noexcept;
	PreparedIceUdpMuxPeer &operator=(PreparedIceUdpMuxPeer &&other) noexcept;
	PreparedIceUdpMuxPeer(const PreparedIceUdpMuxPeer &) = delete;
	PreparedIceUdpMuxPeer &operator=(const PreparedIceUdpMuxPeer &) = delete;
	~PreparedIceUdpMuxPeer();
	shared_ptr<PeerConnection> peer() const;
	shared_ptr<PeerConnection> accept();

private:
	friend class IceUdpMuxListener;
	PreparedIceUdpMuxPeer(shared_ptr<impl::IceUdpMuxListener> listener, uint64_t id,
	                     shared_ptr<PeerConnection> peer);
	void reset() noexcept;
	shared_ptr<impl::IceUdpMuxListener> mListener;
	uint64_t mId = 0;
	shared_ptr<PeerConnection> mPeer;
};

class RTC_CPP_EXPORT IceUdpMuxListener final : private CheshireCat<impl::IceUdpMuxListener> {
public:
	IceUdpMuxListener(uint16_t port, optional<string> bindAddress = nullopt);
	// Retain incoming requests until accepted, rejected, or expired. The callback
	// runs outside the UDP receive lock; queue slow work on an application executor.
	// With sharedEndpoint enabled, bind the local addresses with bindEndpointAddress()
	// and enable holding unknown checks with configureEndpoint(). To accept a check,
	// create a peer with enableIceUdpMux, iceUdpMuxDirect and disableAutoNegotiation,
	// the listener's bindAddress, and both port range endpoints set to the listener port.
	// Apply the matching remote description and pass the matching local ufrag and password
	// to setLocalDescription().
	// ICE gathering registers the peer and libjuice replays matching, authenticated checks
	// automatically. Pass the request ID to reject() to reject a check.
	IceUdpMuxListener(IceUdpMuxListenerConfiguration config,
	                  std::function<void(IceUdpMuxRequest)> callback);
	~IceUdpMuxListener();

	void stop();

	uint16_t port() const;

	void OnUnhandledStunRequest(std::function<void(IceUdpMuxRequest)> callback);

	// For a non-shared pending listener, use prepare() then accept() for a new peer
	// or attach() for an existing peer. Prepare verifies STUN before allocating a peer, which
	// does not receive packets until accept(). Install callbacks before accepting.
	// If configuration throws after allocation, peer still belongs to the caller
	// and must be closed. A request can be prepared only once.
	void prepare(uint64_t requestId, Configuration config, Description remoteDescription,
	             LocalDescriptionInit localInit, shared_ptr<PeerConnection> &peer);
	PreparedIceUdpMuxPeer prepare(uint64_t requestId, Configuration config,
	                             Description remoteDescription, LocalDescriptionInit localInit);
	void accept(uint64_t requestId, shared_ptr<PeerConnection> peer);
	// Authenticate a new source tuple using an existing peer's ICE credentials.
	// Preserves its DTLS identity, SDP, channels and caller ownership on failure.
	void attach(uint64_t requestId, shared_ptr<PeerConnection> peer);
	void reject(uint64_t requestId);
	// Drop requests that neither a key nor a registered peer authenticates, natively and
	// before any callback. nullopt holds every request again. Pending listeners only.
	void setAdmission(optional<IceUdpMuxAdmission> admission);
	int bindEndpointAddress(const char *address, char *reason, size_t reasonSize);
	void configureEndpoint(unsigned int maxPending, uint64_t timeoutMs, bool holdUnknown);
	IceUdpMuxListenerStats stats() const;
	// The monitor inherits this listener's exact bind address/port and remains
	// caller-owned when the listener stops. Stop it separately when no longer needed.
	shared_ptr<StunUdpMuxMonitor> monitorStun(string serverHost, uint16_t serverPort = 3478,
	                                         optional<string> localAddress = nullopt);

private:
	using CheshireCat<impl::IceUdpMuxListener>::impl;
};

// Reads a PROXY protocol v2 header from these relays, as numeric addresses or CIDR ranges, on a
// shared ICE UDP endpoint, for listeners and peers alike. Replies go back through the relay, and
// nothing else leaves straight but STUN server lookups. Other incoming datagrams are dropped
// except STUN responses to the endpoint's own requests. The endpoint stays bound until an empty
// list clears it, or rtc::Cleanup once no peer connection is left (libjuice only).
RTC_CPP_EXPORT void SetIceUdpMuxProxyProtocol(uint16_t port, optional<string> bindAddress,
                                             const std::vector<string> &proxies);

// The relay a client comes through on such an endpoint, as "address:port", by the numeric client
// address and port its header declared. nullopt when no relay speaks for it (libjuice only).
RTC_CPP_EXPORT optional<string> GetIceUdpMuxProxyRelay(uint16_t port, optional<string> bindAddress,
                                                      const string &clientAddress,
                                                      uint16_t clientPort);

} // namespace rtc

#endif
