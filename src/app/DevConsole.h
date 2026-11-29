// The developer console (plan §14, setting console=1): commands typed on standard input, read by a worker thread,
// run on the UI thread (poll() once per frame), answered on standard output. Commands are registered by the
// composition root; the console knows none of them except "help".
#pragma once

#include "base/os/Thread.h"
#include "base/rt/MpscQueue.h"
#include "base/threads/ThreadMap.h"

#include <array>
#include <atomic>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace app
{
class DevConsole
{
public:
    using Handler = std::function<std::string(std::string_view args)>;

    DevConsole();
    ~DevConsole();

    void add(std::string name, std::string help, Handler handler);
    base::Result<void> start(const base::threads::ThreadMap& map);
    void stop();

    // UI thread: runs the commands typed since the last call. Returns how many ran.
    int poll();
    // Runs one command line now (tests, scripts). Returns its output.
    std::string run(std::string_view line);

private:
    struct Command
    {
        std::string name, help;
        Handler handler;
    };
    struct Line
    {
        std::array<char, 240> text {};
    };
    void readLoop() noexcept;

    std::vector<Command> commands_;
    base::rt::MpscQueue<Line, 32> lines_;
    base::os::Thread reader_;
    std::atomic<bool> quit_ {false};
};
} // namespace app
