/**
 * Copyright (c) 2019-2021 Paul-Louis Ageneau
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 */

#include "rtc.h"
#include "rtc.hpp"

#include "impl/internals.hpp"
#include "impl/peerconnection.hpp"
#include "impl/utils.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <exception>
#include <future>
#include <limits>
#include <mutex>
#include <type_traits>
#include <unordered_map>
#include <utility>

using namespace rtc;
using namespace std::chrono_literals;
using std::chrono::milliseconds;

namespace {

// Never destroyed, like Init and the thread pool. Destroying them at exit tore down the peers still
// registered on whichever thread exited, while callback threads went on using them: a callback blocked in
// its host, as in a halting JVM, kept a lock the teardown waited for, and the teardown read maps already
// destroyed. rtcCleanup() still releases what they hold.
auto &peerConnectionMap = *new std::unordered_map<int, shared_ptr<PeerConnection>>;
auto &iceUdpMuxListenerMap = *new std::unordered_map<int, shared_ptr<IceUdpMuxListener>>;
auto &stunUdpMuxMonitorMap = *new std::unordered_map<int, shared_ptr<StunUdpMuxMonitor>>;
auto &dataChannelMap = *new std::unordered_map<int, shared_ptr<DataChannel>>;
auto &trackMap = *new std::unordered_map<int, shared_ptr<Track>>;
#if RTC_ENABLE_MEDIA
auto &rtcpSrReporterMap = *new std::unordered_map<int, shared_ptr<RtcpSrReporter>>;
auto &rtpConfigMap = *new std::unordered_map<int, shared_ptr<RtpPacketizationConfig>>;
auto &rtcpReceivingSessionMap = *new std::unordered_map<int, shared_ptr<RtcpReceivingSession>>;
#endif
#if RTC_ENABLE_WEBSOCKET
auto &webSocketMap = *new std::unordered_map<int, shared_ptr<WebSocket>>;
auto &webSocketServerMap = *new std::unordered_map<int, shared_ptr<WebSocketServer>>;
#endif
auto &userPointerMap = *new std::unordered_map<int, void *>;
auto &mutex = *new std::mutex;
int lastId = 0;

Configuration convertConfiguration(const rtcConfiguration *config) {
	if (!config)
		throw std::invalid_argument("Peer configuration is required");
	Configuration c;
	for (int i = 0; i < config->iceServersCount; ++i)
		c.iceServers.emplace_back(string(config->iceServers[i]));

	if (config->proxyServer)
		c.proxyServer.emplace(config->proxyServer);

	if (config->bindAddress)
		c.bindAddress = string(config->bindAddress);

	c.disableIpv6 = config->disableIpv6;
	if (config->candidateAddressesCount < 0 ||
	    (config->candidateAddressesCount > 0 && !config->candidateAddresses))
		throw std::invalid_argument("Invalid candidate address list");
	for (int i = 0; i < config->candidateAddressesCount; ++i) {
		if (!config->candidateAddresses[i])
			throw std::invalid_argument("Candidate address is null");
		c.candidateAddresses.emplace_back(config->candidateAddresses[i]);
	}

	if (config->portRangeBegin < 0 || config->portRangeBegin > 65535 ||
	    config->portRangeEnd < 0 || config->portRangeEnd > 65535)
		throw std::invalid_argument("Port range bounds must be between 0 and 65535");

	if (config->portRangeBegin > 0 || config->portRangeEnd > 0) {
		c.portRangeBegin = static_cast<uint16_t>(config->portRangeBegin);
		c.portRangeEnd = static_cast<uint16_t>(config->portRangeEnd);
	}

	c.certificateType = static_cast<CertificateType>(config->certificateType);
	if (config->certificatePemFile)
		c.certificatePemFile = string(config->certificatePemFile);
	if (config->keyPemFile)
		c.keyPemFile = string(config->keyPemFile);
	if (config->keyPemPass)
		c.keyPemPass = string(config->keyPemPass);
	c.iceTransportPolicy = static_cast<TransportPolicy>(config->iceTransportPolicy);
	c.enableIceTcp = config->enableIceTcp;
	c.enableIceUdpMux = config->enableIceUdpMux;
	c.iceUdpMuxDirect = config->iceUdpMuxDirect;
	c.disableAutoNegotiation = config->disableAutoNegotiation;
	c.forceMediaTransport = config->forceMediaTransport;
	c.disableFingerprintVerification = config->disableFingerprintVerification;

	if (config->mtu > 0)
		c.mtu = size_t(config->mtu);

	if (config->maxMessageSize)
		c.maxMessageSize = size_t(config->maxMessageSize);

	if (config->manualDataChannelDscp) {
		if (config->dataChannelDscp < 0 || config->dataChannelDscp > 63)
			throw std::invalid_argument("Data Channel DSCP must be between 0 and 63");
		c.dataChannelDscp = static_cast<unsigned int>(config->dataChannelDscp);
	}

	return c;
}

shared_ptr<IceUdpMuxListener> getIceUdpMuxListener(int id) {
	std::lock_guard lock(mutex);
	if (auto it = iceUdpMuxListenerMap.find(id); it != iceUdpMuxListenerMap.end())
		return it->second;
	throw std::invalid_argument("ICE UDP mux listener ID does not exist");
}

shared_ptr<StunUdpMuxMonitor> getStunUdpMuxMonitor(int id) {
	std::lock_guard lock(mutex);
	if (auto it = stunUdpMuxMonitorMap.find(id); it != stunUdpMuxMonitorMap.end())
		return it->second;
	throw std::invalid_argument("STUN UDP mux monitor ID does not exist");
}

int registerStunUdpMuxMonitor(shared_ptr<StunUdpMuxMonitor> monitor) {
	std::lock_guard lock(mutex);
	int id = ++lastId;
	stunUdpMuxMonitorMap.emplace(id, std::move(monitor));
	return id;
}

optional<void *> getUserPointer(int id) {
	std::lock_guard lock(mutex);
	auto it = userPointerMap.find(id);
	return it != userPointerMap.end() ? std::make_optional(it->second) : nullopt;
}

void setUserPointer(int i, void *ptr) {
	std::lock_guard lock(mutex);
	userPointerMap[i] = ptr;
}

shared_ptr<PeerConnection> getPeerConnection(int id) {
	std::lock_guard lock(mutex);
	if (auto it = peerConnectionMap.find(id); it != peerConnectionMap.end())
		return it->second;
	else
		throw std::invalid_argument("PeerConnection ID does not exist");
}

shared_ptr<DataChannel> getDataChannel(int id) {
	std::lock_guard lock(mutex);
	if (auto it = dataChannelMap.find(id); it != dataChannelMap.end())
		return it->second;
	else
		throw std::invalid_argument("DataChannel ID does not exist");
}

shared_ptr<Track> getTrack(int id) {
	std::lock_guard lock(mutex);
	if (auto it = trackMap.find(id); it != trackMap.end())
		return it->second;
	else
		throw std::invalid_argument("Track ID does not exist");
}

int emplacePeerConnection(shared_ptr<PeerConnection> ptr) {
	std::lock_guard lock(mutex);
	int pc = ++lastId;
	peerConnectionMap.emplace(pc, ptr);
	userPointerMap.emplace(pc, nullptr);
	return pc;
}

int emplaceDataChannel(shared_ptr<DataChannel> ptr) {
	std::lock_guard lock(mutex);
	int dc = ++lastId;
	dataChannelMap.emplace(dc, ptr);
	userPointerMap.emplace(dc, nullptr);
	return dc;
}

int emplaceTrack(shared_ptr<Track> ptr) {
	std::lock_guard lock(mutex);
	int tr = ++lastId;
	trackMap.emplace(tr, ptr);
	userPointerMap.emplace(tr, nullptr);
	return tr;
}

void erasePeerConnection(int pc) {
	std::lock_guard lock(mutex);
	if (peerConnectionMap.erase(pc) == 0)
		throw std::invalid_argument("Peer Connection ID does not exist");
	userPointerMap.erase(pc);
}

void eraseDataChannel(int dc) {
	std::lock_guard lock(mutex);
	if (dataChannelMap.erase(dc) == 0)
		throw std::invalid_argument("Data Channel ID does not exist");
	userPointerMap.erase(dc);
}

void eraseTrack(int tr) {
	std::lock_guard lock(mutex);
	if (trackMap.erase(tr) == 0)
		throw std::invalid_argument("Track ID does not exist");
#if RTC_ENABLE_MEDIA
	rtcpSrReporterMap.erase(tr);
	rtpConfigMap.erase(tr);
	rtcpReceivingSessionMap.erase(tr);
#endif
	userPointerMap.erase(tr);
}

size_t eraseAll() {
	std::unordered_map<int, shared_ptr<IceUdpMuxListener>> listeners;
	std::unordered_map<int, shared_ptr<StunUdpMuxMonitor>> monitors;
	{
		std::lock_guard lock(mutex);
		listeners.swap(iceUdpMuxListenerMap);
		monitors.swap(stunUdpMuxMonitorMap);
	}
	// Listener deletion waits for callbacks, which may themselves use the C API.
	for (auto &[id, listener] : listeners)
		listener->stop();
	for (auto &[id, monitor] : monitors)
		monitor->stop();
	std::lock_guard lock(mutex);
	size_t count = dataChannelMap.size() + trackMap.size() + peerConnectionMap.size() +
	               listeners.size() + monitors.size();
	dataChannelMap.clear();
	trackMap.clear();
	peerConnectionMap.clear();
#if RTC_ENABLE_MEDIA
	count += rtcpSrReporterMap.size() + rtpConfigMap.size() + rtcpReceivingSessionMap.size();
	rtcpSrReporterMap.clear();
	rtpConfigMap.clear();
	rtcpReceivingSessionMap.clear();
#endif
#if RTC_ENABLE_WEBSOCKET
	count += webSocketMap.size() + webSocketServerMap.size();
	webSocketMap.clear();
	webSocketServerMap.clear();
#endif
	userPointerMap.clear();
	return count;
}

shared_ptr<Channel> getChannel(int id) {
	std::lock_guard lock(mutex);
	if (auto it = dataChannelMap.find(id); it != dataChannelMap.end())
		return it->second;
	if (auto it = trackMap.find(id); it != trackMap.end())
		return it->second;
#if RTC_ENABLE_WEBSOCKET
	if (auto it = webSocketMap.find(id); it != webSocketMap.end())
		return it->second;
#endif
	throw std::invalid_argument("DataChannel, Track, or WebSocket ID does not exist");
}

void eraseChannel(int id) {
	std::lock_guard lock(mutex);
	if (dataChannelMap.erase(id) != 0) {
		userPointerMap.erase(id);
		return;
	}
	if (trackMap.erase(id) != 0) {
		userPointerMap.erase(id);
#if RTC_ENABLE_MEDIA
		rtcpSrReporterMap.erase(id);
		rtpConfigMap.erase(id);
		rtcpReceivingSessionMap.erase(id);
#endif
		return;
	}
#if RTC_ENABLE_WEBSOCKET
	if (webSocketMap.erase(id) != 0) {
		userPointerMap.erase(id);
		return;
	}
#endif
	throw std::invalid_argument("DataChannel, Track, or WebSocket ID does not exist");
}

int copyAndReturn(string s, char *buffer, int size) {
	if (!buffer)
		return int(s.size() + 1);

	if (size < int(s.size() + 1))
		return RTC_ERR_TOO_SMALL;

	std::copy(s.begin(), s.end(), buffer);
	buffer[s.size()] = '\0';
	return int(s.size() + 1);
}

int copyAndReturn(binary b, char *buffer, int size) {
	if (!buffer)
		return int(b.size());

	if (size < int(b.size()))
		return RTC_ERR_TOO_SMALL;

	auto data = reinterpret_cast<const char *>(b.data());
	std::copy(data, data + b.size(), buffer);
	return int(b.size());
}

template <typename T> int copyAndReturn(std::vector<T> b, T *buffer, int size) {
	if (!buffer)
		return int(b.size());

	if (size < int(b.size()))
		return RTC_ERR_TOO_SMALL;
	std::copy(b.begin(), b.end(), buffer);
	return int(b.size());
}

template <typename F> int wrap(F func) {
	try {
		return int(func());

	} catch (const std::invalid_argument &e) {
		PLOG_ERROR << e.what();
		return RTC_ERR_INVALID;
	} catch (const std::exception &e) {
		PLOG_ERROR << e.what();
		return RTC_ERR_FAILURE;
	}
}

#if RTC_ENABLE_MEDIA

string lowercased(string str) {
	std::transform(str.begin(), str.end(), str.begin(),
	               [](unsigned char c) { return std::tolower(c); });
	return str;
}

shared_ptr<RtcpSrReporter> getRtcpSrReporter(int id) {
	std::lock_guard lock(mutex);
	if (auto it = rtcpSrReporterMap.find(id); it != rtcpSrReporterMap.end()) {
		return it->second;
	} else {
		throw std::invalid_argument("RTCP SR reporter ID does not exist");
	}
}

void emplaceRtcpSrReporter(shared_ptr<RtcpSrReporter> ptr, int tr) {
	std::lock_guard lock(mutex);
	rtcpSrReporterMap.emplace(std::make_pair(tr, ptr));
}

shared_ptr<RtpPacketizationConfig> getRtpConfig(int id) {
	std::lock_guard lock(mutex);
	if (auto it = rtpConfigMap.find(id); it != rtpConfigMap.end()) {
		return it->second;
	} else {
		throw std::invalid_argument("RTP configuration ID does not exist");
	}
}

void emplaceRtpConfig(shared_ptr<RtpPacketizationConfig> ptr, int tr) {
	std::lock_guard lock(mutex);
	rtpConfigMap.emplace(std::make_pair(tr, ptr));
}

shared_ptr<RtcpReceivingSession> getRtcpReceivingSession(int tr) {
	std::lock_guard lock(mutex);
	if (auto it = rtcpReceivingSessionMap.find(tr); it != rtcpReceivingSessionMap.end()) {
		return it->second;
	} else {
		throw std::invalid_argument("RTCP receiving session ID does not exist");
	}
}

void emplaceRtcpReceivingSession(shared_ptr<RtcpReceivingSession> ptr, int tr) {
	std::lock_guard lock(mutex);
	rtcpReceivingSessionMap.emplace(std::make_pair(tr, ptr));
}

shared_ptr<RtpPacketizationConfig>
createRtpPacketizationConfig(const rtcPacketizationHandlerInit *init) {
	if (!init)
		throw std::invalid_argument("Unexpected null pointer for packetization handler init");

	if (!init->cname)
		throw std::invalid_argument("Unexpected null pointer for cname");

	auto config = std::make_shared<RtpPacketizationConfig>(init->ssrc, init->cname,
	                                                       init->payloadType, init->clockRate);
	config->sequenceNumber = init->sequenceNumber;
	config->timestamp = init->timestamp;
	config->playoutDelayId = init->playoutDelayId;
	config->playoutDelayMin = init->playoutDelayMin;
	config->playoutDelayMax = init->playoutDelayMax;
	config->colorSpaceId = init->colorSpaceId;
	config->colorChromaSitingHorz = init->colorChromaSitingHorz;
	config->colorChromaSitingVert = init->colorChromaSitingVert;
	config->colorRange = init->colorRange;
	config->colorPrimaries = init->colorPrimaries;
	config->colorTransfer = init->colorTransfer;
	config->colorMatrix = init->colorMatrix;
	return config;
}

class MediaInterceptor final : public MediaHandler {
public:
	using MessageCallback = std::function<void *(void *data, int size)>;

