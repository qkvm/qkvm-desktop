#include "updates_view.h"

#include <utility>

#include <QLocale>

#include "win/setup_wait.h"

using namespace Qt::StringLiterals;

namespace qkvm::ui {

UpdatesView::UpdatesView(core::Updates& updates, QObject* parent)
    : QObject(parent), m_updates(updates), m_standing(&thisProcessStanding)
{
    connect(&updates, &core::Updates::changed, this, &UpdatesView::changed);
}

QString UpdatesView::status() const
{
    const auto& release = m_updates.release();
    using State = core::Updates::State;
    switch (m_updates.state()) {
    case State::Unavailable:
        return m_updates.kindUnread() ? tr("Updates are off for now.")
                                      : tr("Updates are not available for this development build.");
    case State::Idle:
        return tr("No update check has completed in this session.");
    case State::Checking:
        return tr("Checking for updates...");
    case State::Current:
        return tr("You have the latest available version.");
    case State::Available:
        // (An x64 copy on Windows on Arm: what it offers is the program for Windows on Arm, of its own version too.)
        return forThePcsOwnKind() ? tr("qKVM %1 for Windows on Arm is available.").arg(version())
                                  : tr("qKVM %1 is available.").arg(version());
    case State::Downloading:
        return tr("Downloading update: %1 of %2")
            .arg(QLocale().formattedDataSize(m_updates.received()),
                 QLocale().formattedDataSize(release ? release->bytes : 0));
    case State::Ready:
        if (showsFile()) {
            return m_shownFile ? tr("The verified file is shown in its folder.") : downloaded();
        }
        if (restarts()) {
            return m_handedOver ? tr("qKVM Setup has started. qKVM closes now, and starts again once the update is "
                                     "installed.")
                                : downloaded();
        }
        return m_openedInstaller ? tr("Continue in qKVM Setup. qKVM has not been closed.")
                                 : tr("The update is verified and ready to install.");
    case State::Error:
        return tr("The update could not be completed.");
    }
    return {};
}

QString UpdatesView::downloaded() const
{
    return forThePcsOwnKind() ? tr("qKVM %1 for Windows on Arm is downloaded and verified.").arg(version())
                              : tr("qKVM %1 is downloaded and verified.").arg(version());
}

QString UpdatesView::lastChecked() const
{
    return m_updates.lastChecked().isValid()
               ? QLocale().toString(m_updates.lastChecked().toLocalTime(), QLocale::ShortFormat)
               : tr("Never");
}

QString UpdatesView::version() const
{
    const auto& release = m_updates.release();
    return release ? release->version : QString();
}

QString UpdatesView::notes() const
{
    const auto& release = m_updates.release();
    return release ? release->notes : QString();
}

QString UpdatesView::details() const
{
    const auto& release = m_updates.release();
    return release ? tr("Released %1 | %2")
                         .arg(QLocale().toString(release->published.toLocalTime().date(), QLocale::ShortFormat),
                              QLocale().formattedDataSize(release->bytes))
                   : QString();
}

void UpdatesView::installWith(std::function<bool()> idle, std::function<bool(const QString&)> open)
{
    m_idle = std::move(idle);
    m_open = std::move(open);
}

void UpdatesView::handOverWith(std::function<void()> handOver)
{
    m_handOver = std::move(handOver);
}

void UpdatesView::holdWith(std::function<QString()> holds)
{
    m_holds = std::move(holds);
}

void UpdatesView::aboveThePersonWith(std::function<Standing()> standing)
{
    m_standing = std::move(standing);
}

QString UpdatesView::problem() const
{
    if (!m_heldAtPress.isEmpty() && !stillHeld()) {
        m_heldAtPress.clear();
    }
    if (!m_heldAtPress.isEmpty()) {
        return m_heldAtPress;
    }
    return m_problem.isEmpty() ? m_updates.problem() : m_problem;
}

bool UpdatesView::stillHeld() const
{
    return !m_idle || !m_idle() || (!restarts() && !m_open);
}

void UpdatesView::clearProblem()
{
    m_problem.clear();
    m_heldAtPress.clear();
}

QString UpdatesView::held() const
{
    const QString said = m_holds ? m_holds() : QString();
    return said.isEmpty()
               ? tr("Finish active control, actions and file operations in all qKVM windows before installing.")
               : said;
}

void UpdatesView::recoverWith(std::function<bool(bool)> recover)
{
    m_recover = std::move(recover);
    emit changed();
}

void UpdatesView::recover(bool previous)
{
    clearProblem();
    if (busy() || !m_idle || !m_recover || !m_idle()) {
        m_problem = tr("Finish active control, actions and file operations in all qKVM windows before recovery.");
    } else if (!m_recover(previous)) {
        m_problem = tr("qKVM Setup could not be opened. Use the complete installer folder to recover.");
    }
    emit changed();
}

void UpdatesView::check()
{
    clearProblem();
    m_openedInstaller = false;
    m_shownFile = false;
    m_handedOver = false;
    m_updates.check();
    emit changed();
}

void UpdatesView::download()
{
    clearProblem();
    m_openedInstaller = false;
    m_shownFile = false;
    m_handedOver = false;
    m_updates.download();
    emit changed();
}

void UpdatesView::cancel()
{
    clearProblem();
    m_openedInstaller = false;
    m_shownFile = false;
    m_handedOver = false;
    m_updates.cancel();
    emit changed();
}

void UpdatesView::install()
{
    if (!ready()) {
        return;
    }
    clearProblem();
    if (restarts()) {
        // Setup is started only where every window is idle and the program can then close them and end: Setup waits
        // for that before it installs.
        if (!m_handOver) {
            m_problem = tr("This copy of qKVM cannot close itself for qKVM Setup.");
        } else if (const Standing standing = m_standing ? m_standing() : Standing::AboveByChoice;
                   standing != Standing::AsThePerson) {
            // Setup started from a copy that runs above the person would install with that token and then not start
            // qKVM again (MayStartProgram): refused, saying how (the second security review of 0.3.0, 10-C3). Where
            // every start of the account runs so (UAC off), no start of qKVM can do it: Setup is run by hand.
            m_problem =
                standing == Standing::AboveAtEveryStart
                    ? tr("qKVM runs as administrator here, so it does not start qKVM Setup: Setup would then "
                         "not start qKVM again. On this Windows account every program runs as administrator: "
                         "close qKVM, run qKVM Setup from the release page, and start qKVM again from the Start "
                         "menu.")
                    : tr("qKVM runs as administrator here, so it does not start qKVM Setup: Setup would then "
                         "not start qKVM again. Close qKVM, start it normally (not as administrator), and "
                         "install the update from there.");
        } else if (!m_idle || !m_idle()) {
            m_heldAtPress = held();
        } else if (m_updates.runSetup()) {
            m_handedOver = true;
            emit changed();
            if (m_handOver) {
                m_handOver();
            }
            return;
        }
        emit changed();
        return;
    }
    if (!m_idle || !m_open || !m_idle()) {
        m_heldAtPress = held();
    } else {
        m_openedInstaller = m_updates.openInstaller(m_open);
    }
    emit changed();
}

void UpdatesView::showWith(std::function<bool(const QString&)> show)
{
    m_show = std::move(show);
}

void UpdatesView::showFile()
{
    if (!ready() || !showsFile()) {
        return;
    }
    clearProblem();
    if (!m_show) {
        m_problem = tr("This copy of qKVM cannot show the file.");
    } else {
        m_shownFile = m_updates.showFile(m_show);
    }
    emit changed();
}

} // namespace qkvm::ui
