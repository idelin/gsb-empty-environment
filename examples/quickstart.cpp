#include "microdag/scheduler.hpp"

#include <cstdio>

int main() {
    microdag::Scheduler scheduler(microdag::SchedulerOptions{4});

    const microdag::TaskHandle first = scheduler.submit([] {
        std::puts("first task");
    });

    scheduler.submit(
        [](microdag::TaskContext& context) {
            context.spawn([] {
                std::puts("runtime-spawned child");
            });
            std::puts("dependent task");
        },
        {first});

    scheduler.drain();
    scheduler.shutdown();
    return 0;
}