	MediaInterceptor(MessageCallback cb) : incomingCallback(cb) {}

	// Called when there is traffic coming from the peer
	void incoming(message_vector &messages,
	              [[maybe_unused]] const message_callback &send) override {
		// If no callback is provided, just forward the message on
		if (!incomingCallback)
			return;

		message_vector result;
		for (auto &msg : messages) {
			auto res = incomingCallback(reinterpret_cast<void *>(msg->data()), int(msg->size()));

			// If a null pointer was returned, drop the incoming message
			if (!res)
				continue;

			if (res == msg->data()) {
				// If the original data pointer was returned, forward the incoming message
				result.push_back(std::move(msg));
			} else {
				// else construct a true message_ptr from the returned opaque pointer
				result.push_back(
				    make_message_from_opaque_ptr(std::move(reinterpret_cast<rtcMessage *>(res))));
			}
		}
	}

private:
	MessageCallback incomingCallback;
};

#endif // RTC_ENABLE_MEDIA

#if RTC_ENABLE_WEBSOCKET

shared_ptr<WebSocket> getWebSocket(int id) {
	std::lock_guard lock(mutex);
	if (auto it = webSocketMap.find(id); it != webSocketMap.end())
		return it->second;
	else
		throw std::invalid_argument("WebSocket ID does not exist");
}

int emplaceWebSocket(shared_ptr<WebSocket> ptr) {
	std::lock_guard lock(mutex);
	int ws = ++lastId;
	webSocketMap.emplace(std::make_pair(ws, ptr));
	userPointerMap.emplace(std::make_pair(ws, nullptr));
	return ws;
}

void eraseWebSocket(int ws) {
	std::lock_guard lock(mutex);
	if (webSocketMap.erase(ws) == 0)
		throw std::invalid_argument("WebSocket ID does not exist");
	userPointerMap.erase(ws);
}

shared_ptr<WebSocketServer> getWebSocketServer(int id) {
	std::lock_guard lock(mutex);
	if (auto it = webSocketServerMap.find(id); it != webSocketServerMap.end())
		return it->second;
	else
		throw std::invalid_argument("WebSocketServer ID does not exist");
}

int emplaceWebSocketServer(shared_ptr<WebSocketServer> ptr) {
	std::lock_guard lock(mutex);
	int wsserver = ++lastId;
	webSocketServerMap.emplace(std::make_pair(wsserver, ptr));
	userPointerMap.emplace(std::make_pair(wsserver, nullptr));
	return wsserver;
}

void eraseWebSocketServer(int wsserver) {
	std::lock_guard lock(mutex);
	if (webSocketServerMap.erase(wsserver) == 0)
		throw std::invalid_argument("WebSocketServer ID does not exist");
	userPointerMap.erase(wsserver);
}

#endif

} // namespace

void rtcInitLogger(rtcLogLevel level, rtcLogCallbackFunc cb) {
	LogCallback callback = nullptr;
	if (cb)
		callback = [cb](LogLevel level, string message) {
			cb(static_cast<rtcLogLevel>(level), message.c_str());
		};

	InitLogger(static_cast<LogLevel>(level), callback);
}

void rtcSetUserPointer(int i, void *ptr) { setUserPointer(i, ptr); }

void *rtcGetUserPointer(int i) { return getUserPointer(i).value_or(nullptr); }

int rtcCreateIceUdpMuxListener(const rtcIceUdpMuxListenerConfiguration *config,
                              rtcIceUdpMuxRequestCallbackFunc cb, void *ptr) {
	return wrap([&] {
		if (!config || !cb)
			throw std::invalid_argument("Listener configuration and callback are required");
		IceUdpMuxListenerConfiguration c;
		c.port = config->port;
		if (config->bindAddress)
			c.bindAddress = config->bindAddress;
		c.maxPendingRequests = config->maxPendingRequests;
		c.requestTimeoutMs = config->requestTimeoutMs;
		c.sharedEndpoint = config->sharedEndpoint;
		int id;
		{
			std::lock_guard lock(mutex);
			id = ++lastId;
		}
		auto registered = std::make_shared<std::promise<void>>();
		auto ready = registered->get_future().share();
		auto listener = std::make_shared<IceUdpMuxListener>(std::move(c),
		    [id, cb, ptr, ready](IceUdpMuxRequest request) {
			    ready.wait(); // The handle must exist before callbacks can use it.
			    rtcIceUdpMuxRequest metadata{request.id, request.localUfrag.c_str(),
			        request.remoteUfrag.c_str(), request.remoteAddress.c_str(), request.remotePort,
			        request.localAddress.empty() ? nullptr : request.localAddress.c_str()};
			    cb(id, &metadata, ptr);
		    });
		scope_guard releaseCallback([registered] { registered->set_value(); });
		{
			std::lock_guard lock(mutex);
			iceUdpMuxListenerMap.emplace(id, std::move(listener));
			userPointerMap.emplace(id, ptr);
		}
		return id;
	});
}

int rtcDeleteIceUdpMuxListener(int listener) {
	return wrap([&] {
		auto owned = getIceUdpMuxListener(listener);
		owned->stop();
		std::lock_guard lock(mutex);
		iceUdpMuxListenerMap.erase(listener);
		userPointerMap.erase(listener);
		return RTC_ERR_SUCCESS;
	});
}

int rtcCreateStunUdpMuxMonitor(const rtcStunUdpMuxMonitorConfiguration *config) {
	return wrap([&] {
		if (!config || !config->serverHost)
			throw std::invalid_argument("STUN monitor configuration and host are required");
		StunUdpMuxMonitorConfiguration c;
		if (config->bindAddress) c.bindAddress = config->bindAddress;
		c.localPort = config->localPort;
		c.serverHost = config->serverHost;
		c.serverPort = config->serverPort;
		return registerStunUdpMuxMonitor(std::make_shared<StunUdpMuxMonitor>(std::move(c)));
	});
}

