#include "drivers/virtio/net_events.hpp"

#include <cassert>

namespace
{
os::drivers::net_detail::NetworkEvents events;
bool driven{};
unsigned posts{};
} // namespace

namespace ok::interrupt
{
void drive_events(EventSource source)
{
    assert(source == EventSource::network && !events.bound());
    events.post(); // A shared-line IRQ inside the publication window.
    driven = true;
}

void post_event(EventSource source)
{
    assert(source == EventSource::network && driven && events.bound());
    ++posts;
}
} // namespace ok::interrupt

int main()
{
    events.post();
    assert(posts == 0);
    events.publish();
    assert(posts == 1);
    events.post();
    assert(posts == 2);
    events.clear();
    events.post();
    assert(!events.bound() && posts == 2);
}
