#ifndef OK_GUI_CALENDAR_H
#define OK_GUI_CALENDAR_H
#include <time.h>

static inline int calendar_start(const struct tm* date, int zh)
{
    return (date->tm_wday + 36 - date->tm_mday - zh) % 7;
}

static inline const char* calendar_heading(int column, int zh)
{
    static const char* days[] = {"Su", "Mo", "Tu", "We", "Th", "Fr", "Sa"};
    static const char* week[] = {"一", "二", "三", "四", "五", "六", "日"};
    return zh ? week[column] : days[column];
}

static inline int dk_calendar_days(int year, int month)
{
    static const int days[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    return days[month] + (month == 1 && year % 4 == 0 && (year % 100 != 0 || year % 400 == 0));
}

static inline void dk_month(struct tm* date, int step)
{
    int year = date->tm_year + 1900;
    int first = calendar_start(date, 0);
    if (step > 0)
    {
        first = (first + dk_calendar_days(year, date->tm_mon)) % 7;
    }
    int month = (date->tm_mon + step + 12) % 12;
    year += step > 0 && !month ? 1 : step < 0 && month == 11 ? -1 : 0;
    if (year < 1 || year > 9999)
    {
        return;
    }
    if (step < 0)
    {
        first = (first + 35 - dk_calendar_days(year, month)) % 7;
    }
    date->tm_year = year - 1900;
    date->tm_mon = month;
    date->tm_mday = 1;
    date->tm_wday = first;
}

#endif