int rtcCreateIceUdpMuxStunMonitor(int listener, const char *serverHost, uint16_t serverPort) {
	return rtcCreateIceUdpMuxStunMonitorOnAddress(listener, serverHost, serverPort, nullptr);
}

int rtcCreateIceUdpMuxStunMonitorOnAddress(int listener, const char *serverHost, uint16_t serverPort,
                                          const char *localAddress) {
	return wrap([&] {
		if (!serverHost)
			throw std::invalid_argument("STUN server host is required");
		optional<string> local;
		if (localAddress) local = localAddress;
		return registerStunUdpMuxMonitor(getIceUdpMuxListener(listener)->monitorStun(
		    serverHost, serverPort, std::move(local)));
	});
}

int rtcDeleteStunUdpMuxMonitor(int monitor) {
	return wrap([&] {
		auto owned = getStunUdpMuxMonitor(monitor);
		owned->stop();
		std::lock_guard lock(mutex);
		stunUdpMuxMonitorMap.erase(monitor);
		return RTC_ERR_SUCCESS;
	});
}

int rtcGetStunUdpMuxBinding(int monitor, unsigned int index, rtcStunBinding *binding) {
	return wrap([&] {
		if (!binding)
			throw std::invalid_argument("STUN binding output is required");
		auto value = getStunUdpMuxMonitor(monitor)->binding(index);
		if (!value) return RTC_ERR_NOT_AVAIL;
		rtcStunBinding copy{};
		if (value->serverAddress.size() >= sizeof(copy.serverAddress) ||
		    value->mappedAddress.size() >= sizeof(copy.mappedAddress))
			throw std::runtime_error("STUN binding address exceeds buffer size");
		std::copy(value->serverAddress.begin(), value->serverAddress.end(), copy.serverAddress);
		std::copy(value->mappedAddress.begin(), value->mappedAddress.end(), copy.mappedAddress);
		copy.serverPort = value->serverPort;
		copy.mappedPort = value->mappedPort;
		copy.state = static_cast<rtcStunBindingState>(value->state);
		copy.successfulResponses = value->successfulResponses;
		copy.failedTransactions = value->failedTransactions;
		copy.mappingRevision = value->mappingRevision;
		copy.lastSuccessAgeMs = value->lastSuccessAgeMs.value_or(std::numeric_limits<uint64_t>::max());
		*binding = copy;
		return RTC_ERR_SUCCESS;
	});
}

int rtcPrepareIceUdpMuxPeer(int listener, uint64_t requestId, const rtcConfiguration *config,
                           const char *remoteSdp, const rtcLocalDescriptionInit *localInit, int *pc) {
	if (pc)
		*pc = -1;
	return wrap([&] {
		if (!pc || !remoteSdp || !localInit || !localInit->iceUfrag || !localInit->icePwd)
			throw std::invalid_argument("Peer output, remote description and ICE credentials are required");
		auto owned = getIceUdpMuxListener(listener);
		shared_ptr<PeerConnection> peer;
		std::exception_ptr error;
		try {
			owned->prepare(requestId, convertConfiguration(config), Description(remoteSdp, "offer"),
			               {string(localInit->iceUfrag), string(localInit->icePwd)}, peer);
		} catch (...) {
			error = std::current_exception();
		}
		// Publish ownership even when preparing the SDP failed after construction.
		if (peer) {
			*pc = emplacePeerConnection(std::move(peer));
		}
		if (error)
			std::rethrow_exception(error);
		return RTC_ERR_SUCCESS;
	});
}

int rtcAcceptIceUdpMuxPeer(int listener, uint64_t requestId, int pc) {
	return wrap([&] {
		getIceUdpMuxListener(listener)->accept(requestId, getPeerConnection(pc));
		return RTC_ERR_SUCCESS;
	});
}

int rtcRejectIceUdpMuxRequest(int listener, uint64_t requestId) {
	return wrap([&] {
		getIceUdpMuxListener(listener)->reject(requestId);
		return RTC_ERR_SUCCESS;
	});
}

int rtcAttachIceUdpMuxPeer(int listener, uint64_t requestId, int pc) {
	return wrap([&] {
		getIceUdpMuxListener(listener)->attach(requestId, getPeerConnection(pc));
		return RTC_ERR_SUCCESS;
	});
}

int rtcBindIceUdpMuxEndpointAddress(int listener, const char *address, char *reason, size_t size) {
	return wrap([&] {
		return getIceUdpMuxListener(listener)->bindEndpointAddress(address, reason, size);
	});
}

int rtcConfigureIceUdpMuxEndpoint(int listener, unsigned int maxPending, uint64_t timeoutMs,
                                 bool holdUnknown) {
	return wrap([&] {
		getIceUdpMuxListener(listener)->configureEndpoint(maxPending, timeoutMs, holdUnknown);
		return RTC_ERR_SUCCESS;
	});
}

int rtcGetIceUdpMuxListenerStats(int listener, rtcIceUdpMuxListenerStats *stats) {
	return wrap([&] {
		if (!stats)
			throw std::invalid_argument("Statistics output is required");
		auto value = getIceUdpMuxListener(listener)->stats();
		*stats = {value.received, value.rejected, value.notifications, value.duplicates,
		          value.agents, value.mappedTuples, value.pendingRequests,
		          value.bytesReceived, value.sent, value.bytesSent, value.unroutable,
		          value.unauthenticated, value.pendingDropped, value.replayed, value.expired,
		          value.applicationRejected, value.relayDropped, value.relayFiltered};
		return RTC_ERR_SUCCESS;
	});
}

int rtcSetIceUdpMuxAdmission(int listener, const rtcIceUdpMuxAdmission *admission) {
	return wrap([&] {
		optional<IceUdpMuxAdmission> value;
		// An invalid key throws after earlier secrets were copied; once handed over, the listener wipes them
		scope_guard wipeSecrets([&] {
			if (value) {
				impl::utils::wipe(value->context);
				for (auto &key : value->keys)
					impl::utils::wipe(key.secret);
			}
		});
		if (admission) {
			if (admission->contextSize < 0 || (admission->contextSize && !admission->context) ||
			    admission->keysCount < 0 || (admission->keysCount && !admission->keys))
				throw std::invalid_argument("Invalid ICE UDP mux admission");
			auto context = static_cast<const byte *>(admission->context);
			value.emplace();
			if (admission->contextSize)
				value->context.assign(context, context + admission->contextSize);
			for (int i = 0; i < admission->keysCount; ++i) {
				const auto &key = admission->keys[i];
				if (!key.ufragPrefix || key.secretSize < 0 || (key.secretSize && !key.secret))
					throw std::invalid_argument("Invalid ICE UDP mux admission key");
				auto secret = static_cast<const byte *>(key.secret);
				value->keys.push_back({key.ufragPrefix, key.secretSize
				    ? binary(secret, secret + key.secretSize) : binary{}});
			}
		}
		getIceUdpMuxListener(listener)->setAdmission(std::move(value));
		return RTC_ERR_SUCCESS;
	});
}

int rtcSetIceUdpMuxProxyProtocol(const char *bindAddress, uint16_t port, const char *const *proxies,
                                 int count) {
	return wrap([&] {
		if (count < 0 || (count > 0 && !proxies))
			throw std::invalid_argument("Invalid PROXY protocol relay list");
		std::vector<string> list;
		for (int i = 0; i < count; ++i) {
			if (!proxies[i])
				throw std::invalid_argument("Invalid PROXY protocol relay");
			list.emplace_back(proxies[i]);
		}
		auto address = bindAddress ? optional<string>(bindAddress) : nullopt;
		SetIceUdpMuxProxyProtocol(port, std::move(address), list);
		return RTC_ERR_SUCCESS;
	});
}

int rtcGetIceUdpMuxProxyRelay(const char *bindAddress, uint16_t port, const char *clientAddress,
                              uint16_t clientPort, char *buffer, int size) {
	return wrap([&] {
		if (!clientAddress)
			throw std::invalid_argument("Unexpected null pointer for client address");
		auto address = bindAddress ? optional<string>(bindAddress) : nullopt;
		if (auto relay = GetIceUdpMuxProxyRelay(port, std::move(address), clientAddress, clientPort))
			return copyAndReturn(std::move(*relay), buffer, size);
		else
			return RTC_ERR_NOT_AVAIL;
	});
}

int rtcCreatePeerConnection(const rtcConfiguration *config) {
	return wrap([config] {
		Configuration c = convertConfiguration(config);
		return emplacePeerConnection(std::make_shared<PeerConnection>(std::move(c)));
	});
}

#ifdef RTC_ENABLE_TEST_DIAGNOSTICS
uint64_t rtcGetPeerConnectionCreationAttempts(void) { return impl::PeerConnection::creationAttempts.load(); }
#endif

int rtcClosePeerConnectionAsync(int pc, rtcPeerConnectionClosedCallbackFunc cb, void *ptr) {
	return wrap([&] {
		if (!cb) throw std::invalid_argument("Completion callback is required");
		getPeerConnection(pc)->closeAsync([pc, cb, ptr] { cb(pc, ptr); });
		return RTC_ERR_SUCCESS;
	});
}

int rtcClosePeerConnection(int pc) {
	return wrap([pc] {
		auto peerConnection = getPeerConnection(pc);
		peerConnection->close();
		return RTC_ERR_SUCCESS;
	});
}

int rtcClosePeerConnectionAndWait(int pc, int timeoutMs) {
	return wrap([pc, timeoutMs] {
		if (timeoutMs < 1 || timeoutMs > 30000) return RTC_ERR_INVALID;
		return getPeerConnection(pc)->closeAndWait(milliseconds(timeoutMs)) ? RTC_ERR_SUCCESS : RTC_ERR_NOT_AVAIL;
	});
}

int rtcDeletePeerConnection(int pc) {
	return wrap([pc] {
		auto peerConnection = getPeerConnection(pc);
		peerConnection->close();
		erasePeerConnection(pc);
		return RTC_ERR_SUCCESS;
	});
}

int rtcSetLocalDescriptionCallback(int pc, rtcDescriptionCallbackFunc cb) {
	return wrap([&] {
		auto peerConnection = getPeerConnection(pc);
		if (cb)
			peerConnection->onLocalDescription([pc, cb](Description desc) {
				if (auto ptr = getUserPointer(pc))
					cb(pc, string(desc).c_str(), desc.typeString().c_str(), *ptr);
			});
		else
			peerConnection->onLocalDescription(nullptr);
		return RTC_ERR_SUCCESS;
	});
}

int rtcSetLocalCandidateCallback(int pc, rtcCandidateCallbackFunc cb) {
	return wrap([&] {
		auto peerConnection = getPeerConnection(pc);
		if (cb)
			peerConnection->onLocalCandidate([pc, cb](Candidate cand) {
				if (auto ptr = getUserPointer(pc))
					cb(pc, cand.candidate().c_str(), cand.mid().c_str(), *ptr);
			});
		else
			peerConnection->onLocalCandidate(nullptr);
		return RTC_ERR_SUCCESS;
	});
}

