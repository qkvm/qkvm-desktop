#pragma once

#include <QString>
#include <QtGlobal>

namespace qkvm::core::testing {

// Ports that a case cannot choose (Intel AMT's own, which the program asks at; those a certificate of the tests names)
// are taken by one program of this PC at a time: a second copy of the same test program, begun beside it, waits here
// for the first to have done with them, where it had found them taken and failed. For as long as this lives; a copy
// that ended without giving them back, killed or crashed, holds nobody up.
class AloneOnPorts {
public:
    // `name`: the ports', the same in every program that takes them. Waits four minutes at the most, less than a case
    // may take, and goes on then: a case that finds its ports taken says so itself.
    explicit AloneOnPorts(const QString& name);
    ~AloneOnPorts();
    Q_DISABLE_COPY_MOVE(AloneOnPorts)

private:
    void* m_mutex = nullptr;
    bool m_isOurs = false;
};

} // namespace qkvm::core::testing
