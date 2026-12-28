#pragma once

#include <memory>
#include <utility>

#include <QElapsedTimer>
#include <QHash>
#include <QSignalSpy>
#include <QString>
#include <QTest>

#include <qkvm/base/result.h>
#include <qkvm/core/live.h>
#include <qkvm/core/local_wall.h>

namespace qkvm::core::testing {

// A machine of this PC's own wall live, as its large view has it, with its keyboard and mouse: none where they did not
// come in the time given. How it is is asked meanwhile, as a window does, and it is opened again where it was refused,
// or ended, before they came: a driver just made knows nothing of its machine's screen yet.
inline std::unique_ptr<Live> controlledOn(LocalWall& wall, const QString& id, int withinMs = 20'000)
{
    struct Answer {
        bool came = false;
        std::unique_ptr<Live> live; // none where it was refused
    };
    QElapsedTimer took;
    took.start();
    while (took.elapsed() < withinMs) {
        wall.askStatus([](const base::Result<QHash<QString, Status>>&) {});
        // (Kept by the callback and by the wait: an answer after the wait was given up on writes into nothing.)
        const auto opened = std::make_shared<Answer>();
        wall.openLive(id, {}, Live::Need{}, [opened](base::Result<std::unique_ptr<Live>> one) {
            opened->came = true;
            if (one.ok()) {
                opened->live = std::move(one.value());
            }
        });
        if (QTest::qWaitFor([&opened] { return opened->came; }, withinMs) && opened->live != nullptr) {
            std::unique_ptr<Live> live = std::move(opened->live);
            const QSignalSpy closed(live.get(), &Live::closed);
            while (closed.isEmpty() && !live->hasControl() && took.elapsed() < withinMs) {
                live->askControl(true);
                static_cast<void>(
                    QTest::qWaitFor([&live, &closed] { return live->hasControl() || !closed.isEmpty(); }, 500));
            }
            if (live->hasControl()) {
                return live;
            }
        }
        QTest::qWait(100);
    }
    return nullptr;
}

} // namespace qkvm::core::testing