int rtcSetStateChangeCallback(int pc, rtcStateChangeCallbackFunc cb) {
	return wrap([&] {
		auto peerConnection = getPeerConnection(pc);
		if (cb)
			peerConnection->onStateChange([pc, cb](PeerConnection::State state) {
				if (auto ptr = getUserPointer(pc))
					cb(pc, static_cast<rtcState>(state), *ptr);
			});
		else
			peerConnection->onStateChange(nullptr);
		return RTC_ERR_SUCCESS;
	});
}

int rtcSetIceStateChangeCallback(int pc, rtcIceStateChangeCallbackFunc cb) {
	return wrap([&] {
		auto peerConnection = getPeerConnection(pc);
		if (cb)
			peerConnection->onIceStateChange([pc, cb](PeerConnection::IceState state) {
				if (auto ptr = getUserPointer(pc))
					cb(pc, static_cast<rtcIceState>(state), *ptr);
			});
		else
			peerConnection->onIceStateChange(nullptr);
		return RTC_ERR_SUCCESS;
	});
}

int rtcSetGatheringStateChangeCallback(int pc, rtcGatheringStateCallbackFunc cb) {
	return wrap([&] {
		auto peerConnection = getPeerConnection(pc);
		if (cb)
			peerConnection->onGatheringStateChange([pc, cb](PeerConnection::GatheringState state) {
				if (auto ptr = getUserPointer(pc))
					cb(pc, static_cast<rtcGatheringState>(state), *ptr);
			});
		else
			peerConnection->onGatheringStateChange(nullptr);
		return RTC_ERR_SUCCESS;
	});
}

int rtcSetSelectedCandidatePairChangeCallback(int pc, rtcSelectedCandidatePairCallbackFunc cb) {
	return wrap([&] {
		auto peerConnection = getPeerConnection(pc);
		if (cb)
			peerConnection->onSelectedCandidatePairChange(
			    [pc, cb](Candidate local, Candidate remote) {
				    if (auto ptr = getUserPointer(pc)) {
					    auto localSdp = local.type() == Candidate::Type::Unknown ? string() : string(local);
					    cb(pc, localSdp.c_str(), string(remote).c_str(), *ptr);
				    }
			    });
		else
			peerConnection->onSelectedCandidatePairChange(nullptr);
		return RTC_ERR_SUCCESS;
	});
}

int rtcSetSignalingStateChangeCallback(int pc, rtcSignalingStateCallbackFunc cb) {
	return wrap([&] {
		auto peerConnection = getPeerConnection(pc);
		if (cb)
			peerConnection->onSignalingStateChange([pc, cb](PeerConnection::SignalingState state) {
				if (auto ptr = getUserPointer(pc))
					cb(pc, static_cast<rtcSignalingState>(state), *ptr);
			});
		else
			peerConnection->onSignalingStateChange(nullptr);
		return RTC_ERR_SUCCESS;
	});
}

int rtcSetDataChannelCallback(int pc, rtcDataChannelCallbackFunc cb) {
	return wrap([&] {
		auto peerConnection = getPeerConnection(pc);
		if (cb)
			peerConnection->onDataChannel([pc, cb](shared_ptr<DataChannel> dataChannel) {
				int dc = emplaceDataChannel(dataChannel);
				if (auto ptr = getUserPointer(pc)) {
					rtcSetUserPointer(dc, *ptr);
					cb(pc, dc, *ptr);
				}
			});
		else
			peerConnection->onDataChannel(nullptr);
		return RTC_ERR_SUCCESS;
	});
}

int rtcSetTrackCallback(int pc, rtcTrackCallbackFunc cb) {
	return wrap([&] {
		auto peerConnection = getPeerConnection(pc);
		if (cb)
			peerConnection->onTrack([pc, cb](shared_ptr<Track> track) {
				int tr = emplaceTrack(track);
				if (auto ptr = getUserPointer(pc)) {
					rtcSetUserPointer(tr, *ptr);
					cb(pc, tr, *ptr);
				}
			});
		else
			peerConnection->onTrack(nullptr);
		return RTC_ERR_SUCCESS;
	});
}

int rtcSetLocalDescription(int pc, const char *type) {
	return wrap([&] {
		auto peerConnection = getPeerConnection(pc);
		peerConnection->setLocalDescription(type ? Description::stringToType(type)
		                                         : Description::Type::Unspec);
		return RTC_ERR_SUCCESS;
	});
}

int rtcSetLocalDescriptionEx(int pc, const char *type, const rtcLocalDescriptionInit *init) {
	return wrap([&] {
		auto peerConnection = getPeerConnection(pc);
		LocalDescriptionInit cinit;
		if (init && init->iceUfrag)
			cinit.iceUfrag = string(init->iceUfrag);
		if (init && init->icePwd)
			cinit.icePwd = string(init->icePwd);
		peerConnection->setLocalDescription(
		    type ? Description::stringToType(type) : Description::Type::Unspec, std::move(cinit));
		return RTC_ERR_SUCCESS;
	});
}

int rtcSetRemoteDescription(int pc, const char *sdp, const char *type) {
	return wrap([&] {
		auto peerConnection = getPeerConnection(pc);

		if (!sdp)
			throw std::invalid_argument("Unexpected null pointer for remote description");

		peerConnection->setRemoteDescription({string(sdp), type ? string(type) : ""});
		return RTC_ERR_SUCCESS;
	});
}

int rtcAddRemoteCandidate(int pc, const char *cand, const char *mid) {
	return wrap([&] {
		auto peerConnection = getPeerConnection(pc);

		if (!cand)
			throw std::invalid_argument("Unexpected null pointer for remote candidate");

		peerConnection->addRemoteCandidate({string(cand), mid ? string(mid) : ""});
		return RTC_ERR_SUCCESS;
	});
}

int rtcGetLocalDescription(int pc, char *buffer, int size) {
	return wrap([&] {
		auto peerConnection = getPeerConnection(pc);

		if (auto desc = peerConnection->localDescription())
			return copyAndReturn(string(*desc), buffer, size);
		else
			return RTC_ERR_NOT_AVAIL;
	});
}

int rtcGetRemoteDescription(int pc, char *buffer, int size) {
	return wrap([&] {
		auto peerConnection = getPeerConnection(pc);

		if (auto desc = peerConnection->remoteDescription())
			return copyAndReturn(string(*desc), buffer, size);
		else
			return RTC_ERR_NOT_AVAIL;
	});
}

int rtcGetLocalDescriptionType(int pc, char *buffer, int size) {
	return wrap([&] {
		auto peerConnection = getPeerConnection(pc);

		if (auto desc = peerConnection->localDescription())
			return copyAndReturn(desc->typeString(), buffer, size);
		else
			return RTC_ERR_NOT_AVAIL;
	});
}

int rtcGetRemoteDescriptionType(int pc, char *buffer, int size) {
	return wrap([&] {
		auto peerConnection = getPeerConnection(pc);

		if (auto desc = peerConnection->remoteDescription())
			return copyAndReturn(desc->typeString(), buffer, size);
		else
			return RTC_ERR_NOT_AVAIL;
	});
}

int rtcCreateOffer(int pc, char *buffer, int size) {
	return wrap([&] {
		auto peerConnection = getPeerConnection(pc);

		auto desc = peerConnection->createOffer();
		return copyAndReturn(string(desc), buffer, size);
	});
}

int rtcCreateAnswer(int pc, char *buffer, int size) {
	return wrap([&] {
		auto peerConnection = getPeerConnection(pc);

		auto desc = peerConnection->createAnswer();
		return copyAndReturn(string(desc), buffer, size);
	});
}

int rtcGetLocalAddress(int pc, char *buffer, int size) {
	return wrap([&] {
		auto peerConnection = getPeerConnection(pc);

		if (auto addr = peerConnection->localAddress())
			return copyAndReturn(std::move(*addr), buffer, size);
		else
			return RTC_ERR_NOT_AVAIL;
	});
}

int rtcGetRemoteAddress(int pc, char *buffer, int size) {
	return wrap([&] {
		auto peerConnection = getPeerConnection(pc);

		if (auto addr = peerConnection->remoteAddress())
			return copyAndReturn(std::move(*addr), buffer, size);
		else
			return RTC_ERR_NOT_AVAIL;
	});
}

int rtcGetSelectedCandidatePair(int pc, char *local, int localSize, char *remote, int remoteSize) {
	return wrap([&] {
		auto peerConnection = getPeerConnection(pc);

		Candidate localCand;
		Candidate remoteCand;
		if (!peerConnection->getSelectedCandidatePair(&localCand, &remoteCand))
			return RTC_ERR_NOT_AVAIL;

		int localRet = copyAndReturn(localCand.type() == Candidate::Type::Unknown ? string() : string(localCand),
		                             local, localSize);
		if (localRet < 0)
			return localRet;

		int remoteRet = copyAndReturn(string(remoteCand), remote, remoteSize);
		if (remoteRet < 0)
			return remoteRet;

		return std::max(localRet, remoteRet);
	});
}

bool rtcIsNegotiationNeeded(int pc) {
	return wrap([&] { return getPeerConnection(pc)->negotiationNeeded() ? 0 : 1; }) == 0 ? true
	                                                                                     : false;
}

int rtcGetRtt(int pc) {
	return wrap([&] {
		auto peerConnection = getPeerConnection(pc);

		if (auto rtt = peerConnection->rtt())
			return int(rtt->count());
		else
			return RTC_ERR_NOT_AVAIL;
	});
}

int rtcGetIceRtt(int pc) {
	return wrap([&] {
		auto rtt = getPeerConnection(pc)->iceRtt();
		return rtt ? int(rtt->count()) : RTC_ERR_NOT_AVAIL;
	});
}

int rtcGetSctpStats(int pc, rtcSctpStats *stats) {
	return wrap([&] {
		if (!stats)
			throw std::invalid_argument("Statistics output is required");

		auto peerConnection = getPeerConnection(pc);
		auto value = peerConnection->sctpStats();
		if (!value)
			return RTC_ERR_NOT_AVAIL;

		*stats = {int(value->rtt.count()),  int(value->rto.count()), value->congestionWindow,
		          value->peerReceiveWindow, value->unackedChunks,    value->pendingChunks,
		          value->dataTimeouts,      value->sendQueueBytes,   value->sendBufferSize,
		          value->receiveQueueBytes, value->fastRetransmits, value->retransmittedChunks,
		          value->gapSacks, value->duplicateTsnsReceived, value->packetsSent,
		          value->messagesSent, value->packetsRetransmitted, value->bytesRetransmitted,
		          value->packetsReceived, value->messagesReceived};
		return RTC_ERR_SUCCESS;
	});
}

