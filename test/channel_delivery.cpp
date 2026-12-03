#include "impl/channel.hpp"
#include "impl/queue.hpp"

#include <iostream>
#include <vector>

using namespace rtc;

class OrderedChannel : public impl::Channel {
public:
	OrderedChannel() {
		queue.push("first");
		queue.push("second");
	}

	optional<message_variant> receive() override {
		auto message = queue.pop();
		return message ? std::make_optional<message_variant>(std::move(*message)) : nullopt;
	}

	optional<message_variant> peek() override { return nullopt; }
	size_t availableAmount() const override { return queue.size(); }

private:
	impl::Queue<string> queue;
};

int main() {
	OrderedChannel channel;
	channel.triggerOpen();
	std::vector<string> received;
	channel.messageCallback = [&channel, &received](message_variant message) {
		received.push_back(std::get<string>(std::move(message)));
		if (received.back() == "first") {
			channel.flushPendingMessages();
			received.push_back("first callback returned");
		}
	};

	channel.flushPendingMessages();

	if (received != std::vector<string>{"first", "first callback returned", "second"}) {
		std::cerr << "A reentrant flush delivered a message before the first callback returned\n";
		return 1;
	}
}
