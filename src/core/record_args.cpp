#include "core/record_args.h"

#include <charconv>
#include <cstdio>
#include <string>
#include <vector>

#include "util/win_utils.h"

namespace pellic {

namespace {

bool IsUnreserved(unsigned char c) noexcept {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
           c == '-' || c == '_' || c == '.' || c == '~';
}

std::string PercentEncode(std::wstring_view text) {
    const std::string utf8 = WideToUtf8(text);
    std::string out;
    out.reserve(utf8.size());
    for (const unsigned char c : utf8) {
        if (IsUnreserved(c)) {
            out += static_cast<char>(c);
        } else {
            char buf[4]{};
            std::snprintf(buf, sizeof(buf), "%%%02X", c);
            out += buf;
        }
    }
    return out;
}

int HexValue(char c) noexcept {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

bool PercentDecode(std::string_view in, std::wstring& out) {
    std::string utf8;
    utf8.reserve(in.size());
    for (size_t i = 0; i < in.size(); ++i) {
        if (in[i] == '%') {
            if (i + 2 >= in.size()) {
                return false;  // truncated escape
            }
            const int hi = HexValue(in[i + 1]);
            const int lo = HexValue(in[i + 2]);
            if (hi < 0 || lo < 0) {
                return false;
            }
            utf8 += static_cast<char>((hi << 4) | lo);
            i += 2;
        } else {
            utf8 += in[i];
        }
    }
    out = Utf8ToWide(utf8);
    return true;
}

std::vector<std::pair<std::string, std::string>> SplitPairs(std::wstring_view token) {
    std::vector<std::pair<std::string, std::string>> pairs;
    std::string narrow;
    narrow.reserve(token.size());
    for (const wchar_t c : token) {
        if (c > 0x7F) {
            return {};  // the token is pure ASCII by construction
        }
        narrow += static_cast<char>(c);
    }

    size_t pos = 0;
    while (pos <= narrow.size()) {
        const size_t bar = narrow.find('|', pos);
        const size_t end = (bar == std::string::npos) ? narrow.size() : bar;
        const std::string item = narrow.substr(pos, end - pos);
        if (!item.empty()) {
            const size_t eq = item.find('=');
            if (eq != std::string::npos && eq > 0) {
                pairs.emplace_back(item.substr(0, eq), item.substr(eq + 1));
            }
        }
        if (bar == std::string::npos) {
            break;
        }
        pos = bar + 1;
    }
    return pairs;
}

template <typename T>
bool ParseInt(std::string_view text, T& out) noexcept {
    if (text.empty()) {
        return false;
    }
    T value{};
    const auto [ptr, ec] = std::from_chars(text.data(), text.data() + text.size(), value, 10);
    if (ec != std::errc{} || ptr != text.data() + text.size()) {
        return false;
    }
    out = value;
    return true;
}

}  // namespace

std::wstring SerializeRecordArgs(const RecordSessionArgs& args) {
    std::string token;
    token += "r=" + std::to_string(args.rect.left) + "," + std::to_string(args.rect.top) + "," +
             std::to_string(args.rect.right) + "," + std::to_string(args.rect.bottom);
    token += "|p=" + std::to_string(static_cast<int>(args.preset));
    token += "|o=" + std::to_string(args.ownerHwnd);
    if (!args.storageDir.empty()) {
        token += "|s=" + PercentEncode(args.storageDir);
    }
    if (!args.settingsPath.empty()) {
        token += "|c=" + PercentEncode(args.settingsPath);
    }
    if (args.autoStart) {
        token += "|a=1";
    }
    if (args.autoStopMs != 0) {
        token += "|d=" + std::to_string(args.autoStopMs);
    }
    return std::wstring(token.begin(), token.end());
}

std::optional<RecordSessionArgs> ParseRecordArgs(std::wstring_view token) {
    const auto pairs = SplitPairs(token);
    if (pairs.empty()) {
        return std::nullopt;
    }

    RecordSessionArgs args;
    bool haveRect = false;
    for (const auto& [key, value] : pairs) {
        if (key == "r") {
            long long v[4]{};
            size_t pos = 0;
            for (int i = 0; i < 4; ++i) {
                const size_t comma = value.find(',', pos);
                const bool last = (i == 3);
                if ((comma == std::string::npos) != last) {
                    return std::nullopt;
                }
                const std::string_view part = std::string_view(value).substr(
                    pos, last ? std::string_view::npos : comma - pos);
                if (!ParseInt(part, v[i])) {
                    return std::nullopt;
                }
                pos = comma + 1;
            }
            args.rect = RECT{
                static_cast<LONG>(v[0]), static_cast<LONG>(v[1]),
                static_cast<LONG>(v[2]), static_cast<LONG>(v[3])};
            haveRect = true;
        } else if (key == "p") {
            int p = 0;
            if (!ParseInt(value, p) || p < 0 || p > 2) {
                return std::nullopt;
            }
            args.preset = static_cast<RecordPreset>(p);
        } else if (key == "o") {
            if (!ParseInt(value, args.ownerHwnd)) {
                return std::nullopt;
            }
        } else if (key == "s") {
            if (!PercentDecode(value, args.storageDir)) {
                return std::nullopt;
            }
        } else if (key == "c") {
            if (!PercentDecode(value, args.settingsPath)) {
                return std::nullopt;
            }
        } else if (key == "a") {
            args.autoStart = (value == "1");
        } else if (key == "d") {
            if (!ParseInt(value, args.autoStopMs)) {
                return std::nullopt;
            }
        }
    }

    if (!haveRect || args.rect.right <= args.rect.left || args.rect.bottom <= args.rect.top) {
        return std::nullopt;
    }
    return args;
}

std::wstring SerializeVideoThumbArgs(
    const std::wstring& videoPath,
    const std::wstring& outPngPath,
    int maxWidth,
    int maxHeight) {
    const std::string token = "v=" + PercentEncode(videoPath) + "|o=" + PercentEncode(outPngPath) +
                              "|w=" + std::to_string(maxWidth) + "|h=" + std::to_string(maxHeight);
    return std::wstring(token.begin(), token.end());
}

bool ParseVideoThumbArgs(
    std::wstring_view token,
    std::wstring& videoPath,
    std::wstring& outPngPath,
    int& maxWidth,
    int& maxHeight) {
    videoPath.clear();
    outPngPath.clear();
    maxWidth = 0;
    maxHeight = 0;
    for (const auto& [key, value] : SplitPairs(token)) {
        if (key == "v") {
            if (!PercentDecode(value, videoPath)) return false;
        } else if (key == "o") {
            if (!PercentDecode(value, outPngPath)) return false;
        } else if (key == "w") {
            if (!ParseInt(value, maxWidth)) return false;
        } else if (key == "h") {
            if (!ParseInt(value, maxHeight)) return false;
        }
    }
    return !videoPath.empty() && !outPngPath.empty() && maxWidth > 0 && maxHeight > 0;
}

std::wstring SerializeVideoThumbBatch(const std::vector<VideoThumbJob>& jobs, int maxWidth, int maxHeight) {
    std::string token = "w=" + std::to_string(maxWidth) + "|h=" + std::to_string(maxHeight);
    for (const auto& job : jobs) {
        token += "|v=" + PercentEncode(job.videoPath) + "|o=" + PercentEncode(job.outPath);
    }
    return std::wstring(token.begin(), token.end());
}

bool ParseVideoThumbBatch(
    std::wstring_view token,
    std::vector<VideoThumbJob>& jobs,
    int& maxWidth,
    int& maxHeight) {
    jobs.clear();
    maxWidth = 0;
    maxHeight = 0;
    bool open = false;  // a `v` still waiting for its `o`
    for (const auto& [key, value] : SplitPairs(token)) {
        if (key == "v") {
            if (open) return false;
            jobs.emplace_back();
            if (!PercentDecode(value, jobs.back().videoPath)) return false;
            open = true;
        } else if (key == "o") {
            if (!open) return false;
            if (!PercentDecode(value, jobs.back().outPath)) return false;
            open = false;
        } else if (key == "w") {
            if (!ParseInt(value, maxWidth)) return false;
        } else if (key == "h") {
            if (!ParseInt(value, maxHeight)) return false;
        }
    }
    if (open || jobs.empty() || maxWidth <= 0 || maxHeight <= 0) {
        return false;
    }
    for (const auto& job : jobs) {
        if (job.videoPath.empty() || job.outPath.empty()) return false;
    }
    return true;
}

}  // namespace pellic