int rtcGetCloseReason(int pc) {
	return wrap([&] {
		auto peerConnection = getPeerConnection(pc);
		return static_cast<int>(peerConnection->closeReason());
	});
}

int rtcGetMaxDataChannelStream(int pc) {
	return wrap([&] {
		auto peerConnection = getPeerConnection(pc);
		return int(peerConnection->maxDataChannelId());
	});
}

int rtcGetRemoteMaxMessageSize(int pc) {
	return wrap([&] {
		auto peerConnection = getPeerConnection(pc);
		return int(peerConnection->remoteMaxMessageSize());
	});
}

int rtcSetOpenCallback(int id, rtcOpenCallbackFunc cb) {
	return wrap([&] {
		auto channel = getChannel(id);
		if (cb)
			channel->onOpen([id, cb]() {
				if (auto ptr = getUserPointer(id))
					cb(id, *ptr);
			});
		else
			channel->onOpen(nullptr);
		return RTC_ERR_SUCCESS;
	});
}

int rtcSetClosedCallback(int id, rtcClosedCallbackFunc cb) {
	return wrap([&] {
		auto channel = getChannel(id);
		if (cb)
			channel->onClosed([id, cb]() {
				if (auto ptr = getUserPointer(id))
					cb(id, *ptr);
			});
		else
			channel->onClosed(nullptr);
		return RTC_ERR_SUCCESS;
	});
}

int rtcSetErrorCallback(int id, rtcErrorCallbackFunc cb) {
	return wrap([&] {
		auto channel = getChannel(id);
		if (cb)
			channel->onError([id, cb](string error) {
				if (auto ptr = getUserPointer(id))
					cb(id, error.c_str(), *ptr);
			});
		else
			channel->onError(nullptr);
		return RTC_ERR_SUCCESS;
	});
}

int rtcSetMessageCallback(int id, rtcMessageCallbackFunc cb) {
	return wrap([&] {
		auto channel = getChannel(id);
		if (cb)
			channel->onMessage(
			    [id, cb](binary b) {
				    if (auto ptr = getUserPointer(id))
					    cb(id, reinterpret_cast<const char *>(b.data()), int(b.size()), *ptr);
			    },
			    [id, cb](string s) {
				    if (auto ptr = getUserPointer(id))
					    cb(id, s.c_str(), -int(s.size() + 1), *ptr);
			    });
		else
			channel->onMessage(nullptr);
		return RTC_ERR_SUCCESS;
	});
}

int rtcSendMessage(int id, const char *data, int size) {
	return wrap([&] {
		auto channel = getChannel(id);

		if (!data && size != 0)
			throw std::invalid_argument("Unexpected null pointer for data");

		if (size >= 0) {
			auto b = reinterpret_cast<const byte *>(data);
			channel->send(binary(b, b + size));
		} else {
			channel->send(string(data));
		}
		return RTC_ERR_SUCCESS;
	});
}

int rtcSendTextMessage(int id, const char *data, int size) {
	return wrap([&] {
		if (size < 0 || (!data && size != 0))
			throw std::invalid_argument("Invalid text buffer");

		getChannel(id)->send(size == 0 ? string() : string(data, size));
		return RTC_ERR_SUCCESS;
	});
}

int rtcClose(int id) {
	return wrap([&] {
		auto channel = getChannel(id);
		channel->close();
		return RTC_ERR_SUCCESS;
	});
}

int rtcDelete(int id) {
	return wrap([id] {
		auto channel = getChannel(id);
		channel->close();
		eraseChannel(id);
		return RTC_ERR_SUCCESS;
	});
}

bool rtcIsOpen(int id) {
	return wrap([id] { return getChannel(id)->isOpen() ? 0 : 1; }) == 0 ? true : false;
}

bool rtcIsClosed(int id) {
	return wrap([id] { return getChannel(id)->isClosed() ? 0 : 1; }) == 0 ? true : false;
}

int rtcMaxMessageSize(int id) {
	return wrap([id] {
		auto channel = getChannel(id);
		return int(channel->maxMessageSize());
	});
}

int rtcGetBufferedAmount(int id) {
	return wrap([id] {
		auto channel = getChannel(id);
		return int(channel->bufferedAmount());
	});
}

int rtcSetBufferedAmountLowThreshold(int id, int amount) {
	return wrap([&] {
		auto channel = getChannel(id);
		channel->setBufferedAmountLowThreshold(size_t(amount));
		return RTC_ERR_SUCCESS;
	});
}

int rtcSetBufferedAmountLowCallback(int id, rtcBufferedAmountLowCallbackFunc cb) {
	return wrap([&] {
		auto channel = getChannel(id);
		if (cb)
			channel->onBufferedAmountLow([id, cb]() {
				if (auto ptr = getUserPointer(id))
					cb(id, *ptr);
			});
		else
			channel->onBufferedAmountLow(nullptr);
		return RTC_ERR_SUCCESS;
	});
}

int rtcGetAvailableAmount(int id) {
	return wrap([id] { return int(getChannel(id)->availableAmount()); });
}

int rtcSetAvailableCallback(int id, rtcAvailableCallbackFunc cb) {
	return wrap([&] {
		auto channel = getChannel(id);
		if (cb)
			channel->onAvailable([id, cb]() {
				if (auto ptr = getUserPointer(id))
					cb(id, *ptr);
			});
		else
			channel->onAvailable(nullptr);
		return RTC_ERR_SUCCESS;
	});
}

int rtcReceiveMessage(int id, char *buffer, int *size) {
	return wrap([&] {
		auto channel = getChannel(id);

		if (!size)
			throw std::invalid_argument("Unexpected null pointer for size");

		*size = std::abs(*size);

		auto message = channel->peek();
		if (!message)
			return RTC_ERR_NOT_AVAIL;

		return std::visit( //
		    overloaded{
		        [&](binary b) {
			        auto const originalSize = b.size();
			        int ret = copyAndReturn(std::move(b), buffer, *size);
			        if (ret >= 0) {
				        *size = ret;
				        if (buffer) {
					        channel->receive(); // discard
				        }

				        return RTC_ERR_SUCCESS;
			        } else {
				        *size = int(originalSize);
				        return ret;
			        }
		        },
		        [&](string s) {
			        auto const originalSize = s.size();
			        int ret = copyAndReturn(std::move(s), buffer, *size);
			        if (ret >= 0) {
				        *size = -ret;
				        if (buffer) {
					        channel->receive(); // discard
				        }

				        return RTC_ERR_SUCCESS;
			        } else {
				        *size = -int(originalSize + 1);
				        return ret;
			        }
		        },
		    },
		    *message);
	});
}

int rtcCreateDataChannel(int pc, const char *label) {
	return rtcCreateDataChannelEx(pc, label, nullptr);
}

int rtcCreateDataChannelEx(int pc, const char *label, const rtcDataChannelInit *init) {
	return wrap([&] {
		DataChannelInit dci = {};
		if (init) {
			auto *reliability = &init->reliability;
			dci.reliability.unordered = reliability->unordered;
			if (reliability->unreliable) {
				if (reliability->maxPacketLifeTime > 0)
					dci.reliability.maxPacketLifeTime.emplace(
					    milliseconds(reliability->maxPacketLifeTime));
				else
					dci.reliability.maxRetransmits.emplace(reliability->maxRetransmits);
			}

			dci.negotiated = init->negotiated;
			dci.id = init->manualStream ? std::make_optional(init->stream) : nullopt;
			dci.protocol = init->protocol ? init->protocol : "";
		}

		auto peerConnection = getPeerConnection(pc);
		int dc = emplaceDataChannel(
		    peerConnection->createDataChannel(string(label ? label : ""), std::move(dci)));

		if (auto ptr = getUserPointer(pc))
			rtcSetUserPointer(dc, *ptr);

		return dc;
	});
}

int rtcDeleteDataChannel(int dc) {
	return wrap([dc] {
		auto dataChannel = getDataChannel(dc);
		dataChannel->close();
		eraseDataChannel(dc);
		return RTC_ERR_SUCCESS;
	});
}

int rtcGetDataChannelStream(int dc) {
	return wrap([dc] {
		auto dataChannel = getDataChannel(dc);
		if (auto stream = dataChannel->stream())
			return int(*stream);
		else
			return RTC_ERR_NOT_AVAIL;
	});
}

int rtcGetDataChannelLabel(int dc, char *buffer, int size) {
	return wrap([&] {
		auto dataChannel = getDataChannel(dc);
		return copyAndReturn(dataChannel->label(), buffer, size);
	});
}

int rtcGetDataChannelProtocol(int dc, char *buffer, int size) {
	return wrap([&] {
		auto dataChannel = getDataChannel(dc);
		return copyAndReturn(dataChannel->protocol(), buffer, size);
	});
}

int rtcGetDataChannelReliability(int dc, rtcReliability *reliability) {
	return wrap([&] {
		auto dataChannel = getDataChannel(dc);

		if (!reliability)
			throw std::invalid_argument("Unexpected null pointer for reliability");

		Reliability dcr = dataChannel->reliability();
		std::memset(reliability, 0, sizeof(*reliability));
		reliability->unordered = dcr.unordered;
		if (dcr.maxPacketLifeTime) {
			reliability->unreliable = true;
			reliability->maxPacketLifeTime =
			    static_cast<unsigned int>(dcr.maxPacketLifeTime->count());
		} else if (dcr.maxRetransmits) {
			reliability->unreliable = true;
			reliability->maxRetransmits = *dcr.maxRetransmits;
		} else {
			reliability->unreliable = false;
		}
		return RTC_ERR_SUCCESS;
	});
}

int rtcAddTrack(int pc, const char *mediaDescriptionSdp) {
	return wrap([&] {
		if (!mediaDescriptionSdp)
			throw std::invalid_argument("Unexpected null pointer for track media description");

		auto peerConnection = getPeerConnection(pc);
		Description::Media media{string(mediaDescriptionSdp)};
		int tr = emplaceTrack(peerConnection->addTrack(std::move(media)));
		if (auto ptr = getUserPointer(pc))
			rtcSetUserPointer(tr, *ptr);

		return tr;
	});
}

