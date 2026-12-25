// Beside: what a thread-check build says and stops at when `body` runs on the main thread of a normal game in a city that it has not, the simulation
// thread asleep. Empty: it does not stop. In a child: before this process has a thread.
#pragma once

#include <csignal>
#include <string>

#include <sys/wait.h>
#include <unistd.h>

#include "platform/CityLock.h"

template <class Body>
std::string Beside(Body body) {
    int err[2];
    if (pipe(err) != 0) return "no pipe";
    const pid_t child = fork();
    if (child == 0) {
        dup2(err[1], 2);
        close(err[0]), close(err[1]);
        alarm(30);
        struct Idle final : platform::CityWorkerHooks {
            bool CanTick() override { return false; }
            double MsUntilTick() override { return 0; }
            std::uint32_t Tick(std::uint32_t) override { return 0; }
        } idle;
        platform::MarkMainThread();
        platform::CityStartWorker(platform::SimThreadMode::Normal, &idle);
        platform::citylock::GiveMain(platform::CityLockData());
        body();
        _exit(0);
    }
    close(err[1]);
    std::string said;
    char part[256];
    for (ssize_t n; (n = read(err[0], part, sizeof part)) > 0;) said.append(part, static_cast<std::size_t>(n));
    close(err[0]);
    int status = 0;
    if (child < 0 || waitpid(child, &status, 0) != child) return "no child";
    if (WIFEXITED(status) && WEXITSTATUS(status) == 0) return {};
    return WIFSIGNALED(status) && WTERMSIG(status) == SIGABRT ? said : "another end: " + said;
}
