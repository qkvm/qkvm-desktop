#include <qkvm/core/quiet_hours.h>

#include <algorithm>

#include <QJsonArray>

using namespace Qt::StringLiterals;

namespace qkvm::core {
namespace {

constexpr int minutesOfADay = 24 * 60;

bool isADay(const QString& said)
{
    return std::ranges::any_of(QuietHours::dayNames, [&said](QLatin1StringView day) { return said == day; });
}

// These days once each, in the week's order.
QStringList inOrder(const QStringList& days)
{
    QStringList ordered;
    for (const QLatin1StringView day : QuietHours::dayNames) {
        if (days.contains(day)) {
            ordered.append(day);
        }
    }
    return ordered;
}

} // namespace

bool QuietHours::areOnAt(const QDateTime& local) const
{
    if (!areSet() || !local.isValid()) {
        return false;
    }
    const auto begins = [this](int day) {
        return days.isEmpty() || days.contains(dayNames[static_cast<std::size_t>(day)]);
    };
    const int minute = local.time().hour() * 60 + local.time().minute();
    const int today = local.date().dayOfWeek() - 1;
    if (from < to) {
        return from <= minute && minute < to && begins(today);
    }
    return (minute >= from && begins(today)) || (minute < to && begins((today + 6) % 7));
}

QuietHours QuietHours::withDay(const QString& day, bool ticked) const
{
    QuietHours hours = *this;
    if (isADay(day)) {
        hours.days.removeAll(day);
        if (ticked) {
            hours.days.append(day);
        }
        hours.days = inOrder(hours.days);
    }
    return hours;
}

QJsonObject QuietHours::written() const
{
    return {{u"from"_s, from}, {u"to"_s, to}, {u"days"_s, QJsonArray::fromStringList(days)}};
}

QuietHours QuietHours::readFrom(const QJsonValue& said)
{
    const QJsonValue from = said["from"_L1];
    const QJsonValue to = said["to"_L1];
    const QJsonValue days = said["days"_L1];
    if (!from.isDouble() || !to.isDouble() || !days.isArray()) {
        return {};
    }
    // (A number that is none of these, or no whole one, is -2: no time, and not "none" either.)
    const auto minute = [](const QJsonValue& one) {
        const qint64 whole = one.toInteger(-2);
        return whole >= -1 && whole < minutesOfADay ? static_cast<int>(whole) : -2;
    };
    QuietHours hours;
    hours.from = minute(from);
    hours.to = minute(to);
    if (!hours.areSet() && (hours.from != -1 || hours.to != -1)) {
        return {};
    }
    const QJsonArray listed = days.toArray();
    QStringList named;
    for (const auto& day : listed) {
        if (!isADay(day.toString())) {
            return {};
        }
        named.append(day.toString());
    }
    hours.days = inOrder(named);
    return hours;
}

int reminderFrom(qint64 minutes)
{
    return std::ranges::any_of(reminderMinutes, [minutes](int one) { return one == minutes; })
               ? static_cast<int>(minutes)
               : 0;
}

} // namespace qkvm::core
