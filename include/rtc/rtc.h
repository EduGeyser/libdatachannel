/**
 * Copyright (c) 2019-2021 Paul-Louis Ageneau
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 */

#ifndef RTC_C_API
#define RTC_C_API

#include "version.h"

#ifdef __cplusplus
extern "C" {
#endif

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef RTC_STATIC
#define RTC_C_EXPORT
#else // dynamic library
#ifdef _WIN32
#ifdef RTC_EXPORTS
#define RTC_C_EXPORT __declspec(dllexport) // building the library
#else
#define RTC_C_EXPORT __declspec(dllimport) // using the library
#endif
#else // not WIN32
#define RTC_C_EXPORT
#endif
#endif

#ifndef RTC_ENABLE_WEBSOCKET
#define RTC_ENABLE_WEBSOCKET 1
#endif

#ifndef RTC_ENABLE_MEDIA
#define RTC_ENABLE_MEDIA 1
#endif

#define RTC_DEFAULT_MTU 1280 // IPv6 minimum guaranteed MTU

#if RTC_ENABLE_MEDIA
#define RTC_DEFAULT_MAX_FRAGMENT_SIZE ((uint16_t)(RTC_DEFAULT_MTU - 12 - 8 - 40)) // SRTP/UDP/IPv6
#define RTC_DEFAULT_MAX_STORED_PACKET_COUNT 512
// Deprecated, do not use
#define RTC_DEFAULT_MAXIMUM_FRAGMENT_SIZE RTC_DEFAULT_MAX_FRAGMENT_SIZE
#define RTC_DEFAULT_MAXIMUM_PACKET_COUNT_FOR_NACK_CACHE RTC_DEFAULT_MAX_STORED_PACKET_COUNT
#endif

#ifdef _WIN32
#ifdef CAPI_STDCALL
#define RTC_API __stdcall
#else
#define RTC_API
#endif
#else // not WIN32
#define RTC_API
#endif

#if defined(__GNUC__) || defined(__clang__)
#define RTC_DEPRECATED __attribute__((deprecated))
#elif defined(_MSC_VER)
#define RTC_DEPRECATED __declspec(deprecated)
#else
#define DEPRECATED
#endif

// libdatachannel C API

typedef enum {
	RTC_NEW = 0,
	RTC_CONNECTING = 1,
	RTC_CONNECTED = 2,
	RTC_DISCONNECTED = 3,
	RTC_FAILED = 4,
	RTC_CLOSED = 5
} rtcState;

typedef enum {
	RTC_ICE_NEW = 0,
	RTC_ICE_CHECKING = 1,
	RTC_ICE_CONNECTED = 2,
	RTC_ICE_COMPLETED = 3,
	RTC_ICE_FAILED = 4,
	RTC_ICE_DISCONNECTED = 5,
	RTC_ICE_CLOSED = 6
} rtcIceState;

typedef enum {
	RTC_GATHERING_NEW = 0,
	RTC_GATHERING_INPROGRESS = 1,
	RTC_GATHERING_COMPLETE = 2
} rtcGatheringState;

typedef enum {
	RTC_SIGNALING_STABLE = 0,
	RTC_SIGNALING_HAVE_LOCAL_OFFER = 1,
	RTC_SIGNALING_HAVE_REMOTE_OFFER = 2,
	RTC_SIGNALING_HAVE_LOCAL_PRANSWER = 3,
	RTC_SIGNALING_HAVE_REMOTE_PRANSWER = 4,
} rtcSignalingState;

typedef enum {
	RTC_CLOSE_REASON_NONE = 0,             // Still open
	RTC_CLOSE_REASON_LOCAL = 1,            // Closed by this side
	RTC_CLOSE_REASON_REMOTE_SHUTDOWN = 2,  // The remote shut SCTP or DTLS down
	RTC_CLOSE_REASON_REMOTE_ABORT = 3,     // The remote aborted the SCTP association
	RTC_CLOSE_REASON_SCTP_TIMEOUT = 4,     // The remote stopped answering SCTP, handshake included
	RTC_CLOSE_REASON_ICE_FAILED = 5,       // ICE lost connectivity to the remote
	RTC_CLOSE_REASON_TRANSPORT_FAILED = 6  // A transport failed otherwise, or could not start
} rtcCloseReason;

typedef enum { // Don't change, it must match plog severity
	RTC_LOG_NONE = 0,
	RTC_LOG_FATAL = 1,
	RTC_LOG_ERROR = 2,
	RTC_LOG_WARNING = 3,
	RTC_LOG_INFO = 4,
	RTC_LOG_DEBUG = 5,
	RTC_LOG_VERBOSE = 6
} rtcLogLevel;

typedef enum {
	RTC_CERTIFICATE_DEFAULT = 0, // ECDSA
	RTC_CERTIFICATE_ECDSA = 1,
	RTC_CERTIFICATE_RSA = 2,
} rtcCertificateType;

typedef enum {
	// video
	RTC_CODEC_H264 = 0,
	RTC_CODEC_VP8 = 1,
	RTC_CODEC_VP9 = 2,
	RTC_CODEC_H265 = 3,
	RTC_CODEC_AV1 = 4,

	// audio
	RTC_CODEC_OPUS = 128,
	RTC_CODEC_PCMU = 129,
	RTC_CODEC_PCMA = 130,
	RTC_CODEC_AAC = 131,
	RTC_CODEC_G722 = 132,
} rtcCodec;

typedef enum {
	RTC_DIRECTION_UNKNOWN = 0,
	RTC_DIRECTION_SENDONLY = 1,
	RTC_DIRECTION_RECVONLY = 2,
	RTC_DIRECTION_SENDRECV = 3,
	RTC_DIRECTION_INACTIVE = 4
} rtcDirection;

typedef enum { RTC_TRANSPORT_POLICY_ALL = 0, RTC_TRANSPORT_POLICY_RELAY = 1 } rtcTransportPolicy;

#define RTC_ERR_SUCCESS 0
#define RTC_ERR_INVALID -1   // invalid argument
#define RTC_ERR_FAILURE -2   // runtime error
#define RTC_ERR_NOT_AVAIL -3 // element not available
#define RTC_ERR_TOO_SMALL -4 // buffer too small

typedef void(RTC_API *rtcLogCallbackFunc)(rtcLogLevel level, const char *message);
typedef void(RTC_API *rtcDescriptionCallbackFunc)(int pc, const char *sdp, const char *type,
                                                  void *ptr);
typedef void(RTC_API *rtcCandidateCallbackFunc)(int pc, const char *cand, const char *mid,
                                                void *ptr);
typedef void(RTC_API *rtcStateChangeCallbackFunc)(int pc, rtcState state, void *ptr);
typedef void(RTC_API *rtcIceStateChangeCallbackFunc)(int pc, rtcIceState state, void *ptr);
typedef void(RTC_API *rtcGatheringStateCallbackFunc)(int pc, rtcGatheringState state, void *ptr);
// local and remote are candidates, as rtcGetSelectedCandidatePair writes them
typedef void(RTC_API *rtcSelectedCandidatePairCallbackFunc)(int pc, const char *local,
                                                            const char *remote, void *ptr);
typedef void(RTC_API *rtcSignalingStateCallbackFunc)(int pc, rtcSignalingState state, void *ptr);
typedef void(RTC_API *rtcDataChannelCallbackFunc)(int pc, int dc, void *ptr);
typedef void(RTC_API *rtcTrackCallbackFunc)(int pc, int tr, void *ptr);
typedef void(RTC_API *rtcOpenCallbackFunc)(int id, void *ptr);
typedef void(RTC_API *rtcClosedCallbackFunc)(int id, void *ptr);
typedef void(RTC_API *rtcErrorCallbackFunc)(int id, const char *error, void *ptr);
typedef void(RTC_API *rtcMessageCallbackFunc)(int id, const char *message, int size, void *ptr);
typedef void *(RTC_API *rtcInterceptorCallbackFunc)(int pc, const char *message, int size,
                                                    void *ptr);
typedef void(RTC_API *rtcBufferedAmountLowCallbackFunc)(int id, void *ptr);
typedef void(RTC_API *rtcAvailableCallbackFunc)(int id, void *ptr);
typedef void(RTC_API *rtcPliHandlerCallbackFunc)(int tr, void *ptr);
typedef void(RTC_API *rtcRembHandlerCallbackFunc)(int tr, unsigned int bitrate, void *ptr);

typedef struct {
	uint32_t timestamp;
	uint8_t payloadType;
	double timestampSeconds; // negative means not available
} rtcFrameInfo;

typedef void(RTC_API *rtcFrameCallbackFunc)(int tr, const char *data, int size,
                                            const rtcFrameInfo *info, void *ptr);

// Log

// NULL cb on the first call will log to stdout
RTC_C_EXPORT void rtcInitLogger(rtcLogLevel level, rtcLogCallbackFunc cb);

// User pointer
RTC_C_EXPORT void rtcSetUserPointer(int id, void *ptr);
RTC_C_EXPORT void *rtcGetUserPointer(int i);

// PeerConnection

typedef struct {
	const char **iceServers;
	int iceServersCount;
	const char *proxyServer; // libnice only
	const char *bindAddress; // libjuice only, NULL means any
	rtcCertificateType certificateType;
	const char *certificatePemFile; // NULL for autogenerated certificate
	const char *keyPemFile;         // NULL for autogenerated certificate
	const char *keyPemPass;         // NULL if no pass
	rtcTransportPolicy iceTransportPolicy;
	bool enableIceTcp;
	bool enableIceUdpMux; // libjuice only
	bool disableAutoNegotiation;
	bool forceMediaTransport;
	int portRangeBegin;      // 0 means automatic, otherwise 1-65535
	int portRangeEnd;        // 0 means automatic, otherwise 1-65535
	int mtu;                 // <= 0 means automatic
	int maxMessageSize;      // <= 0 means default
	bool disableFingerprintVerification;
	bool manualDataChannelDscp;
	int dataChannelDscp; // 0-63, ignored if manualDataChannelDscp is false (default AF11, DSCP 10)
	bool iceUdpMuxDirect; // libjuice only, skip a pending listener's admission
	bool disableIpv6;
	const char *const *candidateAddresses; // numeric local host candidate allowlist
	int candidateAddressesCount;
} rtcConfiguration;

typedef struct {
	const char *iceUfrag;
	const char *icePwd;
} rtcLocalDescriptionInit;

// Incoming ICE UDP requests (libjuice backend only).
typedef struct {
	const char *bindAddress;
	uint16_t port;
	unsigned int maxPendingRequests; // 0 = 256, maximum 4096
	unsigned int requestTimeoutMs;   // 0 = 5000, maximum 30000
	bool sharedEndpoint; // Each local address is bound separately on demand
} rtcIceUdpMuxListenerConfiguration;

typedef struct {
	uint64_t id;
	const char *localUfrag;
	const char *remoteUfrag;
	const char *remoteAddress;
	uint16_t remotePort;
	const char *localAddress; // Present on a shared endpoint
} rtcIceUdpMuxRequest;

typedef struct {
	uint64_t received;
	uint64_t rejected;
	uint64_t notifications;
	uint64_t duplicates;
	unsigned int agents;
	unsigned int mappedTuples;
	unsigned int pendingRequests;
	uint64_t bytesReceived, sent, bytesSent;
	uint64_t unroutable, unauthenticated, pendingDropped, replayed, expired;
	uint64_t applicationRejected, relayDropped, relayFiltered;
} rtcIceUdpMuxListenerStats;

typedef struct {
	const char *ufragPrefix;
	const void *secret;
	int secretSize;
} rtcIceUdpMuxAdmissionKey;

// A key's password is BASE64(HMAC-SHA256(secret, context || local ufrag)[0..24]).
typedef struct {
	const void *context;
	int contextSize;
	const rtcIceUdpMuxAdmissionKey *keys;
	int keysCount;
} rtcIceUdpMuxAdmission;

// Metadata is borrowed for this callback only. Copy it before queuing work.
// The callback runs outside the UDP receive lock. It may reject requests, but
// must not delete the listener. Deletion waits for callbacks to return.
typedef void(RTC_API *rtcIceUdpMuxRequestCallbackFunc)(int listener,
	const rtcIceUdpMuxRequest *request, void *ptr);

// For sharedEndpoint=true, use rtcBindIceUdpMuxEndpointAddress to bind each local address
// and rtcConfigureIceUdpMuxEndpoint to hold unknown checks. To accept a check, create a peer
// with enableIceUdpMux, iceUdpMuxDirect and disableAutoNegotiation, the listener's bindAddress,
// and both port range endpoints set to the listener port. Apply the matching remote SDP and
// use rtcSetLocalDescriptionEx with the matching local ufrag and password. ICE gathering
// registers the peer and libjuice replays matching, authenticated checks automatically.
// Use rtcRejectIceUdpMuxRequest with the request ID to reject a check.
RTC_C_EXPORT int rtcCreateIceUdpMuxListener(const rtcIceUdpMuxListenerConfiguration *config,
	rtcIceUdpMuxRequestCallbackFunc cb, void *ptr); // returns listener id
RTC_C_EXPORT int rtcDeleteIceUdpMuxListener(int listener);

// For sharedEndpoint=false, use prepare then accept for a new peer, or attach for an
// existing peer. Prepare verifies STUN authentication and configures the peer before
// it receives packets. Install peer callbacks before accepting. On every return, *pc >= 0
// belongs to the caller, including configuration failures. Close and delete it normally.
// *pc is -1 when no peer was created.
RTC_C_EXPORT int rtcPrepareIceUdpMuxPeer(int listener, uint64_t requestId,
	const rtcConfiguration *config, const char *remoteSdp,
	const rtcLocalDescriptionInit *localInit, int *pc);
RTC_C_EXPORT int rtcAcceptIceUdpMuxPeer(int listener, uint64_t requestId, int pc);
// Authenticate and attach another source tuple to an existing peer. Its local
// credentials and remote identity are retained; failure never closes the peer.
RTC_C_EXPORT int rtcAttachIceUdpMuxPeer(int listener, uint64_t requestId, int pc);
RTC_C_EXPORT int rtcRejectIceUdpMuxRequest(int listener, uint64_t requestId);
RTC_C_EXPORT int rtcBindIceUdpMuxEndpointAddress(int listener, const char *address,
                                                 char *reason, size_t reasonSize);
RTC_C_EXPORT int rtcConfigureIceUdpMuxEndpoint(int listener, unsigned int maxPending,
                                               uint64_t timeoutMs, bool holdUnknown);
RTC_C_EXPORT int rtcGetIceUdpMuxListenerStats(int listener, rtcIceUdpMuxListenerStats *stats);
// Drop requests that neither a key nor a registered peer authenticates, natively and before
// any callback. Secrets are copied. NULL holds every request again.
RTC_C_EXPORT int rtcSetIceUdpMuxAdmission(int listener, const rtcIceUdpMuxAdmission *admission);
// Read a PROXY protocol v2 header from these relays (numeric addresses or CIDR ranges) on a shared
// ICE UDP port, for listeners and peers alike. Replies go back through the relay, and nothing else
// leaves straight but STUN server lookups. Other incoming datagrams are dropped except STUN
// responses to the port's own requests. The port stays bound until a count of 0 clears it, or
// rtcCleanup once no peer connection is left.
RTC_C_EXPORT int rtcSetIceUdpMuxProxyProtocol(const char *bindAddress, uint16_t port,
	const char *const *proxies, int count);
// The relay a client comes through on such a port, as "address:port", by the numeric client
// address and port its header declared. RTC_ERR_NOT_AVAIL when no relay speaks for it.
RTC_C_EXPORT int rtcGetIceUdpMuxProxyRelay(const char *bindAddress, uint16_t port,
	const char *clientAddress, uint16_t clientPort, char *buffer, int size);

// Persistent STUN monitoring on a shared UDP socket, with no ICE peer (libjuice only).
typedef struct {
	const char *bindAddress; // Must exactly match the listener/peer's configured bind address
	uint16_t localPort;     // Explicit shared port required
	const char *serverHost;
	uint16_t serverPort;
} rtcStunUdpMuxMonitorConfiguration;

typedef enum {
	RTC_STUN_BINDING_PENDING = 0,
	RTC_STUN_BINDING_SUCCEEDED = 1,
	RTC_STUN_BINDING_FAILED = 2
} rtcStunBindingState;

#define RTC_STUN_ADDRESS_MAX_LENGTH 64
typedef struct {
	char serverAddress[RTC_STUN_ADDRESS_MAX_LENGTH];
	uint16_t serverPort;
	char mappedAddress[RTC_STUN_ADDRESS_MAX_LENGTH];
	uint16_t mappedPort;
	rtcStunBindingState state;
	uint64_t successfulResponses;
	uint64_t failedTransactions;
	uint64_t mappingRevision;
	uint64_t lastSuccessAgeMs; // UINT64_MAX before any successful observation
} rtcStunBinding;

RTC_C_EXPORT int rtcCreateStunUdpMuxMonitor(const rtcStunUdpMuxMonitorConfiguration *config);
// Prefer this factory when an listener already owns the shared UDP socket.
RTC_C_EXPORT int rtcCreateIceUdpMuxStunMonitor(int listener, const char *serverHost, uint16_t serverPort);
RTC_C_EXPORT int rtcCreateIceUdpMuxStunMonitorOnAddress(int listener, const char *serverHost,
                                                       uint16_t serverPort, const char *localAddress);
RTC_C_EXPORT int rtcDeleteStunUdpMuxMonitor(int monitor);
// Copies owned strings/counters/age atomically per resolved server. Reading sends
// no packets. Returns RTC_ERR_NOT_AVAIL for an unresolved/nonexistent server index.
RTC_C_EXPORT int rtcGetStunUdpMuxBinding(int monitor, unsigned int index, rtcStunBinding *binding);

RTC_C_EXPORT int rtcCreatePeerConnection(const rtcConfiguration *config); // returns pc id
#ifdef RTC_ENABLE_TEST_DIAGNOSTICS
// Test-only native peer construction counter, including incoming peers and
// constructor failures. It does not count live peers.
RTC_C_EXPORT uint64_t rtcGetPeerConnectionCreationAttempts(void);
#endif
RTC_C_EXPORT int rtcClosePeerConnection(int pc);
// Initiate closure and notify once, after final transport destruction, on a worker
// outside transport locks. Keep ptr and the caller-owned handle until notification.
// cb may delete the peer. This never waits for teardown and is callback-safe.
typedef void(RTC_API *rtcPeerConnectionClosedCallbackFunc)(int pc, void *ptr);
RTC_C_EXPORT int rtcClosePeerConnectionAsync(int pc, rtcPeerConnectionClosedCallbackFunc cb, void *ptr);
// Owner threads only: never wait from a native callback or teardown thread.
// Timeout (1..30000 ms) leaves the handle owned by the caller. Success means
// every transport has been destroyed, including externally retained references.
RTC_C_EXPORT int rtcClosePeerConnectionAndWait(int pc, int timeoutMs);
RTC_C_EXPORT int rtcDeletePeerConnection(int pc);

RTC_C_EXPORT int rtcSetLocalDescriptionCallback(int pc, rtcDescriptionCallbackFunc cb);
RTC_C_EXPORT int rtcSetLocalCandidateCallback(int pc, rtcCandidateCallbackFunc cb);
RTC_C_EXPORT int rtcSetStateChangeCallback(int pc, rtcStateChangeCallbackFunc cb);
RTC_C_EXPORT int rtcSetIceStateChangeCallback(int pc, rtcIceStateChangeCallbackFunc cb);
RTC_C_EXPORT int rtcSetGatheringStateChangeCallback(int pc, rtcGatheringStateCallbackFunc cb);
// Called each time ICE selects another pair, including a renomination after the connection is up
RTC_C_EXPORT int rtcSetSelectedCandidatePairChangeCallback(int pc,
                                                           rtcSelectedCandidatePairCallbackFunc cb);
RTC_C_EXPORT int rtcSetSignalingStateChangeCallback(int pc, rtcSignalingStateCallbackFunc cb);

RTC_C_EXPORT int rtcSetLocalDescription(int pc, const char *type); // type may be NULL
RTC_C_EXPORT int rtcSetLocalDescriptionEx(int pc, const char *type,
                                          const rtcLocalDescriptionInit *init);
RTC_C_EXPORT int rtcSetRemoteDescription(int pc, const char *sdp, const char *type);
RTC_C_EXPORT int rtcAddRemoteCandidate(int pc, const char *cand, const char *mid);

RTC_C_EXPORT int rtcGetLocalDescription(int pc, char *buffer, int size);
RTC_C_EXPORT int rtcGetRemoteDescription(int pc, char *buffer, int size);

RTC_C_EXPORT int rtcGetLocalDescriptionType(int pc, char *buffer, int size);
RTC_C_EXPORT int rtcGetRemoteDescriptionType(int pc, char *buffer, int size);

// For specific use cases only
RTC_C_EXPORT int rtcCreateOffer(int pc, char *buffer, int size);
RTC_C_EXPORT int rtcCreateAnswer(int pc, char *buffer, int size);

RTC_C_EXPORT int rtcGetLocalAddress(int pc, char *buffer, int size);
RTC_C_EXPORT int rtcGetRemoteAddress(int pc, char *buffer, int size);

RTC_C_EXPORT int rtcGetSelectedCandidatePair(int pc, char *local, int localSize, char *remote,
                                             int remoteSize);

RTC_C_EXPORT bool rtcIsNegotiationNeeded(int pc);

RTC_C_EXPORT int rtcGetMaxDataChannelStream(int pc);
RTC_C_EXPORT int rtcGetRemoteMaxMessageSize(int pc);

// Round trip time of the SCTP association in milliseconds, RTC_ERR_NOT_AVAIL until it reports one
RTC_C_EXPORT int rtcGetRtt(int pc);
RTC_C_EXPORT int rtcGetIceRtt(int pc);

typedef struct {
	int rtt;                        // Smoothed round trip time in ms, 0 until sampled or under 1 ms
	int rto;                        // Retransmission timeout in milliseconds
	unsigned int congestionWindow;  // Bytes
	unsigned int peerReceiveWindow; // Bytes
	unsigned int unackedChunks;     // DATA chunks sent and not acknowledged yet
	unsigned int pendingChunks;     // Received chunks waiting for reassembly or ordering
	unsigned int dataTimeouts;      // Retransmission timer expiries since the association started
	unsigned int sendQueueBytes;    // Accepted for sending and not acknowledged yet, sent or not
	unsigned int sendBufferSize;    // Bytes the send queue may hold before sending would block
	unsigned int receiveQueueBytes; // Received bytes waiting for reassembly or ordering
	unsigned int fastRetransmits;   // Packets sent by fast retransmit, after gap reports
	unsigned int retransmittedChunks; // DATA chunks sent again, by fast retransmit or timeout
	unsigned int gapSacks;          // SACKs received that reported gaps
	unsigned int duplicateTsnsReceived; // DATA chunks received that had arrived already
	uint64_t packetsSent;
	uint64_t messagesSent;
	uint64_t packetsRetransmitted;
	uint64_t bytesRetransmitted;    // DATA and I-DATA payload bytes
	uint64_t packetsReceived;
	uint64_t messagesReceived;
} rtcSctpStats;

// State of the SCTP association, RTC_ERR_NOT_AVAIL until it is connected
RTC_C_EXPORT int rtcGetSctpStats(int pc, rtcSctpStats *stats);

// Why the peer connection closed or is closing, as an rtcCloseReason
RTC_C_EXPORT int rtcGetCloseReason(int pc);

// DataChannel, Track, and WebSocket common API

RTC_C_EXPORT int rtcSetOpenCallback(int id, rtcOpenCallbackFunc cb);
RTC_C_EXPORT int rtcSetClosedCallback(int id, rtcClosedCallbackFunc cb);
RTC_C_EXPORT int rtcSetErrorCallback(int id, rtcErrorCallbackFunc cb);
RTC_C_EXPORT int rtcSetMessageCallback(int id, rtcMessageCallbackFunc cb);
RTC_C_EXPORT int rtcSendMessage(int id, const char *data, int size);
RTC_C_EXPORT int rtcSendTextMessage(int id, const char *data, int size);
RTC_C_EXPORT int rtcClose(int id);
RTC_C_EXPORT int rtcDelete(int id);
RTC_C_EXPORT bool rtcIsOpen(int id);
RTC_C_EXPORT bool rtcIsClosed(int id);

RTC_C_EXPORT int rtcMaxMessageSize(int id);
RTC_C_EXPORT int rtcGetBufferedAmount(int id); // total size buffered to send
RTC_C_EXPORT int rtcSetBufferedAmountLowThreshold(int id, int amount);
RTC_C_EXPORT int rtcSetBufferedAmountLowCallback(int id, rtcBufferedAmountLowCallbackFunc cb);

// DataChannel, Track, and WebSocket common extended API

RTC_C_EXPORT int rtcGetAvailableAmount(int id); // total size available to receive
RTC_C_EXPORT int rtcSetAvailableCallback(int id, rtcAvailableCallbackFunc cb);
RTC_C_EXPORT int rtcReceiveMessage(int id, char *buffer, int *size);

// DataChannel

typedef struct {
	bool unordered;
	bool unreliable;
	unsigned int maxPacketLifeTime; // ignored if reliable
	unsigned int maxRetransmits;    // ignored if reliable
} rtcReliability;

typedef struct {
	rtcReliability reliability;
	const char *protocol; // empty string if NULL
	bool negotiated;
	bool manualStream;
	uint16_t stream; // numeric ID 0-65534, ignored if manualStream is false
} rtcDataChannelInit;

RTC_C_EXPORT int rtcSetDataChannelCallback(int pc, rtcDataChannelCallbackFunc cb);
RTC_C_EXPORT int rtcCreateDataChannel(int pc, const char *label); // returns dc id
RTC_C_EXPORT int rtcCreateDataChannelEx(int pc, const char *label,
                                        const rtcDataChannelInit *init); // returns dc id
RTC_C_EXPORT int rtcDeleteDataChannel(int dc);

RTC_C_EXPORT int rtcGetDataChannelStream(int dc);
RTC_C_EXPORT int rtcGetDataChannelLabel(int dc, char *buffer, int size);
RTC_C_EXPORT int rtcGetDataChannelProtocol(int dc, char *buffer, int size);
RTC_C_EXPORT int rtcGetDataChannelReliability(int dc, rtcReliability *reliability);

// Track

typedef struct {
	rtcDirection direction;
	rtcCodec codec;
	int payloadType;
	uint32_t ssrc;
	const char *mid;
	const char *name;    // optional
	const char *msid;    // optional
	const char *trackId; // optional, track ID used in MSID
	const char *profile; // optional, codec profile
} rtcTrackInit;

RTC_C_EXPORT int rtcSetTrackCallback(int pc, rtcTrackCallbackFunc cb);
RTC_C_EXPORT int rtcAddTrack(int pc, const char *mediaDescriptionSdp); // returns tr id
RTC_C_EXPORT int rtcAddTrackEx(int pc, const rtcTrackInit *init);      // returns tr id
RTC_C_EXPORT int rtcDeleteTrack(int tr);

RTC_C_EXPORT int rtcGetTrackDescription(int tr, char *buffer, int size);
RTC_C_EXPORT int rtcGetTrackMid(int tr, char *buffer, int size);
RTC_C_EXPORT int rtcGetTrackDirection(int tr, rtcDirection *direction);

RTC_C_EXPORT int rtcRequestKeyframe(int tr);
RTC_C_EXPORT int rtcRequestBitrate(int tr, unsigned int bitrate);

RTC_C_EXPORT int rtcSetFrameCallback(int tr, rtcFrameCallbackFunc cb);

#if RTC_ENABLE_MEDIA

// Media

// Define how OBUs are packetizied in a AV1 Sample
typedef enum {
	RTC_OBU_PACKETIZED_OBU = 0,
	RTC_OBU_PACKETIZED_TEMPORAL_UNIT = 1,
} rtcObuPacketization;

// Define how NAL units are separated in a H264/H265 sample
typedef enum {
	RTC_NAL_SEPARATOR_LENGTH = 0,               // first 4 bytes are NAL unit length
	RTC_NAL_SEPARATOR_LONG_START_SEQUENCE = 1,  // 0x00, 0x00, 0x00, 0x01
	RTC_NAL_SEPARATOR_SHORT_START_SEQUENCE = 2, // 0x00, 0x00, 0x01
	RTC_NAL_SEPARATOR_START_SEQUENCE = 3,       // long or short start sequence
} rtcNalUnitSeparator;

typedef struct {
	uint32_t ssrc;
	const char *cname;
	uint8_t payloadType;
	uint32_t clockRate;
	uint16_t sequenceNumber;
	uint32_t timestamp;

	// H264, H265, AV1
	uint16_t maxFragmentSize; // Maximum fragment size, 0 means default

	// H264/H265 only
	rtcNalUnitSeparator nalSeparator; // NAL unit separator

	// AV1 only
	rtcObuPacketization obuPacketization; // OBU paketization for AV1 samples

	uint8_t playoutDelayId;
	uint16_t playoutDelayMin;
	uint16_t playoutDelayMax;

	uint8_t colorSpaceId;
	uint8_t colorChromaSitingHorz;
	uint8_t colorChromaSitingVert;
	uint8_t colorRange;
	uint8_t colorPrimaries;
	uint8_t colorTransfer;
	uint8_t colorMatrix;
} rtcPacketizerInit;

// Deprecated, do not use
typedef rtcPacketizerInit rtcPacketizationHandlerInit;

typedef struct {
	uint32_t ssrc;
	const char *name;    // optional
	const char *msid;    // optional
	const char *trackId; // optional, track ID used in MSID
} rtcSsrcForTypeInit;

// Opaque type used (via rtcMessage*) to reference an rtc::Message
typedef void *rtcMessage;

// Allocate a new opaque message.
// Must be explicitly freed by rtcDeleteOpaqueMessage() unless
// explicitly returned by a media interceptor callback;
RTC_C_EXPORT rtcMessage *rtcCreateOpaqueMessage(void *data, int size);
RTC_C_EXPORT void rtcDeleteOpaqueMessage(rtcMessage *msg);

// Set MediaInterceptor on peer connection
RTC_C_EXPORT int rtcSetMediaInterceptorCallback(int id, rtcInterceptorCallbackFunc cb);

// Set a packetizer on track
RTC_C_EXPORT int rtcSetH264Packetizer(int tr, const rtcPacketizerInit *init);
RTC_C_EXPORT int rtcSetH265Packetizer(int tr, const rtcPacketizerInit *init);
RTC_C_EXPORT int rtcSetAV1Packetizer(int tr, const rtcPacketizerInit *init);
RTC_C_EXPORT int rtcSetVP8Packetizer(int tr, const rtcPacketizerInit *init);
RTC_C_EXPORT int rtcSetVP9Packetizer(int tr, const rtcPacketizerInit *init);
RTC_C_EXPORT int rtcSetOpusPacketizer(int tr, const rtcPacketizerInit *init);
RTC_C_EXPORT int rtcSetAACPacketizer(int tr, const rtcPacketizerInit *init);
RTC_C_EXPORT int rtcSetPCMUPacketizer(int tr, const rtcPacketizerInit *init);
RTC_C_EXPORT int rtcSetPCMAPacketizer(int tr, const rtcPacketizerInit *init);
RTC_C_EXPORT int rtcSetG722Packetizer(int tr, const rtcPacketizerInit *init);

// Set a depacketizer on track
RTC_C_EXPORT int rtcSetH264Depacketizer(int tr, rtcNalUnitSeparator nalSeparator);
RTC_C_EXPORT int rtcSetH265Depacketizer(int tr, rtcNalUnitSeparator nalSeparator);
RTC_C_EXPORT int rtcSetVP8Depacketizer(int tr);
RTC_C_EXPORT int rtcSetVP9Depacketizer(int tr);
RTC_C_EXPORT int rtcSetAV1Depacketizer(int tr, rtcObuPacketization obuPacketization);
RTC_C_EXPORT int rtcSetOpusDepacketizer(int tr);
RTC_C_EXPORT int rtcSetAACDepacketizer(int tr);
RTC_C_EXPORT int rtcSetPCMUDepacketizer(int tr);
RTC_C_EXPORT int rtcSetPCMADepacketizer(int tr);
RTC_C_EXPORT int rtcSetG722Depacketizer(int tr);

// Deprecated, do not use
RTC_DEPRECATED static inline int
rtcSetH264PacketizationHandler(int tr, const rtcPacketizationHandlerInit *init) {
	return rtcSetH264Packetizer(tr, init);
}
RTC_DEPRECATED static inline int
rtcSetH265PacketizationHandler(int tr, const rtcPacketizationHandlerInit *init) {
	return rtcSetH265Packetizer(tr, init);
}
RTC_DEPRECATED static inline int
rtcSetAV1PacketizationHandler(int tr, const rtcPacketizationHandlerInit *init) {
	return rtcSetAV1Packetizer(tr, init);
}
RTC_DEPRECATED static inline int
rtcSetOpusPacketizationHandler(int tr, const rtcPacketizationHandlerInit *init) {
	return rtcSetOpusPacketizer(tr, init);
}
RTC_DEPRECATED static inline int
rtcSetAACPacketizationHandler(int tr, const rtcPacketizationHandlerInit *init) {
	return rtcSetAACPacketizer(tr, init);
}

// Chain RtcpReceivingSession on track
RTC_C_EXPORT int rtcChainRtcpReceivingSession(int tr);

// Chain RtcpSrReporter on track
RTC_C_EXPORT int rtcChainRtcpSrReporter(int tr);

// Chain RtcpNackResponder on track
RTC_C_EXPORT int rtcChainRtcpNackResponder(int tr, unsigned int maxStoredPacketsCount);

// Chain PliHandler on track
RTC_C_EXPORT int rtcChainPliHandler(int tr, rtcPliHandlerCallbackFunc cb);

// Chain RembHandler on track
RTC_C_EXPORT int rtcChainRembHandler(int tr, rtcRembHandlerCallbackFunc cb);

// Chain PacingHandler on track
RTC_C_EXPORT int rtcChainPacingHandler(int tr, double bitsPerSecond, int sendIntervalMs);

// Transform seconds to timestamp using track's clock rate, result is written to timestamp
RTC_C_EXPORT int rtcTransformSecondsToTimestamp(int id, double seconds, uint32_t *timestamp);

// Transform timestamp to seconds using track's clock rate, result is written to seconds
RTC_C_EXPORT int rtcTransformTimestampToSeconds(int id, uint32_t timestamp, double *seconds);

// Get current timestamp, result is written to timestamp
RTC_C_EXPORT int rtcGetCurrentTrackTimestamp(int id, uint32_t *timestamp);

// Set RTP timestamp for track identified by given id
RTC_C_EXPORT int rtcSetTrackRtpTimestamp(int id, uint32_t timestamp);

// Get timestamp of last RTCP SR, result is written to timestamp
RTC_C_EXPORT int rtcGetLastTrackSenderReportTimestamp(int id, uint32_t *timestamp);

// Get sync timestamps from receiving RTCP session
RTC_C_EXPORT int rtcGetTrackRtcpSyncTimestamps(int tr, uint64_t *rtpTimestamp, uint64_t *ntpTimestamp);

// Get all available payload types for given codec and stores them in buffer, does nothing if
// buffer is NULL
RTC_C_EXPORT int rtcGetTrackPayloadTypesForCodec(int tr, const char *ccodec, int *buffer, int size);

// Get all SSRCs for given track
RTC_C_EXPORT int rtcGetSsrcsForTrack(int tr, uint32_t *buffer, int count);

// Get CName for SSRC
RTC_C_EXPORT int rtcGetCNameForSsrc(int tr, uint32_t ssrc, char *cname, int cnameSize);

// Get all payload types for given codec in given SDP
RTC_C_EXPORT int rtcGetPayloadTypesForCodec(const char *sdp, const char *ccodec, int *buffer, int size);

// Get all SSRCs for given media type in given SDP
RTC_C_EXPORT int rtcGetSsrcsForType(const char *mediaType, const char *sdp, uint32_t *buffer, int bufferSize);

// Set SSRC for given media type in given SDP
RTC_C_EXPORT int rtcSetSsrcForType(const char *mediaType, const char *sdp, char *buffer, const int bufferSize,
                                   rtcSsrcForTypeInit *init);

// For backward compatibility, do not use
RTC_C_EXPORT RTC_DEPRECATED int rtcSetNeedsToSendRtcpSr(int id);

#endif // RTC_ENABLE_MEDIA

#if RTC_ENABLE_WEBSOCKET

// WebSocket

typedef struct {
	bool disableTlsVerification; // if true, don't verify the TLS certificate
	const char *proxyServer;     // only non-authenticated http supported for now
	const char **protocols;
	int protocolsCount;
	int tcpConnectionTimeoutMs; // in milliseconds, 0 means default, < 0 means disabled
	int connectionTimeoutMs;    // in milliseconds, 0 means default, < 0 means disabled
	int pingIntervalMs;         // in milliseconds, 0 means default, < 0 means disabled
	int maxOutstandingPings;    // 0 means default, < 0 means disabled
	int maxMessageSize;         // <= 0 means default
} rtcWsConfiguration;

RTC_C_EXPORT int rtcCreateWebSocket(const char *url); // returns ws id
RTC_C_EXPORT int rtcCreateWebSocketEx(const char *url, const rtcWsConfiguration *config);
RTC_C_EXPORT int rtcDeleteWebSocket(int ws);

RTC_C_EXPORT int rtcGetWebSocketRemoteAddress(int ws, char *buffer, int size);
RTC_C_EXPORT int rtcGetWebSocketPath(int ws, char *buffer, int size);

// WebSocketServer

typedef void(RTC_API *rtcWebSocketClientCallbackFunc)(int wsserver, int ws, void *ptr);

typedef struct {
	uint16_t port;                  // 0 means automatic selection
	bool enableTls;                 // if true, enable TLS (WSS)
	const char *certificatePemFile; // NULL for autogenerated certificate
	const char *keyPemFile;         // NULL for autogenerated certificate
	const char *keyPemPass;         // NULL if no pass
	const char *bindAddress;        // NULL for any
	int connectionTimeoutMs;        // in milliseconds, 0 means default, < 0 means disabled
	int maxMessageSize;             // <= 0 means default
} rtcWsServerConfiguration;

RTC_C_EXPORT int rtcCreateWebSocketServer(const rtcWsServerConfiguration *config,
                                          rtcWebSocketClientCallbackFunc cb); // returns wsserver id
RTC_C_EXPORT int rtcDeleteWebSocketServer(int wsserver);

RTC_C_EXPORT int rtcGetWebSocketServerPort(int wsserver);

#endif

// Global settings

// Note: Applied when threads are spawned
RTC_C_EXPORT int rtcSetThreadPoolSize(unsigned int count);

typedef struct {
	int recvBufferSize;          // in bytes, <= 0 means optimized default
	int sendBufferSize;          // in bytes, <= 0 means optimized default
	int maxChunksOnQueue;        // in chunks, <= 0 means optimized default
	int initialCongestionWindow; // in MTUs, <= 0 means optimized default
	int maxBurst;                // in MTUs, 0 means optimized default, < 0 means disabled
	int congestionControlModule; // 0: RFC2581 (default), 1: HSTCP, 2: H-TCP, 3: RTCC
	int delayedSackTimeMs;       // in milliseconds, 0 means optimized default, < 0 means disabled
	int minRetransmitTimeoutMs;  // in milliseconds, <= 0 means optimized default
	int maxRetransmitTimeoutMs;  // in milliseconds, <= 0 means optimized default
	int initialRetransmitTimeoutMs; // in milliseconds, <= 0 means optimized default
	int maxRetransmitAttempts;      // number of retransmissions, <= 0 means optimized default
	int heartbeatIntervalMs;        // in milliseconds, <= 0 means optimized default
	// Whether max burst shrinks cwnd to what is in flight plus maxBurst MTUs whenever the sender has
	// less in flight than cwnd allows, rather than only limiting each burst: > 0 yes, < 0 no, 0 default (yes)
	int cwndBasedMaxBurst;
} rtcSctpSettings;

// Note: SCTP settings apply to newly-created PeerConnections only
RTC_C_EXPORT int rtcSetSctpSettings(const rtcSctpSettings *settings);

// Optional global preload and cleanup
RTC_C_EXPORT bool rtcPreload(void);
RTC_C_EXPORT void rtcCleanup(void);

#ifdef __cplusplus
} // extern "C"
#endif

#endif