int rtcAddTrackEx(int pc, const rtcTrackInit *init) {
	return wrap([&] {
		auto peerConnection = getPeerConnection(pc);

		if (!init)
			throw std::invalid_argument("Unexpected null pointer for track init");

		auto direction = static_cast<Description::Direction>(init->direction);

		string mid;
		if (init->mid) {
			mid = string(init->mid);
		} else {
			switch (init->codec) {
			case RTC_CODEC_AV1:
			case RTC_CODEC_H264:
			case RTC_CODEC_H265:
			case RTC_CODEC_VP8:
			case RTC_CODEC_VP9:
				mid = "video";
				break;
			case RTC_CODEC_OPUS:
			case RTC_CODEC_PCMU:
			case RTC_CODEC_PCMA:
			case RTC_CODEC_AAC:
				mid = "audio";
				break;
			default:
				mid = "video";
				break;
			}
		}

		int pt = init->payloadType;
		auto profile = init->profile ? std::make_optional(string(init->profile)) : nullopt;

		unique_ptr<Description::Media> description;
		switch (init->codec) {
		case RTC_CODEC_AV1:
		case RTC_CODEC_H264:
		case RTC_CODEC_H265:
		case RTC_CODEC_VP8:
		case RTC_CODEC_VP9: {
			auto video = std::make_unique<Description::Video>(mid, direction);
			switch (init->codec) {
			case RTC_CODEC_AV1:
				video->addAV1Codec(pt, profile);
				break;
			case RTC_CODEC_H264:
				video->addH264Codec(pt, profile);
				break;
			case RTC_CODEC_H265:
				video->addH265Codec(pt, profile);
				break;
			case RTC_CODEC_VP8:
				video->addVP8Codec(pt, profile);
				break;
			case RTC_CODEC_VP9:
				video->addVP9Codec(pt, profile);
				break;
			default:
				break;
			}
			description = std::move(video);
			break;
		}
		case RTC_CODEC_OPUS:
		case RTC_CODEC_PCMU:
		case RTC_CODEC_PCMA:
		case RTC_CODEC_AAC:
		case RTC_CODEC_G722: {
			auto audio = std::make_unique<Description::Audio>(mid, direction);
			switch (init->codec) {
			case RTC_CODEC_OPUS:
				audio->addOpusCodec(pt, profile);
				break;
			case RTC_CODEC_PCMU:
				audio->addPCMUCodec(pt, profile);
				break;
			case RTC_CODEC_PCMA:
				audio->addPCMACodec(pt, profile);
				break;
			case RTC_CODEC_AAC:
				audio->addAACCodec(pt, profile);
				break;
			case RTC_CODEC_G722:
				audio->addG722Codec(pt, profile);
				break;
			default:
				break;
			}
			description = std::move(audio);
			break;
		}
		default:
			break;
		}

		if (!description)
			throw std::invalid_argument("Unexpected codec");

		description->addSSRC(init->ssrc,
		                     init->name ? std::make_optional(string(init->name)) : nullopt,
		                     init->msid ? std::make_optional(string(init->msid)) : nullopt,
		                     init->trackId ? std::make_optional(string(init->trackId)) : nullopt);

		int tr = emplaceTrack(peerConnection->addTrack(std::move(*description)));

		if (auto ptr = getUserPointer(pc))
			rtcSetUserPointer(tr, *ptr);

		return tr;
	});
}

int rtcDeleteTrack(int tr) {
	return wrap([&] {
		auto track = getTrack(tr);
		track->close();
		eraseTrack(tr);
		return RTC_ERR_SUCCESS;
	});
}

int rtcGetTrackDescription(int tr, char *buffer, int size) {
	return wrap([&] {
		auto track = getTrack(tr);
		return copyAndReturn(track->description(), buffer, size);
	});
}

int rtcGetTrackMid(int tr, char *buffer, int size) {
	return wrap([&] {
		auto track = getTrack(tr);
		return copyAndReturn(track->mid(), buffer, size);
	});
}

int rtcGetTrackDirection(int tr, rtcDirection *direction) {
	return wrap([&] {
		if (!direction)
			throw std::invalid_argument("Unexpected null pointer for track direction");

		auto track = getTrack(tr);
		*direction = static_cast<rtcDirection>(track->direction());
		return RTC_ERR_SUCCESS;
	});
}

int rtcRequestKeyframe(int tr) {
	return wrap([&] {
		auto track = getTrack(tr);
		track->requestKeyframe();
		return RTC_ERR_SUCCESS;
	});
}

int rtcRequestBitrate(int tr, unsigned int bitrate) {
	return wrap([&] {
		auto track = getTrack(tr);
		track->requestBitrate(bitrate);
		return RTC_ERR_SUCCESS;
	});
}

int rtcSetFrameCallback(int tr, rtcFrameCallbackFunc cb) {
	return wrap([&] {
		auto track = getTrack(tr);
		if (cb)
			track->onFrame([tr, cb](binary data, FrameInfo info) {
				if (auto ptr = getUserPointer(tr)) {
					rtcFrameInfo frameInfo;
					frameInfo.timestamp = info.timestamp;
					frameInfo.payloadType = info.payloadType;
					frameInfo.timestampSeconds =
					    info.timestampSeconds ? info.timestampSeconds->count() : -1.0;
					cb(tr, reinterpret_cast<const char *>(data.data()), int(data.size()),
					   &frameInfo, *ptr);
				}
			});
		else
			track->onFrame(nullptr);
		return RTC_ERR_SUCCESS;
	});
}

#if RTC_ENABLE_MEDIA

void setSSRC(Description::Media *description, uint32_t ssrc, const char *_name, const char *_msid,
             const char *_trackID) {

	optional<string> name = nullopt;
	if (_name) {
		name = string(_name);
	}

	optional<string> msid = nullopt;
	if (_msid) {
		msid = string(_msid);
	}

	optional<string> trackID = nullopt;
	if (_trackID) {
		trackID = string(_trackID);
	}

	description->addSSRC(ssrc, name, msid, trackID);
}

rtcMessage *rtcCreateOpaqueMessage(void *data, int size) {
	auto src = reinterpret_cast<std::byte *>(data);
	auto msg = new Message(src, src + size);
	// Downgrade the message pointer to the opaque rtcMessage* type
	return reinterpret_cast<rtcMessage *>(msg);
}

void rtcDeleteOpaqueMessage(rtcMessage *msg) {
	// Cast the opaque pointer back to it's true type before deleting
	delete reinterpret_cast<Message *>(msg);
}

int rtcSetMediaInterceptorCallback(int pc, rtcInterceptorCallbackFunc cb) {
	return wrap([&] {
		auto peerConnection = getPeerConnection(pc);

		if (cb == nullptr) {
			peerConnection->setMediaHandler(nullptr);
			return RTC_ERR_SUCCESS;
		}

		auto interceptor = std::make_shared<MediaInterceptor>([pc, cb](void *data, int size) {
			if (auto ptr = getUserPointer(pc))
				return cb(pc, reinterpret_cast<const char *>(data), size, *ptr);
			return data;
		});

		peerConnection->setMediaHandler(interceptor);

		return RTC_ERR_SUCCESS;
	});
}

int rtcSetH264Packetizer(int tr, const rtcPacketizerInit *init) {
	return wrap([&] {
		auto track = getTrack(tr);
		// create RTP configuration
		auto rtpConfig = createRtpPacketizationConfig(init);
		emplaceRtpConfig(rtpConfig, tr);
		// create packetizer
		auto nalSeparator = init ? init->nalSeparator : RTC_NAL_SEPARATOR_LENGTH;
		auto maxFragmentSize =
		    init && init->maxFragmentSize ? init->maxFragmentSize : RTC_DEFAULT_MAX_FRAGMENT_SIZE;
		auto packetizer = std::make_shared<H264RtpPacketizer>(
		    static_cast<rtc::NalUnit::Separator>(nalSeparator), rtpConfig, maxFragmentSize);
		track->setMediaHandler(packetizer);
		return RTC_ERR_SUCCESS;
	});
}

int rtcSetH265Packetizer(int tr, const rtcPacketizerInit *init) {
	return wrap([&] {
		auto track = getTrack(tr);
		// create RTP configuration
		auto rtpConfig = createRtpPacketizationConfig(init);
		emplaceRtpConfig(rtpConfig, tr);
		// create packetizer
		auto nalSeparator = init ? init->nalSeparator : RTC_NAL_SEPARATOR_LENGTH;
		auto maxFragmentSize =
		    init && init->maxFragmentSize ? init->maxFragmentSize : RTC_DEFAULT_MAX_FRAGMENT_SIZE;
		auto packetizer = std::make_shared<H265RtpPacketizer>(
		    static_cast<rtc::NalUnit::Separator>(nalSeparator), rtpConfig, maxFragmentSize);
		track->setMediaHandler(packetizer);
		return RTC_ERR_SUCCESS;
	});
}

int rtcSetAV1Packetizer(int tr, const rtcPacketizerInit *init) {
	return wrap([&] {
		auto track = getTrack(tr);
		// create RTP configuration
		auto rtpConfig = createRtpPacketizationConfig(init);
		emplaceRtpConfig(rtpConfig, tr);
		// create packetizer
		auto maxFragmentSize =
		    init && init->maxFragmentSize ? init->maxFragmentSize : RTC_DEFAULT_MAX_FRAGMENT_SIZE;
		auto packetization = init->obuPacketization == RTC_OBU_PACKETIZED_TEMPORAL_UNIT
		                         ? AV1RtpPacketizer::Packetization::TemporalUnit
		                         : AV1RtpPacketizer::Packetization::Obu;
		auto packetizer =
		    std::make_shared<AV1RtpPacketizer>(packetization, rtpConfig, maxFragmentSize);
		track->setMediaHandler(packetizer);
		return RTC_ERR_SUCCESS;
	});
}

int rtcSetVP8Packetizer(int tr, const rtcPacketizerInit *init) {
	return wrap([&] {
		auto track = getTrack(tr);
		// create RTP configuration
		auto rtpConfig = createRtpPacketizationConfig(init);
		emplaceRtpConfig(rtpConfig, tr);
		// create packetizer
		auto maxFragmentSize =
		    init && init->maxFragmentSize ? init->maxFragmentSize : RTC_DEFAULT_MAX_FRAGMENT_SIZE;
		auto packetizer = std::make_shared<VP8RtpPacketizer>(rtpConfig, maxFragmentSize);
		track->setMediaHandler(packetizer);
		return RTC_ERR_SUCCESS;
	});
}

int rtcSetVP9Packetizer(int tr, const rtcPacketizerInit *init) {
	return wrap([&] {
		auto track = getTrack(tr);
		// create RTP configuration
		auto rtpConfig = createRtpPacketizationConfig(init);
		emplaceRtpConfig(rtpConfig, tr);
		// create packetizer
		auto maxFragmentSize =
		    init && init->maxFragmentSize ? init->maxFragmentSize : RTC_DEFAULT_MAX_FRAGMENT_SIZE;
		auto packetizer = std::make_shared<VP9RtpPacketizer>(rtpConfig, maxFragmentSize);
		track->setMediaHandler(packetizer);
		return RTC_ERR_SUCCESS;
	});
}

