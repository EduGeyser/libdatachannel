// Deterministic reproduction of asynchronous close retaining a mux ICE agent.
// The stalled teardown worker models the scheduling race observed on CI.
#include "rtc/rtc.h"
#include "juice/juice.h"
#include "impl/datachannel.hpp"
#include "impl/processor.hpp"
#include "impl/peerconnection.hpp"
#include "rtc/datachannel.hpp"
#include <cstdlib>
#include <future>
#include <iostream>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <thread>
#include <vector>
using namespace std::chrono_literals;
static constexpr int port = 49195;
static void require(bool condition, const char *message) {
    if (!condition) { std::cerr << message << std::endl; std::abort(); }
}
static void ignore(const juice_mux_binding_request_t *, void *) {}
static int agents() {
    juice_mux_stats_t stats{};
    require(juice_mux_get_stats("127.0.0.1", port, &stats) == 0, "read mux stats");
    return stats.agents;
}
static std::pair<int,int> peer(const char *ufrag) {
    rtcConfiguration config{};
    config.bindAddress = "127.0.0.1";
    config.enableIceUdpMux = true;
    config.disableAutoNegotiation = true;
    config.portRangeBegin = port; config.portRangeEnd = port;
    int pc = rtcCreatePeerConnection(&config); require(pc >= 0, "create peer");
    int dc = rtcCreateDataChannel(pc, "test"); require(dc >= 0, "create channel");
    rtcLocalDescriptionInit init{ufrag, "publicTestPassword0000000000"};
    require(rtcSetLocalDescriptionEx(pc, "offer", &init) == 0, "create ICE agent");
    require(agents() == 1, "one agent before close");
    return {pc,dc};
}
struct BlockTeardown {
    std::promise<void> entered, release;
    BlockTeardown() {
        auto future = release.get_future().share();
        rtc::impl::TearDownProcessor::Instance().enqueue([this, future] { entered.set_value(); future.wait(); });
        require(entered.get_future().wait_for(5s) == std::future_status::ready, "teardown worker entered barrier");
    }
    ~BlockTeardown() { release.set_value(); rtc::impl::TearDownProcessor::Instance().join(); }
};
static void RTC_API closed(int pc, void *ptr) {
    auto *done = static_cast<std::promise<void> *>(ptr);
    require(agents() == 0, "async observer runs after native resources are released");
    require(rtcDeletePeerConnection(pc) == 0, "async observer can delete its handle");
    done->set_value();
}
static void checkDisconnectedSend() {
    auto transport = std::make_shared<rtc::impl::SctpTransport>(nullptr, rtc::Configuration{},
        rtc::impl::SctpTransport::Ports{}, nullptr, nullptr, nullptr);
    auto implementation = std::make_shared<rtc::impl::DataChannel>(
        std::weak_ptr<rtc::impl::PeerConnection>{}, "disconnect test", "", rtc::Reliability{});
    implementation->assignStream(0);
    // The SCTP association can end before the peer's processor closes its channels.
    implementation->open(transport);
    rtc::DataChannel channel(implementation);
    require(channel.isOpen(), "channel still reports open after SCTP disconnect");
    try {
        channel.send(rtc::binary{rtc::byte{42}});
    } catch (const std::runtime_error &) {
        return;
    }
    require(false, "SCTP disconnect must fail a send instead of reporting it as buffered");
}

class SctpWire final : public rtc::impl::Transport {
public:
    bool send(rtc::message_ptr message) override {
        std::lock_guard lock(mutex);
        outgoing.push_back(std::move(message));
        return true;
    }

    bool deliverTo(SctpWire &destination, std::optional<rtc::byte> kind = {}) {
        std::vector<rtc::message_ptr> packets;
        {
            std::lock_guard lock(mutex);
            packets.swap(outgoing);
        }
        bool found = false;
        const size_t headerSize = sizeof(sctp_common_header);
        for (auto &packet : packets) {
            if (kind && packet->size() > headerSize && (*packet)[headerSize] == *kind)
                found = true;
            destination.recv(std::move(packet));
        }
        return found;
    }

private:
    std::mutex mutex;
    std::vector<rtc::message_ptr> outgoing;
};

