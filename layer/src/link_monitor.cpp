#include "depthxr/link_monitor.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>

// The LINK row's logic (link_monitor.h); its sampler thread is link_sampler.cpp.

namespace depthxr {
namespace {

// The number that starts `text` ("232.0 Mbit/s" -> 232.0); nullopt when none does.
std::optional<double> LeadingNumber(std::string_view text) {
    std::size_t end = 0;
    while (end < text.size() && (std::isdigit(static_cast<unsigned char>(text[end])) || text[end] == '.')) {
        ++end;
    }
    if (!end) {
        return std::nullopt;
    }
    const std::string number(text.substr(0, end));
    char* parsed_end = nullptr;
    const double value = std::strtod(number.c_str(), &parsed_end);
    if (parsed_end != number.c_str() + number.size() || !std::isfinite(value)) {
        return std::nullopt;
    }
    return value;
}

// The number after `marker` in `line`.
std::optional<double> NumberAfter(std::string_view line, std::string_view marker) {
    const std::size_t at = line.find(marker);
    return at == std::string_view::npos ? std::nullopt : LeadingNumber(line.substr(at + marker.size()));
}

// The dotted address that starts `text`, up to a space, a colon or the end.
std::optional<std::uint32_t> LeadingIpv4(std::string_view text) {
    const std::size_t end = text.find_first_of(" :\t\r)");
    return ParseIpv4(text.substr(0, end));
}

std::string Fixed(double value, int decimals) {
    char buffer[32];
    std::snprintf(buffer, sizeof(buffer), "%.*f", decimals, value);
    return buffer;
}

// "2.2 ms" under ten, "18 ms" from there.
std::string Milliseconds(double ms) { return Fixed(ms, ms < 10.0 ? 1 : 0) + " ms"; }
std::string Mbps(double mbps) { return Fixed(mbps, 0) + " Mbps"; }
std::string Percent(double percent) { return Fixed(percent, percent < 10.0 ? 1 : 0) + "%"; }

constexpr const char* kDash = "--";
constexpr const char* kSeparator = " \xC2\xB7 "; // " · "

} // namespace

std::optional<std::uint32_t> ParseIpv4(std::string_view text) {
    std::uint32_t address = 0;
    int parts = 0;
    while (parts < 4) {
        std::size_t digits = 0;
        unsigned value = 0;
        while (digits < text.size() && digits < 4 && std::isdigit(static_cast<unsigned char>(text[digits]))) {
            value = value * 10 + static_cast<unsigned>(text[digits] - '0');
            ++digits;
        }
        if (!digits || digits > 3 || value > 255) {
            return std::nullopt;
        }
        address = address << 8 | value;
        text.remove_prefix(digits);
        if (++parts < 4) {
            if (text.empty() || text.front() != '.') {
                return std::nullopt;
            }
            text.remove_prefix(1);
        }
    }
    if (!text.empty()) {
        return std::nullopt;
    }
    return address;
}

std::string FormatIpv4(std::uint32_t address) {
    return std::to_string(address >> 24) + "." + std::to_string(address >> 16 & 255) + "." +
           std::to_string(address >> 8 & 255) + "." + std::to_string(address & 255);
}

void SteamLinkLog::Line(std::string_view line, LinkClock::time_point now, bool live) {
    if (line.find("Active Data Links:") != std::string_view::npos ||
        line.find("SVLRoot::Shutdown()") != std::string_view::npos) {
        Reset();
        return;
    }
    if (const std::size_t at = line.find("AddAndInitLinkTransfer "); at != std::string_view::npos) {
        if (const auto address = LeadingIpv4(line.substr(at + 23))) {
            if (std::find(state_.binds.begin(), state_.binds.end(), *address) == state_.binds.end()) {
                state_.binds.push_back(*address);
            }
        }
        return;
    }
    if (line.find("Link BW: Est ") != std::string_view::npos) {
        if (const auto estimate = NumberAfter(line, "Link BW: Est ")) {
            state_.estimate_mbps = estimate;
        }
        return;
    }
    if (line.find("Bad link event:") != std::string_view::npos) {
        // "d=11.2 ms 232.0 mbit/s -> 229.5 mbit/s, ping 2.2 ms": the new bitrate follows the arrow.
        if (const auto target = NumberAfter(line, "-> ")) {
            state_.target_mbps = target;
        }
        if (const auto ping = NumberAfter(line, "ping ")) {
            state_.steamvr_ping_ms = ping;
        }
        if (live) {
            spikes_.push_back(now);
        }
    }
}

std::size_t SteamLinkLog::Spikes(LinkClock::time_point now) {
    while (!spikes_.empty() && now - spikes_.front() > kLinkWindow) {
        spikes_.pop_front();
    }
    return spikes_.size();
}

void SteamLinkLog::Reset() {
    state_ = {};
    spikes_.clear();
}

void SteamLinkClients::Line(std::string_view line) {
    // "Client <id> (<name>) added standby direct connection 0x6a1 at <address>:<port>": a client Steam connected.
    if (const std::size_t at = line.find("] Client "); at != std::string_view::npos) {
        const std::string_view rest = line.substr(at + 9);
        const std::size_t id_end = rest.find(' ');
        const std::size_t address_at = rest.rfind(" at ");
        if (id_end != std::string_view::npos && rest.find(" added ") != std::string_view::npos &&
            address_at != std::string_view::npos) {
            if (const auto address = LeadingIpv4(rest.substr(address_at + 4))) {
                addresses_[*address] = {std::string(rest.substr(0, id_end)), ++next_, true};
            }
        }
        return;
    }
    constexpr std::string_view kClient = "message from client ";
    const std::size_t at = line.find(kClient);
    if (at == std::string_view::npos) {
        return;
    }
    const std::string_view rest = line.substr(at + kClient.size());
    const std::size_t id_end = rest.find(' ');
    if (id_end == std::string_view::npos) {
        return;
    }
    const std::string client(rest.substr(0, id_end));
    if (line.find("Received offline message") != std::string_view::npos) {
        // "Received offline message from client <id> at <address>:<port>": all its addresses go.
        std::erase_if(addresses_, [&](const auto& entry) { return entry.second.client == client; });
        return;
    }
    if (line.find("Received broadcast message") == std::string_view::npos) {
        return;
    }
    // "Received broadcast message from client <id> (<name>): <address>:<port>" (or "<id>:<port>" over USB).
    const std::size_t colon = rest.find("): ");
    if (colon == std::string_view::npos) {
        return;
    }
    if (const auto address = LeadingIpv4(rest.substr(colon + 3))) {
        Seen& seen = addresses_[*address];
        const bool connected = seen.client == client && seen.connected;
        seen = {client, ++next_, connected};
    }
}

std::optional<std::uint32_t> SteamLinkClients::AddressIn(std::uint32_t network, std::uint8_t prefix) const {
    const std::uint32_t mask = prefix == 0 ? 0u : prefix >= 32 ? ~0u : ~0u << (32 - prefix);
    std::optional<std::uint32_t> best;
    const Seen* best_seen = nullptr;
    for (const auto& [address, seen] : addresses_) {
        if ((address & mask) != (network & mask)) {
            continue;
        }
        // A client Steam connected to comes before one that only announced itself; then the most recent.
        if (!best_seen || std::pair(seen.connected, seen.order) > std::pair(best_seen->connected, best_seen->order)) {
            best = address;
            best_seen = &seen;
        }
    }
    return best;
}

void SteamLinkClients::Reset() {
    addresses_.clear();
    next_ = 0;
}

void LinkPingWindow::Add(LinkClock::time_point at, std::optional<double> round_trip_ms) {
    samples_.emplace_back(at, round_trip_ms);
}

LinkPingWindow::Stats LinkPingWindow::Take(LinkClock::time_point now) {
    while (!samples_.empty() && now - samples_.front().first > kLinkWindow) {
        samples_.pop_front();
    }
    Stats stats;
    stats.sent = samples_.size();
    double sum = 0.0, jitter_sum = 0.0;
    std::size_t replies = 0, steps = 0;
    std::optional<double> previous;
    for (const auto& [at, ms] : samples_) {
        if (!ms) {
            ++stats.lost;
            continue;
        }
        sum += *ms;
        ++replies;
        stats.worst_ms = std::max(stats.worst_ms.value_or(*ms), *ms);
        if (previous) {
            jitter_sum += std::abs(*ms - *previous);
            ++steps;
        }
        previous = ms;
    }
    if (replies) {
        stats.mean_ms = sum / static_cast<double>(replies);
    }
    if (steps) {
        stats.jitter_ms = jitter_sum / static_cast<double>(steps);
    }
    if (!samples_.empty()) {
        stats.last_ms = samples_.back().second;
    }
    return stats;
}

std::optional<double> LinkRateMbps(std::uint64_t before, std::uint64_t after, double seconds) {
    if (after < before || !(seconds > 0.0)) {
        return std::nullopt;
    }
    return static_cast<double>(after - before) * 8.0 / seconds / 1e6;
}

LinkKind ClassifyLinkAdapter(std::uint32_t if_type, std::string_view description) {
    std::string lower(description);
    std::transform(lower.begin(), lower.end(), lower.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    const auto has = [&](const char* word) { return lower.find(word) != std::string::npos; };
    if (has("ncm") || has("rndis") || has("remote ndis") || has("usb")) {
        return LinkKind::kUsb;
    }
    if (if_type == 71) {
        return LinkKind::kWifi;
    }
    if (if_type == 6) {
        return LinkKind::kEthernet;
    }
    return LinkKind::kUnknown;
}

const char* ToString(LinkKind kind) {
    switch (kind) {
    case LinkKind::kWifi:
        return "Wi-Fi";
    case LinkKind::kEthernet:
        return "Ethernet";
    case LinkKind::kUsb:
        return "USB";
    case LinkKind::kUnknown:
        break;
    }
    return "";
}

LinkOsdText DescribeLink(const LinkReading& reading, OsdLanguage language) {
    LinkOsdText text;
    text.ping = text.rate = text.loss = kDash;
    if (!reading.active) {
        text.ping_detail = OsdString(language, OsdText::LinkNone);
        text.compact = text.ping_detail;
        return text;
    }
    text.linked = true;
    text.kind = ToString(reading.kind);
    const auto& ping = reading.ping;
    if (!reading.headset) {
        text.ping_detail = OsdString(language, OsdText::LinkNoHeadset);
    } else if (ping.last_ms) {
        text.ping = Milliseconds(*ping.last_ms);
        text.ping_high = *ping.last_ms >= kLinkPingHighMs;
    }
    if (reading.headset && ping.mean_ms && ping.worst_ms) {
        text.ping_detail = OsdFormat(language, OsdText::LinkAvg, Fixed(*ping.mean_ms, *ping.mean_ms < 10.0 ? 1 : 0)) +
                           kSeparator +
                           OsdFormat(language, OsdText::LinkMax, Fixed(*ping.worst_ms, *ping.worst_ms < 10.0 ? 1 : 0));
    } else if (reading.headset && ping.sent) {
        text.ping_detail = OsdString(language, OsdText::LinkNoReply);
    }
    if (reading.send_mbps) {
        text.rate = Mbps(*reading.send_mbps);
    }
    std::vector<std::string> steamvr;
    if (reading.target_mbps) {
        steamvr.push_back(OsdFormat(language, OsdText::LinkTarget, Fixed(*reading.target_mbps, 0)));
    }
    if (reading.estimate_mbps) {
        steamvr.push_back(OsdFormat(language, OsdText::LinkEstimate, Fixed(*reading.estimate_mbps, 0)));
    }
    for (const auto& part : steamvr) {
        text.rate_detail += (text.rate_detail.empty() ? "" : kSeparator) + part;
    }
    if (reading.headset && ping.sent) {
        const double loss = ping.LossPercent();
        text.loss = OsdFormat(language, OsdText::LinkLost, Percent(loss));
        text.loss_high = loss >= kLinkLossHighPercent;
    }
    if (ping.jitter_ms) {
        const double jitter = *ping.jitter_ms;
        text.loss_detail = OsdFormat(language, OsdText::LinkJitter, Fixed(jitter, jitter < 10.0 ? 1 : 0));
    }
    text.spikes_high = reading.spikes >= kLinkSpikesHigh;
    text.loss_detail += (text.loss_detail.empty() ? "" : kSeparator) +
                        OsdFormat(language, OsdText::LinkSpikes,
                                  reading.spikes > 99 ? std::string("99+") : std::to_string(reading.spikes));
    text.compact = text.ping + "  /  " + text.rate + "  /  " + text.loss;
    return text;
}

} // namespace depthxr