int rtcSetOpusPacketizer(int tr, const rtcPacketizerInit *init) {
	return wrap([&] {
		auto track = getTrack(tr);
		// create RTP configuration
		auto rtpConfig = createRtpPacketizationConfig(init);
		emplaceRtpConfig(rtpConfig, tr);
		// create packetizer
		auto packetizer = std::make_shared<OpusRtpPacketizer>(rtpConfig);
		track->setMediaHandler(packetizer);
		return RTC_ERR_SUCCESS;
	});
}

int rtcSetAACPacketizer(int tr, const rtcPacketizerInit *init) {
	return wrap([&] {
		auto track = getTrack(tr);
		// create RTP configuration
		auto rtpConfig = createRtpPacketizationConfig(init);
		emplaceRtpConfig(rtpConfig, tr);
		// create packetizer
		auto packetizer = std::make_shared<AACRtpPacketizer>(rtpConfig);
		track->setMediaHandler(packetizer);
		return RTC_ERR_SUCCESS;
	});
}

int rtcSetPCMUPacketizer(int tr, const rtcPacketizerInit *init) {
	return wrap([&] {
		auto track = getTrack(tr);
		// create RTP configuration
		auto rtpConfig = createRtpPacketizationConfig(init);
		emplaceRtpConfig(rtpConfig, tr);
		// create packetizer
		auto packetizer = std::make_shared<PCMURtpPacketizer>(rtpConfig);
		track->setMediaHandler(packetizer);
		return RTC_ERR_SUCCESS;
	});
}

int rtcSetPCMAPacketizer(int tr, const rtcPacketizerInit *init) {
	return wrap([&] {
		auto track = getTrack(tr);
		// create RTP configuration
		auto rtpConfig = createRtpPacketizationConfig(init);
		emplaceRtpConfig(rtpConfig, tr);
		// create packetizer
		auto packetizer = std::make_shared<PCMARtpPacketizer>(rtpConfig);
		track->setMediaHandler(packetizer);
		return RTC_ERR_SUCCESS;
	});
}

int rtcSetG722Packetizer(int tr, const rtcPacketizerInit *init) {
	return wrap([&] {
		auto track = getTrack(tr);
		// create RTP configuration
		auto rtpConfig = createRtpPacketizationConfig(init);
		emplaceRtpConfig(rtpConfig, tr);
		// create packetizer
		auto packetizer = std::make_shared<G722RtpPacketizer>(rtpConfig);
		track->setMediaHandler(packetizer);
		return RTC_ERR_SUCCESS;
	});
}

int rtcSetAV1Depacketizer(int tr, rtcObuPacketization obuPacketization) {
	return wrap([&] {
		auto track = getTrack(tr);
		auto depacketizer = std::make_shared<AV1RtpDepacketizer>(
		    static_cast<AV1RtpDepacketizer::Packetization>(obuPacketization));
		track->setMediaHandler(depacketizer);
		return RTC_ERR_SUCCESS;
	});
}

int rtcSetH264Depacketizer(int tr, rtcNalUnitSeparator nalSeparator) {
	return wrap([&] {
		auto track = getTrack(tr);
		auto depacketizer = std::make_shared<H264RtpDepacketizer>(
		    static_cast<rtc::NalUnit::Separator>(nalSeparator));
		track->setMediaHandler(depacketizer);
		return RTC_ERR_SUCCESS;
	});
}

int rtcSetH265Depacketizer(int tr, rtcNalUnitSeparator nalSeparator) {
	return wrap([&] {
		auto track = getTrack(tr);
		auto depacketizer = std::make_shared<H265RtpDepacketizer>(
		    static_cast<rtc::NalUnit::Separator>(nalSeparator));
		track->setMediaHandler(depacketizer);
		return RTC_ERR_SUCCESS;
	});
}

int rtcSetVP8Depacketizer(int tr) {
	return wrap([&] {
		auto track = getTrack(tr);
		auto depacketizer = std::make_shared<VP8RtpDepacketizer>();
		track->setMediaHandler(depacketizer);
		return RTC_ERR_SUCCESS;
	});
}

int rtcSetVP9Depacketizer(int tr) {
	return wrap([&] {
		auto track = getTrack(tr);
		auto depacketizer = std::make_shared<VP9RtpDepacketizer>();
		track->setMediaHandler(depacketizer);
		return RTC_ERR_SUCCESS;
	});
}

int rtcSetOpusDepacketizer(int tr) {
	return wrap([&] {
		auto track = getTrack(tr);
		auto depacketizer = std::make_shared<OpusRtpDepacketizer>();
		track->setMediaHandler(depacketizer);
		return RTC_ERR_SUCCESS;
	});
}

int rtcSetAACDepacketizer(int tr) {
	return wrap([&] {
		auto track = getTrack(tr);
		auto depacketizer = std::make_shared<AACRtpDepacketizer>();
		track->setMediaHandler(depacketizer);
		return RTC_ERR_SUCCESS;
	});
}

int rtcSetPCMUDepacketizer(int tr) {
	return wrap([&] {
		auto track = getTrack(tr);
		auto depacketizer = std::make_shared<PCMURtpDepacketizer>();
		track->setMediaHandler(depacketizer);
		return RTC_ERR_SUCCESS;
	});
}

int rtcSetPCMADepacketizer(int tr) {
	return wrap([&] {
		auto track = getTrack(tr);
		auto depacketizer = std::make_shared<PCMARtpDepacketizer>();
		track->setMediaHandler(depacketizer);
		return RTC_ERR_SUCCESS;
	});
}

int rtcSetG722Depacketizer(int tr) {
	return wrap([&] {
		auto track = getTrack(tr);
		auto depacketizer = std::make_shared<G722RtpDepacketizer>();
		track->setMediaHandler(depacketizer);
		return RTC_ERR_SUCCESS;
	});
}

int rtcChainRtcpReceivingSession(int tr) {
	return wrap([&] {
		auto track = getTrack(tr);
		auto session = std::make_shared<rtc::RtcpReceivingSession>();
		track->chainMediaHandler(session);
		emplaceRtcpReceivingSession(session, tr);
		return RTC_ERR_SUCCESS;
	});
}

int rtcChainRtcpSrReporter(int tr) {
	return wrap([&] {
		auto track = getTrack(tr);
		auto config = getRtpConfig(tr);
		auto reporter = std::make_shared<RtcpSrReporter>(config);
		track->chainMediaHandler(reporter);
		emplaceRtcpSrReporter(reporter, tr);
		return RTC_ERR_SUCCESS;
	});
}

int rtcChainRtcpNackResponder(int tr, unsigned int maxStoredPacketsCount) {
	return wrap([&] {
		auto track = getTrack(tr);
		auto responder = std::make_shared<RtcpNackResponder>(maxStoredPacketsCount);
		track->chainMediaHandler(responder);
		return RTC_ERR_SUCCESS;
	});
}

int rtcChainPliHandler(int tr, rtcPliHandlerCallbackFunc cb) {
	return wrap([&] {
		auto track = getTrack(tr);
		auto handler = std::make_shared<PliHandler>([tr, cb] {
			if (auto ptr = getUserPointer(tr))
				cb(tr, *ptr);
		});
		track->chainMediaHandler(handler);
		return RTC_ERR_SUCCESS;
	});
}

int rtcChainRembHandler(int tr, rtcRembHandlerCallbackFunc cb) {
	return wrap([&] {
		auto track = getTrack(tr);
		auto handler = std::make_shared<RembHandler>([tr, cb](unsigned int bitrate) {
			if (auto ptr = getUserPointer(tr))
				cb(tr, bitrate, *ptr);
		});
		track->chainMediaHandler(handler);
		return RTC_ERR_SUCCESS;
	});
}

int rtcChainPacingHandler(int tr, double bitsPerSecond, int sendIntervalMs) {
	return wrap([&] {
		auto track = getTrack(tr);
		auto handler = std::make_shared<PacingHandler>(bitsPerSecond, milliseconds(sendIntervalMs));
		track->chainMediaHandler(handler);
		return RTC_ERR_SUCCESS;
	});
}

int rtcTransformSecondsToTimestamp(int id, double seconds, uint32_t *timestamp) {
	return wrap([&] {
		auto config = getRtpConfig(id);
		if (timestamp)
			*timestamp = config->secondsToTimestamp(seconds);

		return RTC_ERR_SUCCESS;
	});
}

int rtcTransformTimestampToSeconds(int id, uint32_t timestamp, double *seconds) {
	return wrap([&] {
		auto config = getRtpConfig(id);
		if (seconds)
			*seconds = config->timestampToSeconds(timestamp);

		return RTC_ERR_SUCCESS;
	});
}

int rtcGetCurrentTrackTimestamp(int id, uint32_t *timestamp) {
	return wrap([&] {
		auto config = getRtpConfig(id);
		if (timestamp)
			*timestamp = config->timestamp;

		return RTC_ERR_SUCCESS;
	});
}

int rtcSetTrackRtpTimestamp(int id, uint32_t timestamp) {
	return wrap([&] {
		auto config = getRtpConfig(id);
		config->timestamp = timestamp;
		return RTC_ERR_SUCCESS;
	});
}

int rtcGetLastTrackSenderReportTimestamp(int id, uint32_t *timestamp) {
	return wrap([&] {
		auto sender = getRtcpSrReporter(id);
		if (timestamp)
			*timestamp = sender->lastReportedTimestamp();

		return RTC_ERR_SUCCESS;
	});
}

int rtcGetTrackRtcpSyncTimestamps(int tr, uint64_t *rtpTimestamp, uint64_t *ntpTimestamp) {
	return wrap([&] {
		auto session = getRtcpReceivingSession(tr);
		auto timestamps = session->getSyncTimestamps();
		if (rtpTimestamp)
			*rtpTimestamp = timestamps.rtpTimestamp;
		if (ntpTimestamp)
			*ntpTimestamp = timestamps.ntpTimestamp;
		return RTC_ERR_SUCCESS;
	});
}

int rtcGetTrackPayloadTypesForCodec(int tr, const char *ccodec, int *buffer, int size) {
	return wrap([&] {
		auto track = getTrack(tr);
		auto codec = lowercased(string(ccodec));
		auto description = track->description();
		std::vector<int> payloadTypes;
		for (int pt : description.payloadTypes())
			if (lowercased(description.rtpMap(pt)->format) == codec)
				payloadTypes.push_back(pt);

		return copyAndReturn(payloadTypes, buffer, size);
	});
}

int rtcGetSsrcsForTrack(int tr, uint32_t *buffer, int count) {
	return wrap([&] {
		auto track = getTrack(tr);
		auto ssrcs = track->description().getSSRCs();
		return copyAndReturn(ssrcs, buffer, count);
	});
}

int rtcGetCNameForSsrc(int tr, uint32_t ssrc, char *cname, int cnameSize) {
	return wrap([&] {
		auto track = getTrack(tr);
		auto description = track->description();
		auto optCName = description.getCNameForSsrc(ssrc);
		if (optCName.has_value()) {
			return copyAndReturn(optCName.value(), cname, cnameSize);
		} else {
			return 0;
		}
	});
}

