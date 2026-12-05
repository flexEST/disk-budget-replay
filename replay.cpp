#include <charconv>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <limits>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using Bytes = std::uint64_t;

Bytes number(std::string_view s, bool units = false) {
    Bytes scale = 1;
    if (units) {
        for (auto [suffix, unit] : {std::pair<std::string_view, Bytes>{"KiB", 1024},
                                  {"MiB", 1024 * 1024}, {"GiB", 1024ull * 1024 * 1024}}) {
            if (s.size() >= suffix.size() && s.substr(s.size() - suffix.size()) == suffix) {
                s.remove_suffix(suffix.size());
                scale = unit;
                break;
            }
        }
    }
    if (s.empty()) throw std::runtime_error("expected unsigned integer");
    Bytes value = 0;
    auto result = std::from_chars(s.data(), s.data() + s.size(), value);
    if (result.ec != std::errc{} || result.ptr != s.data() + s.size() ||
        value > std::numeric_limits<Bytes>::max() / scale)
        throw std::runtime_error("invalid or overflowing number: " + std::string(s));
    return value * scale;
}

struct Event {
    Bytes ms, size;
    std::size_t line;
    std::string step, op, id;
    bool cache;
};

bool token(const std::string& s) {
    if (s.empty()) return false;
    for (unsigned char c : s) {
        if (!(c >= 'a' && c <= 'z') && !(c >= 'A' && c <= 'Z') &&
            !(c >= '0' && c <= '9') && std::string_view("-_./:").find(c) == std::string_view::npos)
            return false;
    }
    return true;
}

std::vector<Event> read(std::istream& input) {
    std::vector<Event> events;
    std::string line;
    std::size_t line_number = 0;
    while (std::getline(input, line)) {
        ++line_number;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty() || line[0] == '#') continue;
        try {
            std::vector<std::string> fields;
            std::size_t first = 0;
            while (true) {
                auto tab = line.find('\t', first);
                fields.push_back(line.substr(first, tab == std::string::npos ? tab : tab - first));
                if (tab == std::string::npos) break;
                first = tab + 1;
            }
            if (fields.size() != 6)
                throw std::runtime_error("expected six tab-separated fields");
            const auto &ms = fields[0], &step = fields[1], &op = fields[2],
                       &id = fields[3], &bytes = fields[4], &policy = fields[5];
            if (!token(step) || !token(id)) throw std::runtime_error("invalid step or artifact ID");
            const Bytes t = number(ms);
            if (!events.empty() && t < events.back().ms)
                throw std::runtime_error("timestamps must be nondecreasing");
            if (op == "alloc") {
                if (policy != "keep" && policy != "cache")
                    throw std::runtime_error("allocation policy must be keep or cache");
                events.push_back({t, number(bytes, true), line_number, step, op, id, policy == "cache"});
            } else {
                if ((op != "free" && op != "use") || !bytes.empty() || !policy.empty())
                    throw std::runtime_error("expected alloc, or free/use with two empty fields");
                events.push_back({t, 0, line_number, step, op, id, false});
            }
        } catch (const std::runtime_error& error) {
            throw std::runtime_error("line " + std::to_string(line_number) + ": " + error.what());
        }
    }
    if (input.bad()) throw std::runtime_error("error reading trace");
    if (events.empty()) throw std::runtime_error("trace contains no events");
    return events;
}

struct Point {
    Bytes ms, used;
    std::string step;
};

struct Scenario {
    std::string name, cleanup;
    Bytes capacity, cleanup_bytes = 0, final_bytes = 0;
    Point peak;
    std::optional<Point> over;
    std::optional<Event> broken_use;
    std::vector<std::string> evicted;
};

struct Allocation {
    Bytes bytes;
    bool cache;
    bool evicted;
};

Scenario simulate(const std::vector<Event>& events, const std::string& label,
                  Bytes capacity, Bytes initial, const std::string& cleanup = {}) {
    std::map<std::string, Allocation> live;
    Scenario report{};
    report.name = label;
    report.cleanup = cleanup;
    report.capacity = capacity;
    report.peak = {0, initial, "initial"};
    Bytes used = initial;
    if (used > capacity) report.over = report.peak;
    bool applied = false;
    for (const auto& e : events) {
        auto error = [&](const std::string& why) {
            throw std::runtime_error("line " + std::to_string(e.line) + ": " + why + " (" + e.id + ")");
        };
        if (!applied && !cleanup.empty() && cleanup == e.step) {
            applied = true;
            for (auto& [id, item] : live) {
                if (!item.cache) continue;
                used -= item.bytes;
                report.cleanup_bytes += item.bytes;
                report.evicted.push_back(id);
                item.evicted = true;
            }
        }
        auto it = live.find(e.id);
        if (e.op == "alloc") {
            if (it != live.end()) error("allocation already live");
            if (e.size > std::numeric_limits<Bytes>::max() - used) error("live bytes overflow");
            used += e.size;
            live.emplace(e.id, Allocation{e.size, e.cache, false});
        } else {
            if (it == live.end()) error(e.op + " before allocation or after free");
            if (e.op == "free") {
                if (!it->second.evicted) used -= it->second.bytes;
                live.erase(it);
            } else if (it->second.evicted && !report.broken_use) {
                report.broken_use = e;
            }
        }
        if (used > report.peak.used) report.peak = {e.ms, used, e.step};
        if (!report.over && used > capacity) report.over = Point{e.ms, used, e.step};
    }
    if (!applied && !cleanup.empty()) throw std::runtime_error("cleanup step does not occur: " + cleanup);
    report.final_bytes = used;
    return report;
}

