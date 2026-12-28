#include "clipboard_snapshot.h"

#include <spdlog/spdlog.h>

#include <chrono>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

namespace zenny::core
{
namespace
{
bool openClipboard()
{
    for (int i = 0; i < 10; ++i) {
        if (OpenClipboard(nullptr)) {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    return false;
}

bool isObjectFormat(UINT format)
{
    return format == CF_BITMAP || format == CF_PALETTE ||
           format == CF_ENHMETAFILE;
}

bool isUnsupportedFormat(UINT format)
{
    return format == CF_METAFILEPICT || format == CF_OWNERDISPLAY ||
           (format >= CF_GDIOBJFIRST && format <= CF_GDIOBJLAST);
}

std::string formatLabel(UINT format)
{
    std::wstring name;
    if (format >= 0xC000) {
        wchar_t buffer[256]{};
        const int length = GetClipboardFormatNameW(
            format, buffer,
            static_cast<int>(sizeof(buffer) / sizeof(buffer[0])));
        if (length > 0) {
            name.assign(buffer, static_cast<std::size_t>(length));
        }
    }
    std::string label = "format " + std::to_string(format);
    if (!name.empty()) {
        const int size = WideCharToMultiByte(CP_UTF8, 0, name.data(),
                                             static_cast<int>(name.size()),
                                             nullptr, 0, nullptr, nullptr);
        if (size > 0) {
            std::string utf8(static_cast<std::size_t>(size), '\0');
            WideCharToMultiByte(CP_UTF8, 0, name.data(),
                                static_cast<int>(name.size()), utf8.data(),
                                size, nullptr, nullptr);
            label += " (" + utf8 + ")";
        }
    }
    return label;
}

void releaseObject(UINT format, HANDLE object)
{
    if (!object) {
        return;
    }
    switch (format) {
    case CF_BITMAP:
        DeleteObject(static_cast<HBITMAP>(object));
        break;
    case CF_PALETTE:
        DeleteObject(static_cast<HPALETTE>(object));
        break;
    case CF_ENHMETAFILE:
        DeleteEnhMetaFile(static_cast<HENHMETAFILE>(object));
        break;
    default:
        break;
    }
}

HANDLE duplicateObject(UINT format, HANDLE source)
{
    switch (format) {
    case CF_BITMAP:
        return CopyImage(static_cast<HBITMAP>(source), IMAGE_BITMAP, 0, 0, 0);
    case CF_PALETTE: {
        const auto palette = static_cast<HPALETTE>(source);
        WORD count = 0;
        if (!GetObjectW(palette, sizeof(count), &count) || !count) {
            return nullptr;
        }
        auto *log = static_cast<LOGPALETTE *>(std::malloc(
            sizeof(LOGPALETTE) +
            (static_cast<std::size_t>(count) - 1) * sizeof(PALETTEENTRY)));
        if (!log) {
            return nullptr;
        }
        log->palVersion = 0x300;
        log->palNumEntries = count;
        const UINT entries =
            GetPaletteEntries(palette, 0, count, log->palPalEntry);
        HPALETTE copy = entries == count ? CreatePalette(log) : nullptr;
        std::free(log);
        return copy;
    }
    case CF_ENHMETAFILE:
        return CopyEnhMetaFileW(static_cast<HENHMETAFILE>(source), nullptr);
    default:
        return nullptr;
    }
}
} // namespace

ClipboardSnapshot::~ClipboardSnapshot()
{
    clear();
}

void ClipboardSnapshot::clear()
{
    for (const auto &entry : m_data) {
        if (entry.memory) {
            GlobalFree(entry.memory);
        }
    }
    for (const auto &entry : m_objects) {
        releaseObject(entry.format, entry.object);
    }
    m_data.clear();
    m_objects.clear();
}

std::expected<void, std::string> ClipboardSnapshot::capture()
{
    clear();
    if (!openClipboard()) {
        return std::unexpected("cannot open clipboard");
    }
    std::vector<std::string> skipped;
    UINT format = 0;
    while ((format = EnumClipboardFormats(format)) != 0) {
        if (isUnsupportedFormat(format)) {
            skipped.push_back(formatLabel(format) + ": unsupported format");
            continue;
        }
        const HANDLE source = GetClipboardData(format);
        if (!source) {
            skipped.push_back(formatLabel(format) + ": cannot read data");
            continue;
        }
        if (isObjectFormat(format)) {
            const HANDLE copy = duplicateObject(format, source);
            if (!copy) {
                skipped.push_back(formatLabel(format) +
                                  ": cannot duplicate object");
                continue;
            }
            m_objects.push_back({format, copy});
            continue;
        }
        const auto size = GlobalSize(source);
        if (!size) {
            skipped.push_back(formatLabel(format) + ": cannot measure data");
            continue;
        }
        HGLOBAL copy = GlobalAlloc(GMEM_MOVEABLE, size);
        void *from = GlobalLock(source);
        void *to = copy ? GlobalLock(copy) : nullptr;
        if (!from || !to) {
            if (from) {
                GlobalUnlock(source);
            }
            if (to) {
                GlobalUnlock(copy);
            }
            if (copy) {
                GlobalFree(copy);
            }
            skipped.push_back(formatLabel(format) + ": cannot copy data");
            continue;
        }
        std::memcpy(to, from, size);
        GlobalUnlock(source);
        GlobalUnlock(copy);
        m_data.push_back({format, copy});
    }
    CloseClipboard();
    for (const auto &reason : skipped) {
        spdlog::warn("[clipboard] Skipping {} while preserving clipboard",
                     reason);
    }
    return {};
}

bool ClipboardSnapshot::restore()
{
    if (!openClipboard()) {
        return false;
    }
    bool ok = EmptyClipboard();
    for (auto &entry : m_data) {
        if (SetClipboardData(entry.format, entry.memory)) {
            entry.memory = nullptr;
        }
        else {
            ok = false;
        }
    }
    for (auto &entry : m_objects) {
        if (SetClipboardData(entry.format, entry.object)) {
            entry.object = nullptr;
        }
        else {
            ok = false;
        }
    }
    CloseClipboard();
    return ok;
}
} // namespace zenny::core