int rtcGetSsrcsForType(const char *mediaType, const char *sdp, uint32_t *buffer, int bufferSize) {
	return wrap([&] {
		auto type = lowercased(string(mediaType));
		auto oldSDP = string(sdp);
		auto description = Description(oldSDP, "unspec");
		auto mediaCount = description.mediaCount();
		for (int i = 0; i < mediaCount; i++) {
			if (std::holds_alternative<Description::Media *>(description.media(i))) {
				auto media = std::get<Description::Media *>(description.media(i));
				auto currentMediaType = lowercased(media->type());
				if (currentMediaType == type) {
					auto ssrcs = media->getSSRCs();
					return copyAndReturn(ssrcs, buffer, bufferSize);
				}
			}
		}
		return 0;
	});
}

int rtcSetSsrcForType(const char *mediaType, const char *sdp, char *buffer, const int bufferSize,
                      rtcSsrcForTypeInit *init) {
	return wrap([&] {
		auto type = lowercased(string(mediaType));
		auto prevSDP = string(sdp);
		auto description = Description(prevSDP, "unspec");
		auto mediaCount = description.mediaCount();
		for (int i = 0; i < mediaCount; i++) {
			if (std::holds_alternative<Description::Media *>(description.media(i))) {
				auto media = std::get<Description::Media *>(description.media(i));
				auto currentMediaType = lowercased(media->type());
				if (currentMediaType == type) {
					setSSRC(media, init->ssrc, init->name, init->msid, init->trackId);
					break;
				}
			}
		}
		return copyAndReturn(string(description), buffer, bufferSize);
	});
}

int rtcGetPayloadTypesForCodec(const char *sdp, const char *ccodec, int *buffer, int size) {
	return wrap([&] {
		auto codec = lowercased(string(ccodec));
		auto description = Description(string(sdp), "unspec");
		auto mediaCount = description.mediaCount();
		std::vector<int> payloadTypes;
		for (int i = 0; i < mediaCount; i++) {
			if (std::holds_alternative<Description::Media *>(description.media(i))) {
				auto media = std::get<Description::Media *>(description.media(i));
				for (int pt : media->payloadTypes())
					if (lowercased(media->rtpMap(pt)->format) == codec)
						payloadTypes.push_back(pt);
			}
		}
		return copyAndReturn(payloadTypes, buffer, size);
	});
}

int rtcSetNeedsToSendRtcpSr(int) {
	// Dummy
	return RTC_ERR_SUCCESS;
}

#endif // RTC_ENABLE_MEDIA

#if RTC_ENABLE_WEBSOCKET

int rtcCreateWebSocket(const char *url) {
	return wrap([&] {
		auto webSocket = std::make_shared<WebSocket>();
		webSocket->open(url);
		return emplaceWebSocket(webSocket);
	});
}

int rtcCreateWebSocketEx(const char *url, const rtcWsConfiguration *config) {
	return wrap([&] {
		if (!url)
			throw std::invalid_argument("Unexpected null pointer for URL");

		if (!config)
			throw std::invalid_argument("Unexpected null pointer for config");

		WebSocket::Configuration c;
		c.disableTlsVerification = config->disableTlsVerification;

		if (config->proxyServer)
			c.proxyServer.emplace(config->proxyServer);

		for (int i = 0; i < config->protocolsCount; ++i)
			c.protocols.emplace_back(string(config->protocols[i]));

		if (config->tcpConnectionTimeoutMs > 0)
			c.tcpConnectionTimeout = milliseconds(config->tcpConnectionTimeoutMs);
		else if (config->tcpConnectionTimeoutMs < 0)
			c.tcpConnectionTimeout = milliseconds::zero(); // setting to 0 disables,
			                                            // not setting keeps default
		if (config->connectionTimeoutMs > 0)
			c.connectionTimeout = milliseconds(config->connectionTimeoutMs);
		else if (config->connectionTimeoutMs < 0)
			c.connectionTimeout = milliseconds::zero(); // setting to 0 disables,
			                                            // not setting keeps default
		if (config->pingIntervalMs > 0)
			c.pingInterval = milliseconds(config->pingIntervalMs);
		else if (config->pingIntervalMs < 0)
			c.pingInterval = milliseconds::zero(); // setting to 0 disables,
			                                       // not setting keeps default
		if (config->maxOutstandingPings > 0)
			c.maxOutstandingPings = config->maxOutstandingPings;
		else if (config->maxOutstandingPings < 0)
			c.maxOutstandingPings = 0; // setting to 0 disables, not setting keeps default

		if (config->maxMessageSize > 0)
			c.maxMessageSize = size_t(config->maxMessageSize);

		auto webSocket = std::make_shared<WebSocket>(std::move(c));
		webSocket->open(url);
		return emplaceWebSocket(webSocket);
	});
}

int rtcDeleteWebSocket(int ws) {
	return wrap([&] {
		auto webSocket = getWebSocket(ws);
		webSocket->forceClose();
		webSocket->resetCallbacks(); // not done on close by WebSocket
		eraseWebSocket(ws);
		return RTC_ERR_SUCCESS;
	});
}

int rtcGetWebSocketRemoteAddress(int ws, char *buffer, int size) {
	return wrap([&] {
		auto webSocket = getWebSocket(ws);
		if (auto remoteAddress = webSocket->remoteAddress())
			return copyAndReturn(*remoteAddress, buffer, size);
		else
			return RTC_ERR_NOT_AVAIL;
	});
}

int rtcGetWebSocketPath(int ws, char *buffer, int size) {
	return wrap([&] {
		auto webSocket = getWebSocket(ws);
		if (auto path = webSocket->path())
			return copyAndReturn(*path, buffer, size);
		else
			return RTC_ERR_NOT_AVAIL;
	});
}

int rtcCreateWebSocketServer(const rtcWsServerConfiguration *config,
                             rtcWebSocketClientCallbackFunc cb) {
	return wrap([&] {
		if (!config)
			throw std::invalid_argument("Unexpected null pointer for config");

		if (!cb)
			throw std::invalid_argument("Unexpected null pointer for client callback");

		WebSocketServer::Configuration c;
		c.port = config->port;
		c.enableTls = config->enableTls;
		c.certificatePemFile = config->certificatePemFile
		                           ? make_optional(string(config->certificatePemFile))
		                           : nullopt;
		c.keyPemFile = config->keyPemFile ? make_optional(string(config->keyPemFile)) : nullopt;
		c.keyPemPass = config->keyPemPass ? make_optional(string(config->keyPemPass)) : nullopt;
		c.bindAddress = config->bindAddress ? make_optional(string(config->bindAddress)) : nullopt;

		if (config->maxMessageSize > 0)
			c.maxMessageSize = size_t(config->maxMessageSize);

		auto webSocketServer = std::make_shared<WebSocketServer>(std::move(c));
		int wsserver = emplaceWebSocketServer(webSocketServer);

		webSocketServer->onClient([wsserver, cb](shared_ptr<WebSocket> webSocket) {
			int ws = emplaceWebSocket(webSocket);
			if (auto ptr = getUserPointer(wsserver)) {
				rtcSetUserPointer(wsserver, *ptr);
				cb(wsserver, ws, *ptr);
			}
		});

		return wsserver;
	});
}

int rtcDeleteWebSocketServer(int wsserver) {
	return wrap([&] {
		auto webSocketServer = getWebSocketServer(wsserver);
		webSocketServer->onClient(nullptr);
		webSocketServer->stop();
		eraseWebSocketServer(wsserver);
		return RTC_ERR_SUCCESS;
	});
}

int rtcGetWebSocketServerPort(int wsserver) {
	return wrap([&] {
		auto webSocketServer = getWebSocketServer(wsserver);
		return int(webSocketServer->port());
	});
}

#endif

int rtcSetThreadPoolSize(unsigned int count) {
	return wrap([&] {
		SetThreadPoolSize(count);
		return RTC_ERR_SUCCESS;
	});
}

int rtcSetSctpSettings(const rtcSctpSettings *settings) {
	return wrap([&] {
		SctpSettings s = {};

		if (settings->recvBufferSize > 0)
			s.recvBufferSize = size_t(settings->recvBufferSize);

		if (settings->sendBufferSize > 0)
			s.sendBufferSize = size_t(settings->sendBufferSize);

		if (settings->maxChunksOnQueue > 0)
			s.maxChunksOnQueue = size_t(settings->maxChunksOnQueue);

		if (settings->initialCongestionWindow > 0)
			s.initialCongestionWindow = size_t(settings->initialCongestionWindow);

		if (settings->maxBurst > 0)
			s.maxBurst = size_t(settings->maxBurst);
		else if (settings->maxBurst < 0)
			s.maxBurst = size_t(0); // setting to 0 disables, not setting chooses optimized default

		if (settings->congestionControlModule >= 0)
			s.congestionControlModule = unsigned(settings->congestionControlModule);

		if (settings->delayedSackTimeMs > 0)
			s.delayedSackTime = milliseconds(settings->delayedSackTimeMs);
		else if (settings->delayedSackTimeMs < 0)
			s.delayedSackTime = milliseconds(0);

		if (settings->minRetransmitTimeoutMs > 0)
			s.minRetransmitTimeout = milliseconds(settings->minRetransmitTimeoutMs);

		if (settings->maxRetransmitTimeoutMs > 0)
			s.maxRetransmitTimeout = milliseconds(settings->maxRetransmitTimeoutMs);

		if (settings->initialRetransmitTimeoutMs > 0)
			s.initialRetransmitTimeout = milliseconds(settings->initialRetransmitTimeoutMs);

		if (settings->maxRetransmitAttempts > 0)
			s.maxRetransmitAttempts = settings->maxRetransmitAttempts;

		if (settings->heartbeatIntervalMs > 0)
			s.heartbeatInterval = milliseconds(settings->heartbeatIntervalMs);

		if (settings->cwndBasedMaxBurst != 0)
			s.cwndBasedMaxBurst = settings->cwndBasedMaxBurst > 0;

		SetSctpSettings(std::move(s));
		return RTC_ERR_SUCCESS;
	});
}

bool rtcPreload() {
	try {
		return rtc::Preload();
	} catch (const std::exception &e) {
		PLOG_ERROR << e.what();
		return false;
	}
}

void rtcCleanup() {
	try {
		size_t count = eraseAll();
		if (count != 0) {
			PLOG_INFO << count << " objects were not properly destroyed before cleanup";
		}

		if (rtc::Cleanup().wait_for(10s) == std::future_status::timeout)
			throw std::runtime_error(
			    "Cleanup timeout (possible deadlock or undestructible object)");

	} catch (const std::exception &e) {
		PLOG_ERROR << e.what();
	}
}