std::string quoted(const std::string& value) {
    // Values are fixed labels or restricted ASCII tokens (see token()).
    return "\"" + value + "\"";
}

std::string point_json(const Point& p) {
    return "{\"step\":" + quoted(p.step) + ",\"time_ms\":" + std::to_string(p.ms) +
        ",\"used_bytes\":" + std::to_string(p.used) + "}";
}

void print_json(const Scenario& s) {
    std::cout << "{\"scenario\":" << quoted(s.name)
              << ",\"capacity_bytes\":" << s.capacity << ",\"peak\":" << point_json(s.peak)
              << ",\"final_bytes\":" << s.final_bytes
              << ",\"first_over_budget\":" << (s.over ? point_json(*s.over) : "null")
              << ",\"cleanup_before\":" << (s.cleanup.empty() ? "null" : quoted(s.cleanup))
              << ",\"evicted_bytes\":" << s.cleanup_bytes << ",\"evicted\":[";
    bool first = true;
    for (const auto& id : s.evicted) {
        if (!first) std::cout << ',';
        std::cout << quoted(id);
        first = false;
    }
    std::cout << "],\"first_broken_use\":";
    if (s.broken_use) {
        const auto& e = *s.broken_use;
        std::cout << "{\"id\":" << quoted(e.id) << ",\"step\":" << quoted(e.step)
                  << ",\"time_ms\":" << e.ms << '}';
    } else {
        std::cout << "null";
    }
    std::cout << '}';
}

void print_text(const Scenario& s) {
    std::cout << s.name << ": peak " << s.peak.used << " / " << s.capacity << " B at "
              << s.peak.step << " (" << s.peak.ms << " ms), final " << s.final_bytes << " B\n";
    if (s.over)
        std::cout << "  First over: " << s.over->step << " (" << s.over->ms << " ms), "
                  << (s.over->used - s.capacity) << " B over\n";
    else std::cout << "  Within budget\n";
    if (!s.cleanup.empty())
        std::cout << "  Evicted " << s.evicted.size() << " trace cache IDs ("
                  << s.cleanup_bytes << " B) before " << s.cleanup << '\n';
    if (s.broken_use)
        std::cout << "  INVALID scenario: " << s.broken_use->step << " still needs evicted "
                  << s.broken_use->id << '\n';
}

void usage(std::ostream& out) {
    out << "Usage: disk-replay --capacity SIZE [--initial-used SIZE] [--try-capacity SIZE]\n"
           "                   [--cleanup-before STEP] [--json] [--fail-on-over] TRACE\n";
}

int main(int argc, char** argv) {
    try {
        std::optional<Bytes> capacity, alternate;
        Bytes initial = 0;
        std::string path, cleanup;
        bool json = false, fail_on_over = false;
        for (int i = 1; i < argc; ++i) {
            std::string option = argv[i];
            auto next = [&]() -> std::string {
                if (++i >= argc) throw std::runtime_error("missing value for " + option);
                return argv[i];
            };
            if (option == "--help" || option == "-h") { usage(std::cout); return 0; }
            if (option == "--capacity") capacity = number(next(), true);
            else if (option == "--initial-used") initial = number(next(), true);
            else if (option == "--try-capacity") alternate = number(next(), true);
            else if (option == "--cleanup-before") {
                cleanup = next();
                if (!token(cleanup)) throw std::runtime_error("invalid cleanup step");
            } else if (option == "--json") json = true;
            else if (option == "--fail-on-over") fail_on_over = true;
            else if ((option == "-" || (option.size() && option[0] != '-')) && path.empty()) path = option;
            else throw std::runtime_error("unexpected argument: " + option);
        }
        if (!capacity || path.empty()) throw std::runtime_error("--capacity and TRACE are required");
        std::vector<Event> events;
        if (path == "-") events = read(std::cin);
        else {
            std::ifstream input(path);
            if (!input) throw std::runtime_error("cannot open trace: " + path);
            events = read(input);
        }
        std::vector<Scenario> results{simulate(events, "baseline", *capacity, initial)};
        if (alternate) results.push_back(simulate(events, "capacity-only", *alternate, initial));
        if (!cleanup.empty()) {
            results.push_back(simulate(events, "cleanup-only", *capacity, initial, cleanup));
            if (alternate) results.push_back(simulate(events, "capacity-and-cleanup", *alternate, initial, cleanup));
        }
        if (json) {
            std::cout << '[';
            for (std::size_t i = 0; i < results.size(); ++i) {
                if (i) std::cout << ',';
                print_json(results[i]);
            }
            std::cout << "]\n";
        } else for (const auto& result : results) print_text(result);
        return fail_on_over && results.front().over ? 1 : 0;
    } catch (const std::runtime_error& error) {
        std::cerr << "disk-replay: " << error.what() << '\n';
        return 2;
    }
}
