#include "session_view.h"

#include <QClipboard>
#include <QGuiApplication>
#include <QMimeData>

#include <memory>

namespace qkvm::ui {

SessionView::SessionView(QObject* parent) : QObject(parent) {}

void SessionView::showSources(const QVariantList& sources, const QString& selected, bool allowed)
{
    if (m_sources == sources && m_source == selected && m_canChooseSource == allowed)
        return;
    m_sources = sources;
    m_source = selected;
    m_canChooseSource = allowed;
    emit sourcesChanged();
}

void SessionView::showSourceTree(const QVariantList& rows)
{
    if (m_sourceTree != rows) {
        m_sourceTree = rows;
        emit sourceTreeChanged();
    }
}

void SessionView::show(const Shown& shown)
{
    if (shown != m_shown) {
        m_shown = shown;
        emit changed();
    }
}

void SessionView::connectTo(const QString& address)
{
    emit connectAsked(address);
}

void SessionView::signIn(const QString& name, const QString& password, const QString& code, bool keepSignedIn)
{
    emit signInAsked(name, password, code, keepSignedIn);
}

void SessionView::signInInBrowser(bool keepSignedIn)
{
    emit browserSignInAsked(keepSignedIn);
}

void SessionView::openBrowserPage()
{
    emit browserPageAsked();
}

bool SessionView::copyBrowserCode() const
{
    QClipboard* clipboard = QGuiApplication::clipboard();
    if (clipboard == nullptr || m_shown.browserCode.isEmpty()) {
        return false;
    }
    auto code = std::make_unique<QMimeData>();
    code->setText(m_shown.browserCode);
    // (Windows keeps what is marked with these out of its clipboard history, and does not send it to the person's other
    // devices: each a format of Windows by its registered name, with a DWORD of 0 in it.)
    for (const QLatin1StringView mark :
         {QLatin1StringView("CanIncludeInClipboardHistory"), QLatin1StringView("CanUploadToCloudClipboard"),
          QLatin1StringView("ExcludeClipboardContentFromMonitorProcessing")}) {
        code->setData(QStringLiteral("application/x-qt-windows-mime;value=\"%1\"").arg(mark), QByteArray(4, '\0'));
    }
    clipboard->setMimeData(code.release());
    // (Another program may hold the clipboard just then: what is on it is what counts.)
    return clipboard->text() == m_shown.browserCode;
}

void SessionView::cancelBrowserSignIn()
{
    emit browserSignInCancelled();
}

void SessionView::answerBrowserAccount(bool meant)
{
    emit browserAccountAnswered(meant);
}

void SessionView::trustCertificate()
{
    emit trustAsked();
}

void SessionView::signOut()
{
    emit signOutAsked();
}

void SessionView::openPage()
{
    emit pageAsked();
}

void SessionView::anotherServer()
{
    emit anotherServerAsked();
}

void SessionView::goToOwnWall()
{
    emit ownWallAsked();
}

void SessionView::stopTrying()
{
    emit stopTryingAsked();
}

} // namespace qkvm::ui
