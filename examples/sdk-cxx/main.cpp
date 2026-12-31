#include <atomic>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <locale>
#include <stdexcept>
#include <string>
#include <thread>

namespace
{
std::atomic<std::uint64_t> completed{};
const std::string greeting = "Hosted C++";

struct Worker
{
    std::string name = "worker";

    ~Worker()
    {
        ++completed;
    }
};

thread_local Worker local;

void run()
{
    if (local.name != "worker")
    {
        std::terminate();
    }
    local.name = "done";
}

bool exceptions()
{
    try
    {
        throw std::runtime_error(greeting);
    }
    catch (const std::exception& error)
    {
        return dynamic_cast<const std::runtime_error*>(&error) && error.what() == greeting;
    }
}
}

int main()
{
    local.name = "main";
    std::thread first(run);
    std::thread second(run);
    first.join();
    second.join();

    const std::locale classic("C");
    std::cout.imbue(classic);
    const std::filesystem::path path("/usr/../bin");
    if (!exceptions() || greeting != "Hosted C++" || completed != 2 || local.name != "main" ||
        classic.name() != "C" || path.lexically_normal() != "/bin" || !std::filesystem::is_directory("/"))
    {
        return 1;
    }
    std::cout << greeting << " passed" << std::endl;
}