static void checkSendDuringRemoteShutdown(bool completeHandshakeBeforeSend) {
    using rtc::impl::SctpTransport;
    using State = SctpTransport::State;
    using CloseReason = rtc::PeerConnection::CloseReason;
    auto initiatorWire = std::make_shared<SctpWire>();
    auto receiverWire = std::make_shared<SctpWire>();
    rtc::Configuration config;
    config.maxMessageSize = 64;
    auto initiator = std::make_shared<SctpTransport>(initiatorWire, config,
        SctpTransport::Ports{}, nullptr, nullptr, nullptr);
    auto receiver = std::make_shared<SctpTransport>(receiverWire, config,
        SctpTransport::Ports{}, nullptr, nullptr, nullptr);
    initiator->start();
    receiver->start();

    const auto exchangeUntil = [&](auto done, const char *timeoutMessage) {
        auto deadline = std::chrono::steady_clock::now() + 5s;
        while (!done()) {
            require(std::chrono::steady_clock::now() < deadline, timeoutMessage);
            std::this_thread::sleep_for(1ms);
        }
    };
    const auto exchange = [&] {
        initiatorWire->deliverTo(*receiverWire);
        receiverWire->deliverTo(*initiatorWire);
    };
    exchangeUntil([&] {
        exchange();
        return initiator->state() == State::Connected && receiver->state() == State::Connected;
    }, "SCTP peers did not connect");

    try {
        receiver->send(rtc::make_message(65));
        require(false, "oversized send must be rejected");
    } catch (const std::invalid_argument &) {
        require(!receiver->closeReason(), "oversized send must leave the association open");
    }

    std::promise<void> receiveEntered, releaseReceive;
    auto resumeReceive = releaseReceive.get_future();
    if (completeHandshakeBeforeSend) {
        // Hold the receive worker on a message while usrsctp completes the handshake.
        receiver->onRecv([&](rtc::message_ptr message) {
            if (message) {
                receiveEntered.set_value();
                resumeReceive.wait();
            }
        });
        initiator->send(rtc::make_message(1));
        auto entered = receiveEntered.get_future();
        exchangeUntil([&] {
            exchange();
            return entered.wait_for(0s) == std::future_status::ready;
        }, "SCTP receive worker did not enter callback");
    } else {
        // Leave an outbound message unacknowledged so the receiver cannot acknowledge SHUTDOWN.
        require(receiver->send(rtc::make_message(1)), "SCTP receiver sent a message");
    }

    initiator->close();
    if (completeHandshakeBeforeSend) {
        exchangeUntil([&] {
            receiverWire->deliverTo(*initiatorWire);
            return initiatorWire->deliverTo(*receiverWire, rtc::byte{SCTP_SHUTDOWN_COMPLETE});
        }, "SCTP peer did not send SHUTDOWN_COMPLETE");
    } else {
        // Deliver SHUTDOWN without returning any acknowledgements for the queued message.
        exchangeUntil([&] { return initiatorWire->deliverTo(*receiverWire, rtc::byte{SCTP_SHUTDOWN}); },
            "SCTP peer did not send SHUTDOWN");
    }
    require(receiver->state() == State::Connected, "SCTP has yet to notify the transport of the close");
    bool refused = false;
    try {
        receiver->send(rtc::make_message(1));
    } catch (const std::runtime_error &) {
        refused = true;
    }
    require(refused, "remote SHUTDOWN must refuse a new send");
    require(receiver->closeReason() == CloseReason::RemoteShutdown,
        "refused send must report remote shutdown before the close notification");

    if (completeHandshakeBeforeSend)
        releaseReceive.set_value();

    exchangeUntil([&] {
        exchange();
        return receiver->state() == State::Disconnected;
    }, "SCTP shutdown did not complete");
    require(receiver->closeReason() == CloseReason::RemoteShutdown,
        "completed shutdown must report the same close reason");
    receiver->onRecv(nullptr);
}

int main() {
    checkDisconnectedSend();
    checkSendDuringRemoteShutdown(false);
    checkSendDuringRemoteShutdown(true);
    require(juice_mux_listen("127.0.0.1", port, ignore, nullptr) == 0, "own endpoint");
    {
        auto [pc, dc] = peer("oldCloseUfrag");
        BlockTeardown blocked;
        require(rtcDeleteDataChannel(dc) == 0, "delete old channel");
        require(rtcDeletePeerConnection(pc) == 0, "legacy delete returned");
        require(agents() == 1, "reproduce: legacy delete returns with a native agent still alive");
        std::cout << "reproduction PASS legacyDeleteReturned=true remainingIceAgents=1" << std::endl;
    }
    require(agents() == 0, "legacy teardown eventually releases agent");
    auto [pc, dc] = peer("awaitCloseUfrag");
    {
        BlockTeardown blocked;
        require(rtcClosePeerConnectionAndWait(pc, 20) == RTC_ERR_NOT_AVAIL, "bounded wait reports timeout, not cleanup success");
        require(agents() == 1, "capacity must remain reserved during timeout");
    }
    require(rtcClosePeerConnectionAndWait(pc, 5000) == 0, "await exact peer teardown");
    require(agents() == 0, "wait succeeds only after agent release");
    require(rtcDeleteDataChannel(dc) == 0, "delete channel");
    require(rtcDeletePeerConnection(pc) == 0, "delete awaited peer");
    {
        rtc::Configuration config;
        config.bindAddress = "127.0.0.1"; config.enableIceUdpMux = true;
        config.portRangeBegin = port; config.portRangeEnd = port;
        auto retainedPeer = std::make_shared<rtc::impl::PeerConnection>(config);
        auto retainedIce = retainedPeer->initIceTransport();
        retainedIce->gatherLocalCandidates("0");
        require(agents() == 1, "held ICE reference owns agent");
        retainedPeer->remoteClose();
        rtc::impl::TearDownProcessor::Instance().join();
        require(agents() == 1, "teardown task finished but external transport reference remains");
        require(!retainedPeer->closeAndWait(20ms), "completion must not precede final ICE transport destruction");
        retainedIce.reset();
        require(retainedPeer->closeAndWait(5s), "last transport destruction completes teardown");
        require(agents() == 0, "no agent after last reference release");
        std::cout << "retained-reference PASS waitTimesOutUntilFinalDestruction=true" << std::endl;
    }
    {
        auto [asyncPeer, channel] = peer("asyncCloseUfrag");
        std::promise<void> completed;
        auto result = completed.get_future();
        {
            BlockTeardown blocked;
            require(rtcClosePeerConnectionAsync(asyncPeer, closed, &completed) == 0, "async close returns while teardown is blocked");
            require(result.wait_for(20ms) == std::future_status::timeout, "async completion waits for destruction");
            require(agents() == 1, "async close retains capacity until destruction");
        }
        require(result.wait_for(5s) == std::future_status::ready, "async callback completes without a waiting worker");
        require(rtcDeleteDataChannel(channel) == 0, "delete async channel handle");
    }
    require(juice_mux_listen("127.0.0.1", port, nullptr, nullptr) == 0, "release endpoint");
    std::cout << "remedy PASS completedTeardown=true remainingIceAgents=0" << std::endl;
}
