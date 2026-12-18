#pragma once

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <io.h>
#include <string>

namespace Utility
{
    inline std::string FormatDuration(double seconds)
    {
        if (seconds < 0.0)
            seconds = 0.0;

        char buf[64];
        if (seconds < 60.0)
        {
            std::snprintf(buf, sizeof(buf), "%.1fs", seconds);
        }
        else if (seconds < 3600.0)
        {
            const int totalSec = static_cast<int>(seconds + 0.5);
            const int mins = totalSec / 60;
            const int secs = totalSec % 60;
            std::snprintf(buf, sizeof(buf), "%dm%02ds", mins, secs);
        }
        else
        {
            const int totalSec = static_cast<int>(seconds + 0.5);
            const int hrs = totalSec / 3600;
            const int mins = (totalSec % 3600) / 60;
            const int secs = totalSec % 60;
            std::snprintf(buf, sizeof(buf), "%dh%02dm%02ds", hrs, mins, secs);
        }
        return std::string(buf);
    }

    class ProgressReporter
    {
    public:
        ProgressReporter(
            std::string stageLabel,
            double totalWork,
            double nonTtyHeartbeatSec = 2.0,
            double ttyMinIntervalSec = 0.08)
            : m_StageLabel(std::move(stageLabel))
            , m_TotalWork(std::max(1.0, totalWork))
            , m_NonTtyHeartbeatSec(std::max(0.1, nonTtyHeartbeatSec))
            , m_TtyMinIntervalSec(std::max(0.01, ttyMinIntervalSec))
            , m_IsTty(_isatty(_fileno(stdout)) != 0)
            , m_StartTime(std::chrono::steady_clock::now())
            , m_LastEmitTime(m_StartTime - std::chrono::seconds(10))
        {
        }

        void Update(double doneWork, const std::string& detail, bool force = false)
        {
            if (m_Finished)
                return;

            const auto now = std::chrono::steady_clock::now();
            const double sinceLast = std::chrono::duration<double>(now - m_LastEmitTime).count();
            const double minInterval = m_IsTty ? m_TtyMinIntervalSec : m_NonTtyHeartbeatSec;
            if (!force && sinceLast < minInterval)
                return;

            const double clampedDone = std::clamp(doneWork, 0.0, m_TotalWork);
            const double frac = clampedDone / m_TotalWork;
            const double pct = frac * 100.0;
            const double elapsed = std::chrono::duration<double>(now - m_StartTime).count();

            std::string etaStr = "--";
            if (frac > 0.002 && elapsed > 0.05)
            {
                const double remaining = (clampedDone >= m_TotalWork)
                    ? 0.0
                    : elapsed * (m_TotalWork - clampedDone) / clampedDone;
                etaStr = FormatDuration(remaining);
            }

            char bar[23];
            const int filled = std::clamp(static_cast<int>(frac * 20.0 + 0.5), 0, 20);
            bar[0] = '[';
            for (int i = 0; i < 20; ++i)
                bar[i + 1] = (i < filled) ? '#' : '-';
            bar[21] = ']';
            bar[22] = '\0';

            char line[512];
            if (detail.empty())
            {
                std::snprintf(
                    line,
                    sizeof(line),
                    "%s %s %5.1f%% | %s, ETA %s",
                    m_StageLabel.c_str(),
                    bar,
                    pct,
                    FormatDuration(elapsed).c_str(),
                    etaStr.c_str());
            }
            else
            {
                std::snprintf(
                    line,
                    sizeof(line),
                    "%s %s %5.1f%% | %s | %s, ETA %s",
                    m_StageLabel.c_str(),
                    bar,
                    pct,
                    detail.c_str(),
                    FormatDuration(elapsed).c_str(),
                    etaStr.c_str());
            }

            EmitLine(line, false);
            m_LastEmitTime = now;
        }

        void LogMessage(const std::string& message)
        {
            ClearTtyLine();
            std::printf("%s\n", message.c_str());
            std::fflush(stdout);
        }

        void Finish(const std::string& summary)
        {
            if (m_Finished)
                return;
            m_Finished = true;

            const auto now = std::chrono::steady_clock::now();
            const double elapsed = std::chrono::duration<double>(now - m_StartTime).count();

            char line[512];
            if (summary.empty())
            {
                std::snprintf(
                    line,
                    sizeof(line),
                    "%s [####################] 100.0%% | done in %s",
                    m_StageLabel.c_str(),
                    FormatDuration(elapsed).c_str());
            }
            else
            {
                std::snprintf(
                    line,
                    sizeof(line),
                    "%s [####################] 100.0%% | %s | total %s",
                    m_StageLabel.c_str(),
                    summary.c_str(),
                    FormatDuration(elapsed).c_str());
            }

            EmitLine(line, true);
        }

        bool IsTty() const { return m_IsTty; }

    private:
        void ClearTtyLine()
        {
            if (m_IsTty && m_LastLineLength > 0u)
            {
                std::printf("\r%*s\r", static_cast<int>(m_LastLineLength), "");
                std::fflush(stdout);
                m_LastLineLength = 0u;
            }
        }

        void EmitLine(const char* text, bool terminateWithNewline)
        {
            const std::string line(text);
            if (m_IsTty)
            {
                const size_t pad = (m_LastLineLength > line.size()) ? (m_LastLineLength - line.size()) : 0u;
                std::printf("\r%s%*s%s", line.c_str(), static_cast<int>(pad), "", terminateWithNewline ? "\n" : "");
                std::fflush(stdout);
                m_LastLineLength = terminateWithNewline ? 0u : line.size();
            }
            else
            {
                std::printf("%s\n", line.c_str());
                std::fflush(stdout);
            }
        }

        std::string m_StageLabel;
        double m_TotalWork = 1.0;
        double m_NonTtyHeartbeatSec = 2.0;
        double m_TtyMinIntervalSec = 0.08;
        bool m_IsTty = false;
        bool m_Finished = false;
        size_t m_LastLineLength = 0u;
        std::chrono::steady_clock::time_point m_StartTime;
        std::chrono::steady_clock::time_point m_LastEmitTime;
    };
}
