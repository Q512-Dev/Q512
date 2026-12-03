#include "consensus/genesis.hpp"
#include "consensus/pow.hpp"

#include <randomx.h>
#include <sched.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cctype>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <map>
#include <set>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {

using Clock = std::chrono::steady_clock;
constexpr auto SAMPLE_DURATION = std::chrono::seconds(2);

std::uint64_t Milliseconds(Clock::duration duration)
{
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(duration).count());
}

std::size_t ResidentKiB()
{
    std::ifstream statm("/proc/self/statm");
    std::size_t pages = 0;
    std::size_t resident = 0;
    if (!(statm >> pages >> resident)) {
        return 0;
    }
    const long page_size = sysconf(_SC_PAGESIZE);
    return page_size > 0
        ? resident * static_cast<std::size_t>(page_size) / 1024
        : 0;
}

std::vector<unsigned int> AllowedCpus()
{
    cpu_set_t affinity;
    CPU_ZERO(&affinity);
    std::vector<unsigned int> cpus;
    if (sched_getaffinity(0, sizeof(affinity), &affinity) != 0) {
        return cpus;
    }
    for (unsigned int cpu = 0; cpu < CPU_SETSIZE; ++cpu) {
        if (CPU_ISSET(cpu, &affinity)) {
            cpus.push_back(cpu);
        }
    }
    return cpus;
}

std::string CpuList(const std::vector<unsigned int>& cpus)
{
    std::string result;
    for (std::size_t i = 0; i < cpus.size(); ++i) {
        if (i != 0) {
            result += ',';
        }
        result += std::to_string(cpus[i]);
    }
    return result;
}

std::size_t PhysicalCores(const std::vector<unsigned int>& cpus)
{
    std::set<std::pair<int, int>> cores;
    for (const unsigned int cpu : cpus) {
        const std::filesystem::path topology =
            std::filesystem::path("/sys/devices/system/cpu") /
            ("cpu" + std::to_string(cpu)) / "topology";
        std::ifstream core_file(topology / "core_id");
        std::ifstream package_file(topology / "physical_package_id");
        int core = -1;
        int package = -1;
        if (core_file >> core && package_file >> package) {
            cores.emplace(package, core);
        }
    }
    return cores.size();
}

using CoreKey = std::pair<int, int>;
using CoreGroups = std::map<CoreKey, std::vector<unsigned int>>;

CoreGroups PhysicalCoreGroups(const std::vector<unsigned int>& cpus)
{
    CoreGroups groups;
    for (const unsigned int cpu : cpus) {
        const std::filesystem::path topology =
            std::filesystem::path("/sys/devices/system/cpu") /
            ("cpu" + std::to_string(cpu)) / "topology";
        std::ifstream core_file(topology / "core_id");
        std::ifstream package_file(topology / "physical_package_id");
        int core = -1;
        int package = -1;
        if (core_file >> core && package_file >> package) {
            groups[{package, core}].push_back(cpu);
        }
    }
    return groups;
}

std::string CoreMapping(const CoreGroups& groups)
{
    std::string result;
    for (const auto& [core, cpus] : groups) {
        if (!result.empty()) {
            result += ';';
        }
        result += "package" + std::to_string(core.first) +
            ":core" + std::to_string(core.second) + '=' + CpuList(cpus);
    }
    return result;
}

std::size_t NumaNodes()
{
    std::error_code error;
    std::size_t nodes = 0;
    const std::filesystem::path root("/sys/devices/system/node");
    for (std::filesystem::directory_iterator it(root, error), end;
         !error && it != end;
         it.increment(error)) {
        const std::string name = it->path().filename().string();
        if (name.size() > 4 && name.rfind("node", 0) == 0 &&
            std::all_of(name.begin() + 4, name.end(), [](unsigned char c) {
                return std::isdigit(c) != 0;
            })) {
            ++nodes;
        }
    }
    return nodes;
}

