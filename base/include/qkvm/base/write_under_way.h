#pragma once

#include <atomic>

namespace qkvm::base {

// A file of the program's that is to be written, or deleted, on a thread beside the interface's: held by that work from
// when it is asked for until it is done. Counted for the whole process, for its very end alone: that ends the process
// by force (ui::LastEnd), and must not cut in two what the program's own end has waited for as long as it does and then
// left to Qt's. Not for what is only read, nor for a file somebody chose for an export: no end waits for those.
class WriteUnderWay {
public:
    WriteUnderWay() { ++counted; }
    ~WriteUnderWay() { --counted; }
    WriteUnderWay(const WriteUnderWay&) = delete;
    WriteUnderWay& operator=(const WriteUnderWay&) = delete;
    WriteUnderWay(WriteUnderWay&&) = delete;
    WriteUnderWay& operator=(WriteUnderWay&&) = delete;

    static bool any() { return counted.load() > 0; }

private:
    static inline std::atomic<int> counted = 0;
};

} // namespace qkvm::base
