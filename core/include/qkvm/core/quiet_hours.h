#pragma once

#include <array>

#include <QDateTime>
#include <QJsonObject>
#include <QJsonValue>
#include <QLatin1StringView>
#include <QString>
#include <QStringList>

namespace qkvm::core {

// The hours in which Windows shows no message of the program's alerts (0.5.0): the web's rule for a destination of its
// alerts (destinations.py, `quiet`), here one setting, as the messages of this PC are the program's one destination.
struct QuietHours {
    // The days as they are kept, Monday first (the web's DAYS).
    static constexpr std::array<QLatin1StringView, 7> dayNames{
        QLatin1StringView("mon"), QLatin1StringView("tue"), QLatin1StringView("wed"), QLatin1StringView("thu"),
        QLatin1StringView("fri"), QLatin1StringView("sat"), QLatin1StringView("sun")};

    // Minutes of the day, by this PC's clock; -1, both: no quiet hours.
    int from = -1;
    int to = -1;
    // The days they begin on, of dayNames and in its order; none: every day.
    QStringList days;

    bool areSet() const { return from >= 0 && to >= 0 && from != to; }
    // Whether they are on at this moment, by its own clock and calendar. Hours past midnight belong to the day they
    // begin on.
    bool areOnAt(const QDateTime& local) const;

    // The same hours with a day ticked, or not; as they were for what is no day.
    QuietHours withDay(const QString& day, bool ticked) const;
    // As the settings' file keeps them: {"from", "to", "days"}. What cannot be read whole is no quiet hours: a message
    // is shown rather than kept back by what nobody set.
    QJsonObject written() const;
    static QuietHours readFrom(const QJsonValue& said);

    bool operator==(const QuietHours&) const = default;
};

// After how many minutes what is still wrong is told again; 0: never (the web's REMIND, in its order).
inline constexpr std::array<int, 7> reminderMinutes{0, 30, 60, 120, 240, 480, 1440};
// `minutes` where it is one of them; 0 otherwise.
int reminderFrom(qint64 minutes);

} // namespace qkvm::core