std::string FlagNames(randomx_flags flags)
{
    struct NamedFlag {
        randomx_flags flag;
        const char* name;
    };
    const NamedFlag known[] = {
        {RANDOMX_FLAG_LARGE_PAGES, "large-pages"},
        {RANDOMX_FLAG_HARD_AES, "hard-aes"},
        {RANDOMX_FLAG_FULL_MEM, "full-mem"},
        {RANDOMX_FLAG_JIT, "jit"},
        {RANDOMX_FLAG_SECURE, "secure"},
        {RANDOMX_FLAG_ARGON2_SSSE3, "argon2-ssse3"},
        {RANDOMX_FLAG_ARGON2_AVX2, "argon2-avx2"},
        {RANDOMX_FLAG_V2, "v2"}
    };
    std::string result;
    for (const NamedFlag& item : known) {
        if ((flags & item.flag) == 0) {
            continue;
        }
        if (!result.empty()) {
            result += ',';
        }
        result += item.name;
    }
    return result.empty() ? "default" : result;
}

struct Sample
{
    std::size_t threads{0};
    std::uint64_t hashes{0};
    double seconds{0};
    double hashes_per_second{0};
    std::uint64_t worker_initialization_ms{0};
    std::uint64_t shutdown_ms{0};
    std::size_t rss_kib{0};
};

Sample Measure(
    q512::RandomXMiningContext& context,
    std::size_t thread_count,
    const q512::BlockHeader& seed,
    const std::vector<unsigned int>* pinned_cpus = nullptr)
{
    if (pinned_cpus != nullptr && pinned_cpus->size() != thread_count) {
        throw std::runtime_error("pinned CPU count does not match workers");
    }
    const auto worker_started = Clock::now();
    std::vector<std::unique_ptr<q512::RandomXMiningWorker>> workers;
    workers.reserve(thread_count);
    for (std::size_t i = 0; i < thread_count; ++i) {
        std::unique_ptr<q512::RandomXMiningWorker> worker;
        if (!context.CreateWorker(worker)) {
            throw std::runtime_error("RandomX worker initialization failed");
        }
        q512::Hash256 warmup{};
        q512::BlockHeader header = seed;
        header.nonce = i;
        if (!worker->Hash(header, warmup)) {
            throw std::runtime_error("RandomX worker warmup failed");
        }
        workers.push_back(std::move(worker));
    }
    const auto worker_finished = Clock::now();

    std::atomic<bool> start{false};
    std::atomic<bool> stop{false};
    std::atomic<bool> affinity_failed{false};
    std::atomic<std::size_t> ready{0};
    std::vector<std::uint64_t> counts(thread_count, 0);
    std::vector<std::thread> threads;
    threads.reserve(thread_count);
    for (std::size_t i = 0; i < thread_count; ++i) {
        threads.emplace_back([&, i] {
            if (pinned_cpus != nullptr) {
                cpu_set_t affinity;
                CPU_ZERO(&affinity);
                CPU_SET((*pinned_cpus)[i], &affinity);
                if (sched_setaffinity(0, sizeof(affinity), &affinity) != 0) {
                    affinity_failed.store(true, std::memory_order_relaxed);
                }
            }
            ready.fetch_add(1, std::memory_order_release);
            while (!start.load(std::memory_order_acquire)) {
                std::this_thread::yield();
            }
            q512::BlockHeader header = seed;
            std::uint64_t nonce = i;
            std::uint64_t count = 0;
            while (!stop.load(std::memory_order_relaxed)) {
                header.nonce = nonce;
                q512::Hash256 hash{};
                if (!workers[i]->Hash(header, hash)) {
                    stop.store(true, std::memory_order_relaxed);
                    break;
                }
                nonce += thread_count;
                ++count;
            }
            counts[i] = count;
        });
    }

    while (ready.load(std::memory_order_acquire) != thread_count) {
        std::this_thread::yield();
    }
    const auto hashing_started = Clock::now();
    start.store(true, std::memory_order_release);
    std::this_thread::sleep_for(SAMPLE_DURATION);
    const auto shutdown_started = Clock::now();
    stop.store(true, std::memory_order_relaxed);
    for (std::thread& thread : threads) {
        thread.join();
    }
    const auto hashing_finished = Clock::now();
    if (affinity_failed.load(std::memory_order_relaxed)) {
        throw std::runtime_error("worker CPU affinity failed");
    }
    const std::size_t rss = ResidentKiB();
    workers.clear();
    threads.clear();
    const auto shutdown_finished = Clock::now();

    std::uint64_t hashes = 0;
    for (const std::uint64_t count : counts) {
        hashes += count;
    }
    const double seconds =
        std::chrono::duration<double>(hashing_finished - hashing_started).count();
    return {
        thread_count,
        hashes,
        seconds,
        hashes / seconds,
        Milliseconds(worker_finished - worker_started),
        Milliseconds(shutdown_finished - shutdown_started),
        rss};
}

