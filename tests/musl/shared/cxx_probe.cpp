// A C++ application on hosted libstdc++ over dynamic musl: exceptions across
// frames (with a destructor run during unwinding), iostream and string
// streams, std::thread with a mutex, condition variable and futures,
// containers, std::function and static-initialization order.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <functional>
#include <future>
#include <iostream>
#include <map>
#include <memory>
#include <mutex>
#include <numeric>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace
{
int constructed_globals;

struct Global
{
    Global()
    {
        ++constructed_globals;
    }
};

Global global_object;

[[noreturn]] void fail(const char* check)
{
    std::cout << "OK_SHARED_MUSL_FAIL program=cxx-probe check=" << check << std::endl;
    std::_Exit(1);
}

struct Guard
{
    int& count;

    ~Guard()
    {
        ++count;
    }
};

int thrower(int depth, int& destroyed)
{
    Guard guard{destroyed};
    if (depth == 0)
    {
        throw std::runtime_error("depth reached");
    }
    return thrower(depth - 1, destroyed) + 1;
}

bool exceptions()
{
    int destroyed = 0;
    try
    {
        thrower(5, destroyed);
    }
    catch (const std::runtime_error& error)
    {
        if (std::string(error.what()) != "depth reached" || destroyed != 6)
        {
            return false;
        }
    }
    try
    {
        std::vector<int> values(3);
        (void)values.at(10);
        return false;
    }
    catch (const std::out_of_range&)
    {
    }
    try
    {
        throw 42;
    }
    catch (int value)
    {
        return value == 42;
    }
    return false;
}

bool streams()
{
    std::ostringstream out;
    out << "pi=" << 3.25 << " hex=" << std::hex << 255 << std::dec << ' ' << std::string(3, 'x');
    std::istringstream in("17 25 9");
    int a = 0, b = 0, c = 0;
    in >> a >> b >> c;
    std::map<std::string, int> counts{{"a", 1}, {"b", 2}};
    return out.str() == "pi=3.25 hex=ff xxx" && a + b + c == 51 && counts.at("b") == 2;
}

bool threads()
{
    std::mutex lock;
    std::condition_variable ready;
    std::atomic<int> sum{0};
    int arrived = 0;
    std::vector<std::thread> workers;
    for (int i = 1; i <= 4; ++i)
    {
        workers.emplace_back(
            [&, i]
            {
                sum += i * 10;
                std::lock_guard<std::mutex> hold(lock);
                ++arrived;
                ready.notify_one();
            }
        );
    }
    {
        std::unique_lock<std::mutex> hold(lock);
        if (!ready.wait_for(hold, std::chrono::seconds(20), [&] { return arrived == 4; }))
        {
            return false;
        }
    }
    for (auto& worker : workers)
    {
        worker.join();
    }
    auto future = std::async(
        std::launch::async,
        []
        {
            std::vector<int> values(1000);
            std::iota(values.begin(), values.end(), 1);
            return std::accumulate(values.begin(), values.end(), 0);
        }
    );
    std::promise<std::string> promise;
    std::thread producer(
        [&]
        {
            try
            {
                throw std::logic_error("from a thread");
            }
            catch (...)
            {
                promise.set_exception(std::current_exception());
            }
        }
    );
    bool rethrown = false;
    try
    {
        promise.get_future().get();
    }
    catch (const std::logic_error& error)
    {
        rethrown = std::string(error.what()) == "from a thread";
    }
    producer.join();
    return sum == 100 && future.get() == 500500 && rethrown;
}
} // namespace

int main()
{
    if (constructed_globals != 1)
    {
        fail("static-init");
    }
    if (!exceptions())
    {
        fail("exceptions");
    }
    if (!streams())
    {
        fail("iostream");
    }
    if (!threads())
    {
        fail("threads");
    }
    std::function<int(int)> twice = [](int x) { return x * 2; };
    auto owned = std::make_unique<std::vector<int>>(std::initializer_list<int>{3, 1, 2});
    std::sort(owned->begin(), owned->end());
    if (twice(21) != 42 || (*owned)[0] != 1)
    {
        fail("library");
    }
    std::cout << "OK_SHARED_MUSL_CXX exceptions=pass iostream=pass threads=pass futures=pass library=pass" << std::endl;
    return 0;
}