Sample MedianSample(std::vector<Sample> samples)
{
    std::sort(samples.begin(), samples.end(),
        [](const Sample& left, const Sample& right) {
            return left.hashes_per_second < right.hashes_per_second;
        });
    return samples[samples.size() / 2];
}

} // namespace

int main()
{
    try {
        const std::vector<unsigned int> allowed_cpus = AllowedCpus();
        const CoreGroups core_groups = PhysicalCoreGroups(allowed_cpus);
        std::vector<unsigned int> physical_core_cpus;
        for (const auto& [unused, siblings] : core_groups) {
            (void)unused;
            if (!siblings.empty()) {
                physical_core_cpus.push_back(siblings.front());
            }
        }
        const std::size_t available = allowed_cpus.empty()
            ? std::max(1U, std::thread::hardware_concurrency())
            : allowed_cpus.size();
        std::vector<std::size_t> thread_counts;
        for (const std::size_t requested : {1U, 2U, 4U, 8U}) {
            if (requested <= available) {
                thread_counts.push_back(requested);
            }
        }
        thread_counts.push_back(available);
        std::sort(thread_counts.begin(), thread_counts.end());
        thread_counts.erase(
            std::unique(thread_counts.begin(), thread_counts.end()),
            thread_counts.end());

        const randomx_flags recommended = randomx_get_flags();
        const randomx_flags effective = static_cast<randomx_flags>(
            recommended & static_cast<randomx_flags>(
                ~static_cast<int>(RANDOMX_FLAG_FULL_MEM)));
        std::cout << "logical_cpus=" << sysconf(_SC_NPROCESSORS_ONLN)
                  << " affinity_cpus=" << available
                  << " affinity_list=" << CpuList(allowed_cpus)
                  << " physical_cores=" << PhysicalCores(allowed_cpus)
                  << " numa_nodes=" << NumaNodes()
                  << " core_siblings=" << CoreMapping(core_groups) << '\n'
                  << "randomx_recommended_flags="
                  << static_cast<unsigned int>(recommended)
                  << " (" << FlagNames(recommended) << ")\n"
                  << "randomx_effective_flags="
                  << static_cast<unsigned int>(effective)
                  << " (" << FlagNames(effective) << ")\n";

        const std::size_t rss_before = ResidentKiB();
        const auto initialization_started = Clock::now();
        auto context = std::make_unique<q512::RandomXMiningContext>();
        if (!context->Initialize()) {
            std::cerr << "RandomX context initialization failed\n";
            return 1;
        }
        const auto initialization_finished = Clock::now();
        const std::size_t rss_initialized = ResidentKiB();

        const q512::BlockHeader seed =
            q512::BuildGenesisBlock(q512::MainnetParams()).header;
        std::vector<Sample> samples;
        for (const std::size_t threads : thread_counts) {
            samples.push_back(Measure(*context, threads, seed));
        }

        std::vector<Sample> unpinned_eight;
        std::vector<Sample> pinned_eight;
        if (available >= 8 && physical_core_cpus.size() >= 8) {
            physical_core_cpus.resize(8);
            for (unsigned int repetition = 0; repetition < 3; ++repetition) {
                unpinned_eight.push_back(Measure(*context, 8, seed));
                pinned_eight.push_back(Measure(
                    *context, 8, seed, &physical_core_cpus));
            }
        }

        const auto context_shutdown_started = Clock::now();
        context.reset();
        const auto context_shutdown_finished = Clock::now();
        const std::size_t rss_shutdown = ResidentKiB();

        const double baseline = samples.front().hashes_per_second;
        std::cout << "context_init_ms="
                  << Milliseconds(initialization_finished - initialization_started)
                  << " rss_before_kib=" << rss_before
                  << " rss_initialized_kib=" << rss_initialized << '\n';
        for (const Sample& sample : samples) {
            const double efficiency = baseline > 0
                ? sample.hashes_per_second /
                    (baseline * static_cast<double>(sample.threads))
                : 0;
            std::cout << "threads=" << sample.threads
                      << " hashes=" << sample.hashes
                      << " seconds=" << sample.seconds
                      << " hashes_per_second=" << sample.hashes_per_second
                      << " scaling_efficiency=" << efficiency
                      << " worker_init_ms=" << sample.worker_initialization_ms
                      << " worker_shutdown_ms=" << sample.shutdown_ms
                      << " rss_kib=" << sample.rss_kib << '\n';
        }
        if (!unpinned_eight.empty()) {
            for (std::size_t i = 0; i < unpinned_eight.size(); ++i) {
                const Sample& unpinned = unpinned_eight[i];
                const Sample& pinned = pinned_eight[i];
                std::cout << "affinity_comparison_run=" << i + 1
                          << " unpinned_hps=" << unpinned.hashes_per_second
                          << " unpinned_rss_kib=" << unpinned.rss_kib
                          << " unpinned_worker_init_ms="
                          << unpinned.worker_initialization_ms
                          << " unpinned_shutdown_ms=" << unpinned.shutdown_ms
                          << " pinned_hps=" << pinned.hashes_per_second
                          << " pinned_rss_kib=" << pinned.rss_kib
                          << " pinned_worker_init_ms="
                          << pinned.worker_initialization_ms
                          << " pinned_shutdown_ms=" << pinned.shutdown_ms
                          << " pinned_cpus=" << CpuList(physical_core_cpus)
                          << '\n';
            }
            const Sample unpinned = MedianSample(unpinned_eight);
            const Sample pinned = MedianSample(pinned_eight);
            const double difference =
                pinned.hashes_per_second - unpinned.hashes_per_second;
            const double percentage = unpinned.hashes_per_second > 0
                ? 100.0 * difference / unpinned.hashes_per_second
                : 0;
            std::cout << "affinity_comparison_median"
                      << " unpinned_hps=" << unpinned.hashes_per_second
                      << " pinned_hps=" << pinned.hashes_per_second
                      << " difference_hps=" << difference
                      << " difference_percent=" << percentage
                      << " unpinned_rss_kib=" << unpinned.rss_kib
                      << " pinned_rss_kib=" << pinned.rss_kib
                      << " unpinned_worker_init_ms="
                      << unpinned.worker_initialization_ms
                      << " pinned_worker_init_ms="
                      << pinned.worker_initialization_ms
                      << " unpinned_shutdown_ms=" << unpinned.shutdown_ms
                      << " pinned_shutdown_ms=" << pinned.shutdown_ms
                      << " pinned_cpus=" << CpuList(physical_core_cpus)
                      << '\n';
        }
        std::cout << "context_shutdown_ms="
                  << Milliseconds(context_shutdown_finished -
                      context_shutdown_started)
                  << " rss_after_shutdown_kib=" << rss_shutdown << '\n';
        return 0;
    }
    catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
