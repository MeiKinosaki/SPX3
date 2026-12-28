#ifdef _WIN32
#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#define WIN32_LEAN_AND_MEAN
#include <algorithm>
#include <cstring>
#include <windows.h>
#include <psapi.h>
#include <commdlg.h>
#include <commctrl.h>
#include <string>
#include <vector>
#include <fstream>
#include <cstdint>
#include <limits>
#include <cwctype>
#include <shlobj.h>
#include <wincodec.h>
#include <winhttp.h>
#include <thread>
#include <atomic>
#include <utility>
#include <filesystem>
#include "param_sfo.h"
#include "ps3_iso.h"
#include "ps3_iso_metadata.h"
#include "memory_budget.h"
#include "performance_settings.h"
#include "game_format.h"
#include "graphics_backend.h"
#include "ps3_game_loader.h"
#include "ps3_syscall_dispatcher.h"
#include "lv2_runtime.h"
#include <memory>

#pragma comment(lib, "comctl32.lib")
#pragma comment(lib, "comdlg32.lib")
#pragma comment(lib, "windowscodecs.lib")
#pragma comment(lib, "psapi.lib")

namespace {
constexpr wchar_t kClassName[] = L"SPX3MainWindow";
constexpr int ID_GAME_LIST = 1001;
constexpr int ID_STATUS = 1002;
constexpr int ID_SEARCH = 1003;
constexpr int ID_TOOLBAR_BASE = 1100;
constexpr UINT WM_COVER_DOWNLOAD_DONE = WM_APP + 41;
constexpr wchar_t kSettingsFile[] = L"SPX3.ini";

enum Command : UINT {
    CMD_BOOT_GAME = 2001, CMD_BOOT_ISO, CMD_ADD_GAME_FOLDER, CMD_INSTALL_PKG,
    CMD_INSTALL_FIRMWARE, CMD_EXIT, CMD_START = 2020, CMD_PAUSE, CMD_STOP,
    CMD_RESTART, CMD_CPU_SETTINGS = 2040, CMD_GPU_SETTINGS, CMD_AUDIO_SETTINGS,
    CMD_IO_SETTINGS, CMD_SYSTEM_SETTINGS, CMD_GRAPHICS_SETTINGS, CMD_INPUT_SETTINGS,
    CMD_GUI_SETTINGS, CMD_SHORTCUTS, CMD_USERS = 2070, CMD_SAVES, CMD_TROPHIES,
    CMD_SAVESTATES, CMD_PATCHES, CMD_CHEATS, CMD_LOG_VIEWER = 2090,
    CMD_MEMORY_VIEWER, CMD_REFRESH, CMD_LIST_VIEW, CMD_GRID_VIEW, CMD_TOGGLE_FAVORITE, CMD_FILTER_ALL, CMD_FILTER_FAVORITES, CMD_ABOUT, CMD_GAME_PROPERTIES, CMD_DOWNLOAD_COVER, CMD_MEMORY_ECONOMY = 2110, CMD_MEMORY_BALANCED, CMD_MEMORY_PERFORMANCE,
    CMD_FPS_30 = 2140, CMD_FPS_60, CMD_FPS_120, CMD_FPS_UNLIMITED,
    CMD_OVERCLOCK_100, CMD_OVERCLOCK_110, CMD_OVERCLOCK_125, CMD_OVERCLOCK_150,
    CMD_UNDERCLOCK_90, CMD_UNDERCLOCK_75,
    CMD_CYCLE_SKIP_0, CMD_CYCLE_SKIP_1, CMD_CYCLE_SKIP_2, CMD_CYCLE_SKIP_3,
    CMD_RENDER_D3D11 = 2170, CMD_RENDER_D3D12, CMD_RENDER_VULKAN12, CMD_RENDER_OPENGL46, CMD_SELECT_MODULE_DIR = 2180
};

HWND g_main = nullptr, g_list = nullptr, g_status = nullptr, g_search = nullptr;
spx3::memory::AddressSpace g_guest_memory;
spx3::kernel::SyscallDispatcher g_syscalls;
spx3::kernel::ProcessIdentity g_process_identity{};
spx3::kernel::MemoryServicesContext g_memory_services{ &g_guest_memory };
spx3::ppu::Interpreter g_ppu(g_guest_memory);
std::unique_ptr<spx3::lv2::Runtime> g_lv2_runtime;
bool g_ppu_image_loaded = false;
bool g_ppu_running = false;
spx3::ppu::State g_ppu_initial_state{};
std::wstring g_search_text;
std::wstring g_last_path, g_game_folder;
std::vector<std::wstring> g_game_paths;
int g_library_filter = 0;
bool g_grid_view = false;
IWICImagingFactory* g_wic_factory = nullptr;
bool g_com_initialized = false;
bool g_memory_pressure_active = false;
spx3::memory::MemoryProfile g_memory_profile = spx3::memory::MemoryProfile::Economy;
spx3::graphics::Backend g_graphics_backend = spx3::graphics::Backend::Direct3D11;
HIMAGELIST g_cover_images = nullptr;
std::thread g_cover_download_thread;
std::atomic<bool> g_cover_download_busy{ false };
std::wstring g_cover_download_temp, g_cover_download_final;
constexpr int kCoverWidth = 128;
constexpr int kCoverHeight = 176;

bool DispatchPs3Syscall(spx3::ppu::State& state, void* context) noexcept {
    auto* dispatcher = static_cast<spx3::kernel::SyscallDispatcher*>(context);
    return dispatcher && dispatcher->Dispatch(state);
}

void SetStatus(const wchar_t* message) {
    if (g_status) SetWindowTextW(g_status, message);
}
void UpdateMemoryStatus() {
    if (!g_status) return;
    PROCESS_MEMORY_COUNTERS_EX counters{};
    counters.cb = sizeof(counters);
    if (!GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&counters), sizeof(counters))) return;
    const SIZE_T usedMiB = counters.WorkingSetSize / (1024U * 1024U);
    const SIZE_T peakMiB = counters.PeakWorkingSetSize / (1024U * 1024U);
    wchar_t status[192]{};
    const bool wasUnderPressure = g_memory_pressure_active;
    MEMORYSTATUSEX systemMemory{};
    systemMemory.dwLength = sizeof(systemMemory);
    const bool hasSystemMemory = GlobalMemoryStatusEx(&systemMemory) != FALSE;
    const std::uint64_t availablePhysical = hasSystemMemory
        ? static_cast<std::uint64_t>(systemMemory.ullAvailPhys)
        : (std::numeric_limits<std::uint64_t>::max)();
    g_memory_pressure_active = hasSystemMemory
        ? spx3::memory::UpdateMemoryPressureFromSystem(g_memory_pressure_active,
              static_cast<std::uint64_t>(counters.WorkingSetSize), availablePhysical)
        : spx3::memory::UpdateMemoryPressureHysteresis(g_memory_pressure_active,
              static_cast<std::uint64_t>(counters.WorkingSetSize));
    // Apply the policy to the live guest memory and execution contexts, not
    // only to library caches. Reapplying also covers PPU threads created later.
    g_guest_memory.ApplyMemoryPressure(g_memory_pressure_active);
    g_ppu.ApplyMemoryPressure(g_memory_pressure_active);
    if (g_lv2_runtime) g_lv2_runtime->ApplyMemoryPressure(g_memory_pressure_active);
    if (g_memory_pressure_active && !wasUnderPressure && g_cover_images) {
        // Release decoded cover bitmaps immediately; list rows remain intact and can be reloaded later.
        ImageList_RemoveAll(g_cover_images);
        if (g_list) InvalidateRect(g_list, nullptr, TRUE);
    } else if (!g_memory_pressure_active && wasUnderPressure && g_main) {
        // Rebuild the cover cache only after memory pressure has subsided.
        PostMessageW(g_main, WM_COMMAND, CMD_REFRESH, 0);
    }
    swprintf_s(status, L"SPX3 v0.1b | RAM: %llu MiB | Pico: %llu MiB | %s",
        static_cast<unsigned long long>(usedMiB), static_cast<unsigned long long>(peakMiB),
        g_memory_pressure_active
            ? (hasSystemMemory && availablePhysical <= spx3::memory::kAvailableMemoryPressureEnterBytes
                ? L"RAM do sistema baixa: protecao reforcada ativa"
                : L"Protecao de memoria ativa: caches e leituras reduzidos")
            : L"Emulacao indisponivel");
    SetWindowTextW(g_status, status);
}
void SetLibraryView(bool grid) {
    g_grid_view = grid;
    if (g_list) {
        LONG_PTR style = GetWindowLongPtrW(g_list, GWL_STYLE);
        style = (style & ~static_cast<LONG_PTR>(LVS_TYPEMASK)) |
            static_cast<LONG_PTR>(grid ? LVS_ICON : LVS_REPORT);
        SetWindowLongPtrW(g_list, GWL_STYLE, style);
        SetWindowPos(g_list, nullptr, 0, 0, 0, 0,
            SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
        if (grid) ListView_SetIconSpacing(g_list, 190, 210);
    }
    WritePrivateProfileStringW(L"Library", L"GridView", grid ? L"1" : L"0", kSettingsFile);
    SetStatus(grid
        ? L"Visualização em grade com capas locais ativada."
        : L"Visualização em lista ativa.");
}
void SavePerformanceSetting(const wchar_t* key, int value, const wchar_t* description) {
    wchar_t buffer[24]{};
    swprintf_s(buffer, L"%d", value);
    WritePrivateProfileStringW(L"Performance", key, buffer, kSettingsFile);
    std::wstring status = description;
    status += L" salvo no SPX3.ini. O ajuste ainda não está ligado ao agendador da emulação.";
    SetStatus(status.c_str());
}
void NotReady(const wchar_t* feature) {
    std::wstring message = L"「";
    message += feature;
    message += L"」está no menu do SPX3, mas a função ainda depende da implementação do emulador.";
    MessageBoxW(g_main, message.c_str(), L"SPX3 - Em desenvolvimento", MB_OK | MB_ICONINFORMATION);
}
std::wstring FavoriteKey(const std::wstring& path) {
    unsigned long long hash = 1469598103934665603ULL;
    for (wchar_t ch : path) { hash ^= static_cast<unsigned long long>(ch); hash *= 1099511628211ULL; }
    wchar_t key[32]{};
    swprintf_s(key, L"Game_%016llX", hash);
    return key;
}
bool IsFavorite(const std::wstring& path) {
    const std::wstring key = FavoriteKey(path);
    return GetPrivateProfileIntW(L"Favorites", key.c_str(), 0, kSettingsFile) != 0;
}
void SaveGameFolder() {
    WritePrivateProfileStringW(L"Library", L"GameFolder", g_game_folder.c_str(), kSettingsFile);
}
bool IsPS3GameFolder(const std::wstring& folder) {
    const std::wstring gameDir = folder + L"\\PS3_GAME";
    const std::wstring discFile = folder + L"\\PS3_DISC.SFB";
    const std::wstring directSfo = folder + L"\\PARAM.SFO";
    const DWORD gameAttr = GetFileAttributesW(gameDir.c_str());
    const DWORD discAttr = GetFileAttributesW(discFile.c_str());
    const DWORD directAttr = GetFileAttributesW(directSfo.c_str());
    const size_t slash = folder.find_last_of(L"\\/");
    const std::wstring leaf = folder.substr(slash == std::wstring::npos ? 0 : slash + 1);
    const bool directGameDirectory = _wcsicmp(leaf.c_str(), L"PS3_GAME") == 0 &&
        directAttr != INVALID_FILE_ATTRIBUTES && !(directAttr & FILE_ATTRIBUTE_DIRECTORY);
    return (gameAttr != INVALID_FILE_ATTRIBUTES && (gameAttr & FILE_ATTRIBUTE_DIRECTORY)) ||
           (discAttr != INVALID_FILE_ATTRIBUTES && !(discAttr & FILE_ATTRIBUTE_DIRECTORY)) ||
           directGameDirectory;
}

struct GameMetadata { std::wstring title; std::wstring serial; std::wstring appVersion; std::wstring contentId; std::wstring category; };
std::wstring Utf8ToWide(const std::string& value) {
    if (value.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, value.c_str(), static_cast<int>(value.size()), nullptr, 0);
    if (n <= 0) return std::wstring(value.begin(), value.end());
    std::wstring out(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, value.c_str(), static_cast<int>(value.size()), &out[0], n);
    return out;
}
bool ReadIsoBytesAt(const std::wstring& path, uint64_t offset, size_t length,
                    std::vector<unsigned char>& output) {
    const auto limits = spx3::memory::LimitsForRuntime(g_memory_profile, g_memory_pressure_active);
    if (!spx3::memory::IsWithinLimit(length, limits.iso_read_bytes) ||
        offset > static_cast<uint64_t>((std::numeric_limits<int64_t>::max)())) return false;
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;
    in.seekg(static_cast<std::streamoff>(offset), std::ios::beg);
    if (!in) return false;
    output.resize(length);
    if (length) in.read(reinterpret_cast<char*>(output.data()), static_cast<std::streamsize>(length));
    return static_cast<size_t>(in.gcount()) == length;
}
spx3::Ps3IsoInspection InspectIsoFile(const std::wstring& path) {
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    if (!in) {
        spx3::Ps3IsoInspection result;
        result.detail = "Could not open image file.";
        return result;
    }
    const std::streamoff length = in.tellg();
    if (length < 0) {
        spx3::Ps3IsoInspection result;
        result.detail = "Could not determine image size.";
        return result;
    }
    const uint64_t imageSize = static_cast<uint64_t>(length);
    const size_t probeSize = static_cast<size_t>(std::min<uint64_t>(
        imageSize, spx3::kPs3IsoProbeSectors * spx3::kPs3IsoSectorSize));
    std::vector<unsigned char> probe(probeSize);
    in.seekg(0, std::ios::beg);
    if (probeSize) in.read(reinterpret_cast<char*>(probe.data()), static_cast<std::streamsize>(probeSize));
    if (!in && !in.eof()) {
        spx3::Ps3IsoInspection result;
        result.image_size = imageSize;
        result.detail = "Could not read image probe.";
        return result;
    }
    return spx3::InspectPs3Iso(probe, imageSize);
}

GameMetadata ReadParamSfo(const std::wstring& gameFolder) {
    GameMetadata meta;
    const size_t slash = gameFolder.find_last_of(L"\\/");
    const std::wstring leaf = gameFolder.substr(slash == std::wstring::npos ? 0 : slash + 1);
    const std::wstring file = _wcsicmp(leaf.c_str(), L"PS3_GAME") == 0
        ? gameFolder + L"\\PARAM.SFO"
        : gameFolder + L"\\PS3_GAME\\PARAM.SFO";
    std::ifstream in(file, std::ios::binary);
    if (!in) return meta;
    std::vector<unsigned char> bytes((std::istreambuf_iterator<char>(in)), {});
    const auto parsed = spx3::ParseParamSfo(bytes);
    meta.title = Utf8ToWide(parsed.title);
    meta.serial = Utf8ToWide(parsed.title_id);
    meta.appVersion = Utf8ToWide(parsed.app_version);
    meta.contentId = Utf8ToWide(parsed.content_id);
    meta.category = Utf8ToWide(parsed.category);
    return meta;
}
std::wstring Lower(std::wstring value) {
    for (wchar_t& ch : value) ch = static_cast<wchar_t>(towlower(ch));
    return value;
}
HBITMAP LoadCoverBitmap(const std::wstring& path) {
    if (!g_wic_factory) return nullptr;
    IWICBitmapDecoder* decoder = nullptr;
    IWICBitmapFrameDecode* frame = nullptr;
    IWICBitmapScaler* scaler = nullptr;
    IWICFormatConverter* converter = nullptr;
    HRESULT hr = g_wic_factory->CreateDecoderFromFilename(path.c_str(), nullptr,
        GENERIC_READ, WICDecodeMetadataCacheOnLoad, &decoder);
    if (FAILED(hr)) return nullptr;
    hr = decoder->GetFrame(0, &frame);
    UINT sourceWidth = 0, sourceHeight = 0;
    if (SUCCEEDED(hr)) hr = frame->GetSize(&sourceWidth, &sourceHeight);
    const std::uint64_t sourcePixels = static_cast<std::uint64_t>(sourceWidth) * sourceHeight;
    const std::uint64_t maxSourcePixels = g_memory_pressure_active
        ? 4ULL * 1024ULL * 1024ULL : spx3::memory::kMaxCoverSourcePixels;
    if (SUCCEEDED(hr) && (sourceWidth == 0 || sourceHeight == 0 ||
        sourcePixels > maxSourcePixels)) hr = E_INVALIDARG;
    UINT width = 0, height = 0;
    if (SUCCEEDED(hr)) {
        const double scale = std::min(static_cast<double>(kCoverWidth) / sourceWidth,
            static_cast<double>(kCoverHeight) / sourceHeight);
        width = std::max(1U, static_cast<UINT>(sourceWidth * scale));
        height = std::max(1U, static_cast<UINT>(sourceHeight * scale));
        hr = g_wic_factory->CreateBitmapScaler(&scaler);
    }
    if (SUCCEEDED(hr)) hr = scaler->Initialize(frame, width, height, WICBitmapInterpolationModeFant);
    if (SUCCEEDED(hr)) hr = g_wic_factory->CreateFormatConverter(&converter);
    if (SUCCEEDED(hr)) hr = converter->Initialize(scaler, GUID_WICPixelFormat32bppBGRA,
        WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom);
    if (FAILED(hr)) {
        if (converter) converter->Release();
        if (scaler) scaler->Release();
        if (frame) frame->Release();
        decoder->Release();
        return nullptr;
    }
    const UINT stride = width * 4;
    std::vector<BYTE> pixels(static_cast<size_t>(stride) * height);
    hr = converter->CopyPixels(nullptr, stride, static_cast<UINT>(pixels.size()), pixels.data());
    HBITMAP result = nullptr;
    if (SUCCEEDED(hr)) {
        BITMAPINFO info{};
        info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        info.bmiHeader.biWidth = kCoverWidth;
        info.bmiHeader.biHeight = -kCoverHeight;
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        info.bmiHeader.biCompression = BI_RGB;
        void* destination = nullptr;
        result = CreateDIBSection(nullptr, &info, DIB_RGB_COLORS, &destination, nullptr, 0);
        if (result && destination) {
            std::memset(destination, 0xFF, static_cast<size_t>(kCoverWidth) * kCoverHeight * 4);
            const double scale = std::min(static_cast<double>(kCoverWidth) / width,
                static_cast<double>(kCoverHeight) / height);
            const UINT scaledWidth = std::max(1U, static_cast<UINT>(width * scale));
            const UINT scaledHeight = std::max(1U, static_cast<UINT>(height * scale));
            const UINT left = (kCoverWidth - scaledWidth) / 2;
            const UINT top = (kCoverHeight - scaledHeight) / 2;
            for (UINT y = 0; y < scaledHeight; ++y) {
                const UINT sourceY = std::min(height - 1, static_cast<UINT>(y / scale));
                for (UINT x = 0; x < scaledWidth; ++x) {
                    const UINT sourceX = std::min(width - 1, static_cast<UINT>(x / scale));
                    const BYTE* src = pixels.data() + static_cast<size_t>(sourceY) * stride + sourceX * 4;
                    BYTE* dst = static_cast<BYTE*>(destination) +
                        (static_cast<size_t>(top + y) * kCoverWidth + left + x) * 4;
                    dst[0] = src[0]; dst[1] = src[1]; dst[2] = src[2]; dst[3] = 0xFF;
                }
            }
        }
    }
    converter->Release();
    scaler->Release();
    frame->Release();
    decoder->Release();
    return result;
}
bool DownloadCoverForSelectedGame() {
    if (g_memory_pressure_active) {
        SetStatus(L"Download de capas adiado: proteção de memória ativa.");
        return false;
    }
    if (g_cover_download_busy.load()) {
        SetStatus(L"Um download de capa já está em andamento.");
        return false;
    }
    const int selected = ListView_GetNextItem(g_list, -1, LVNI_SELECTED);
    if (selected < 0 || static_cast<size_t>(selected) >= g_game_paths.size()) {
        SetStatus(L"Selecione um jogo com Title ID para baixar a capa.");
        return false;
    }
    wchar_t serialBuffer[128]{};
    ListView_GetItemText(g_list, selected, 2, serialBuffer, 128);
    const std::wstring serial = serialBuffer;
    if (serial.size() < 4 || serial.find(L"-") == std::wstring::npos) {
        SetStatus(L"O item selecionado não possui Title ID válido.");
        return false;
    }
    if (!g_wic_factory || g_game_folder.empty()) {
        SetStatus(L"Biblioteca ou decodificador de imagens indisponível.");
        return false;
    }
    if (g_cover_download_thread.joinable()) g_cover_download_thread.join();

    const std::wstring coverDir = g_game_folder + L"\\covers";
    CreateDirectoryW(coverDir.c_str(), nullptr);
    g_cover_download_final = coverDir + L"\\" + serial + L".jpg";
    g_cover_download_temp = g_cover_download_final + L".download";
    const std::wstring tempPath = g_cover_download_temp;
    const HWND target = g_main;
    g_cover_download_busy.store(true);
    SetStatus(L"Baixando capa em segundo plano...");

    g_cover_download_thread = std::thread([target, tempPath, serial]() {
        std::vector<std::wstring> regions;
        switch (serial[2]) {
        case L'A': regions.emplace_back(L"ZH"); break;
        case L'E': regions.emplace_back(L"EN"); break;
        case L'H': case L'U': regions.emplace_back(L"US"); break;
        case L'J': regions.emplace_back(L"JA"); break;
        case L'K': regions.emplace_back(L"KO"); break;
        default: break;
        }
        const wchar_t* fallbacks[] = { L"EN", L"US", L"JA" };
        for (const auto* region : fallbacks) {
            if (std::find(regions.begin(), regions.end(), region) == regions.end())
                regions.emplace_back(region);
        }

        bool ok = false;
        std::vector<BYTE> bytes;
        for (const auto& region : regions) {
            const std::wstring urlPath = L"/ps3/cover/" + region + L"/" + serial + L".jpg";
            HINTERNET session = WinHttpOpen(L"SPX3/0.1", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
            if (!session) continue;
            WinHttpSetTimeouts(session, 2000, 2000, 2500, 2500);
            HINTERNET connection = WinHttpConnect(session, L"art.gametdb.com", INTERNET_DEFAULT_HTTPS_PORT, 0);
            HINTERNET request = connection ? WinHttpOpenRequest(connection, L"GET", urlPath.c_str(),
                nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE) : nullptr;
            bool responseOk = request && WinHttpSendRequest(request, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                WINHTTP_NO_REQUEST_DATA, 0, 0, 0) && WinHttpReceiveResponse(request, nullptr);
            DWORD status = 0, statusSize = sizeof(status);
            if (responseOk) responseOk = WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                WINHTTP_HEADER_NAME_BY_INDEX, &status, &statusSize, WINHTTP_NO_HEADER_INDEX) && status == 200;
            std::vector<BYTE> candidate;
            while (responseOk) {
                DWORD available = 0;
                if (!WinHttpQueryDataAvailable(request, &available)) { responseOk = false; break; }
                if (available == 0) break;
                if (candidate.size() + available > 5U * 1024U * 1024U) { responseOk = false; break; }
                const size_t offset = candidate.size();
                candidate.resize(offset + available);
                DWORD received = 0;
                if (!WinHttpReadData(request, candidate.data() + offset, available, &received)) { responseOk = false; break; }
                candidate.resize(offset + received);
                if (received == 0) break;
            }
            if (request) WinHttpCloseHandle(request);
            if (connection) WinHttpCloseHandle(connection);
            WinHttpCloseHandle(session);
            if (responseOk && candidate.size() > 3 && candidate[0] == 0xFF &&
                candidate[1] == 0xD8 && candidate[2] == 0xFF) {
                bytes = std::move(candidate);
                ok = true;
                break;
            }
        }
        if (ok) {
            std::ofstream out(tempPath, std::ios::binary | std::ios::trunc);
            out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
            ok = static_cast<bool>(out);
        }
        if (!ok) DeleteFileW(tempPath.c_str());
        PostMessageW(target, WM_COVER_DOWNLOAD_DONE, ok ? 1 : 0, 0);
    });
    return true;
}


int FindCoverImage(const std::wstring& gamePath, const std::wstring& serial) {
    // Do not start image decoding while system or process memory is constrained.
    if (!g_cover_images || g_memory_pressure_active) return 0;
    PROCESS_MEMORY_COUNTERS_EX memory{};
    memory.cb = sizeof(memory);
    std::size_t cacheLimit = spx3::memory::kMaxCachedCoverBitmaps;
    if (GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&memory), sizeof(memory))) {
        cacheLimit = spx3::memory::CoverCacheLimitForWorkingSet(static_cast<std::uint64_t>(memory.WorkingSetSize));
    }
    cacheLimit = std::min(cacheLimit, spx3::memory::CoverCountLimitForProfile(g_memory_profile, g_memory_pressure_active));
    if (g_memory_pressure_active)
        cacheLimit = std::min(cacheLimit, spx3::memory::kCriticalCoverCacheLimit);
    const std::size_t cachedCount = static_cast<std::size_t>(ImageList_GetImageCount(g_cover_images));
    if (cachedCount >= cacheLimit ||
        (cachedCount + 1U) * spx3::memory::kCoverBitmapBytes > spx3::memory::kMaxCoverCacheBytes)
        return 0;
    std::vector<std::wstring> candidates;
    const std::wstring coverDir = g_game_folder + L"\\covers\\";
    const std::wstring extensions[] = { L".png", L".jpg", L".jpeg", L".bmp" };
    for (const auto& ext : extensions) {
        if (!serial.empty()) candidates.push_back(coverDir + serial + ext);
        const size_t slash = gamePath.find_last_of(L"\\/");
        const std::wstring base = gamePath.substr(slash == std::wstring::npos ? 0 : slash + 1);
        candidates.push_back(coverDir + base + ext);
    }
    const DWORD attr = GetFileAttributesW(gamePath.c_str());
    if (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY)) {
        const size_t slash = gamePath.find_last_of(L"\\/");
        const std::wstring leaf = gamePath.substr(slash == std::wstring::npos ? 0 : slash + 1);
        if (_wcsicmp(leaf.c_str(), L"PS3_GAME") == 0) {
            candidates.push_back(gamePath + L"\\ICON0.PNG");
            candidates.push_back(gamePath + L"\\ICON0.BMP");
        } else {
            candidates.push_back(gamePath + L"\\PS3_GAME\\ICON0.PNG");
            candidates.push_back(gamePath + L"\\PS3_GAME\\ICON0.BMP");
        }
    }
    for (const auto& candidate : candidates) {
        HBITMAP bitmap = LoadCoverBitmap(candidate);
        if (!bitmap) continue;
        const int index = ImageList_Add(g_cover_images, bitmap, nullptr);
        DeleteObject(bitmap);
        if (index >= 0) return index;
    }
    return 0;
}
void RefreshLibrary() {
    if (!g_list) return;
    ListView_DeleteAllItems(g_list);
    g_game_paths.clear();
    if (g_cover_images) ImageList_RemoveAll(g_cover_images);
    if (g_game_folder.empty()) {
        LVITEMW item{}; item.mask = LVIF_TEXT; item.iItem = 0;
        item.pszText = const_cast<LPWSTR>(L"Nenhuma pasta configurada");
        ListView_InsertItem(g_list, &item);
        ListView_SetItemText(g_list, 0, 2, const_cast<LPWSTR>(L"Escolha uma pasta em Arquivo"));
        SetStatus(L"Biblioteca vazia: adicione uma pasta de jogos.");
        return;
    }
    std::wstring pattern = g_game_folder + L"\\*";
    WIN32_FIND_DATAW data{};
    HANDLE find = FindFirstFileW(pattern.c_str(), &data);
    int row = 0;
    if (find != INVALID_HANDLE_VALUE) {
        do {
            if (wcscmp(data.cFileName, L".") == 0 || wcscmp(data.cFileName, L"..") == 0) continue;
            const bool directory = (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
            const std::wstring name = data.cFileName;
            const auto format = spx3::ClassifyGameFile(name);
            const bool iso = format == spx3::GameFileFormat::Iso;
            const bool chd = format == spx3::GameFileFormat::Chd;
            const bool pkg = format == spx3::GameFileFormat::Pkg;
            const std::wstring fullPath = g_game_folder + L"\\" + name;
            const bool validFolder = directory && IsPS3GameFolder(fullPath);
            if (!validFolder && !iso && !chd && !pkg) continue;
            const std::wstring itemPath = g_game_folder + L"\\" + name;
            const bool favorite = IsFavorite(itemPath);
            if (g_library_filter == 1 && !favorite) continue;
            const GameMetadata metadata = validFolder ? ReadParamSfo(fullPath) : GameMetadata{};
            const std::wstring displayTitle = metadata.title.empty() ? name : metadata.title;
            const std::wstring searchHaystack = Lower(displayTitle + L" " + metadata.serial + L" " + name);
            if (!g_search_text.empty() && searchHaystack.find(Lower(g_search_text)) == std::wstring::npos) continue;
            g_game_paths.push_back(itemPath);
            const int coverIndex = FindCoverImage(itemPath, metadata.serial);
            LVITEMW item{}; item.mask = LVIF_TEXT | LVIF_IMAGE; item.iItem = row;
            item.iImage = coverIndex;
            item.pszText = const_cast<LPWSTR>(displayTitle.c_str());
            ListView_InsertItem(g_list, &item);
            const wchar_t* kind = validFolder ? L"Jogo em pasta" : (iso ? L"Imagem ISO" : (chd ? L"Imagem CHD (experimental)" : L"Pacote PKG"));
            ListView_SetItemText(g_list, row, 1, const_cast<LPWSTR>(kind));
            ListView_SetItemText(g_list, row, 0, const_cast<LPWSTR>(displayTitle.c_str()));
            ListView_SetItemText(g_list, row, 2, const_cast<LPWSTR>(metadata.serial.empty() ? L"Serial indisponível" : metadata.serial.c_str()));
            ListView_SetItemText(g_list, row, 3, const_cast<LPWSTR>(L"Detectado - não inicializável"));
            ListView_SetItemText(g_list, row, 4, const_cast<LPWSTR>(favorite ? L"Sim" : L"Não"));
            ListView_SetItemText(g_list, row, 5, const_cast<LPWSTR>(metadata.category.empty() ? L"Indisponível" : metadata.category.c_str()));
            ListView_SetItemText(g_list, row, 6, const_cast<LPWSTR>(metadata.appVersion.empty() ? L"Indisponível" : metadata.appVersion.c_str()));
            ++row;
        } while (FindNextFileW(find, &data));
        FindClose(find);
    }
    if (row == 0) {
        LVITEMW item{}; item.mask = LVIF_TEXT; item.iItem = 0;
        item.pszText = const_cast<LPWSTR>(L"Nenhum ISO ou pasta encontrado");
        ListView_InsertItem(g_list, &item);
    }
    std::wstring status = L"Biblioteca: ";
    status += std::to_wstring(row);
    status += L" item(ns) detectado(s). Execução de jogos ainda não implementada.";
    SetStatus(status.c_str());
}
void ShowSelectedGameProperties() {
    const int selected = ListView_GetNextItem(g_list, -1, LVNI_SELECTED);
    if (selected < 0 || static_cast<size_t>(selected) >= g_game_paths.size()) {
        MessageBoxW(g_main, L"Selecione um jogo na biblioteca.", L"SPX3 - Propriedades", MB_OK | MB_ICONINFORMATION);
        return;
    }
    const std::wstring path = g_game_paths[static_cast<size_t>(selected)];
    const DWORD attr = GetFileAttributesW(path.c_str());
    const bool folder = attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY);
    const GameMetadata meta = folder ? ReadParamSfo(path) : GameMetadata{};
    const std::wstring filename = path.substr(path.find_last_of(L"\\/") == std::wstring::npos ? 0 : path.find_last_of(L"\\/") + 1);
    const std::wstring type = folder ? L"Pasta de jogo" :
        (filename.size() >= 4 && _wcsicmp(filename.c_str() + filename.size() - 4, L".iso") == 0 ? L"Imagem ISO" : L"Pacote PKG");
    std::wstring details = L"Nome: " + (meta.title.empty() ? filename : meta.title);
    details += L"\nSerial: " + (meta.serial.empty() ? L"Indisponível" : meta.serial);
    details += L"\nCategoria: " + (meta.category.empty() ? L"Indisponível" : meta.category);
    details += L"\nVersão: " + (meta.appVersion.empty() ? L"Indisponível" : meta.appVersion);
    details += L"\nContent ID: " + (meta.contentId.empty() ? L"Indisponível" : meta.contentId);
    details += L"\nTipo: " + type;
    const bool isoFile = !folder && filename.size() >= 4 &&
        _wcsicmp(filename.c_str() + filename.size() - 4, L".iso") == 0;
    if (isoFile) {
        const auto inspection = InspectIsoFile(path);
        spx3::IsoFileEntry paramSfoEntry;
        spx3::ParamSfoMetadata isoMetadata;
        const bool hasParamSfo = spx3::ReadPs3ParamSfoMetadataFromIso(
            [&path](uint64_t offset, size_t size, std::vector<unsigned char>& out) {
                return ReadIsoBytesAt(path, offset, size, out);
            }, inspection.image_size, isoMetadata);
        if (hasParamSfo) {
            details = L"Nome: " + (isoMetadata.title.empty() ? filename : Utf8ToWide(isoMetadata.title));
            details += L"\nSerial: " + (isoMetadata.title_id.empty() ? L"Indisponível" : Utf8ToWide(isoMetadata.title_id));
            details += L"\nCategoria: " + (isoMetadata.category.empty() ? L"Indisponível" : Utf8ToWide(isoMetadata.category));
            details += L"\nVersão: " + (isoMetadata.app_version.empty() ? L"Indisponível" : Utf8ToWide(isoMetadata.app_version));
            details += L"\nContent ID: " + (isoMetadata.content_id.empty() ? L"Indisponível" : Utf8ToWide(isoMetadata.content_id));
            details += L"\nTipo: " + type;
            details += L"\nPARAM.SFO interno: lido e interpretado";
        } else {
            details += L"\nPARAM.SFO interno: não encontrado, inválido ou filesystem não suportado";
        }
        const wchar_t* filesystem = inspection.filesystem == spx3::Ps3IsoFilesystem::Udf
            ? L"UDF" : (inspection.filesystem == spx3::Ps3IsoFilesystem::Iso9660 ? L"ISO 9660" : L"Não identificado");
        details += L"\nSistema de arquivos: ";
        details += filesystem;
        details += L"\nTamanho: " + std::to_wstring(inspection.image_size) + L" bytes";
        details += L"\nInspeção: " + std::wstring(inspection.detail.begin(), inspection.detail.end());
    }
    details += L"\nFavorito: " + std::wstring(IsFavorite(path) ? L"Sim" : L"Não");
    details += L"\nCaminho: " + path;
    details += L"\n\nEstado: detectado; inicialização ainda não implementada.";
    MessageBoxW(g_main, details.c_str(), L"SPX3 - Propriedades do jogo", MB_OK | MB_ICONINFORMATION);
}
void AddGameFolder() {
    BROWSEINFOW browse{};
    browse.hwndOwner = g_main;
    browse.lpszTitle = L"Selecione a pasta que contém jogos ou imagens ISO de PS3";
    browse.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
    PIDLIST_ABSOLUTE pidl = SHBrowseForFolderW(&browse);
    if (!pidl) return;
    wchar_t path[MAX_PATH] = {};
    const bool ok = SHGetPathFromIDListW(pidl, path) != FALSE;
    CoTaskMemFree(pidl);
    if (!ok) return;
    g_game_folder = path;
    SaveGameFolder();
    RefreshLibrary();
}
void LoadSettings() {
    wchar_t path[MAX_PATH] = {};
    GetPrivateProfileStringW(L"Library", L"GameFolder", L"", path, MAX_PATH, kSettingsFile);
    g_game_folder = path;
    g_grid_view = GetPrivateProfileIntW(L"Library", L"GridView", 0, kSettingsFile) != 0;
    const UINT profile = GetPrivateProfileIntW(L"Memory", L"Profile", 0, kSettingsFile);
    g_memory_profile = profile == 1 ? spx3::memory::MemoryProfile::Balanced :
        (profile == 2 ? spx3::memory::MemoryProfile::Performance : spx3::memory::MemoryProfile::Economy);
    const UINT backend = GetPrivateProfileIntW(L"Graphics", L"Backend", 0, kSettingsFile);
    g_graphics_backend = spx3::graphics::IsValidBackend(backend)
        ? static_cast<spx3::graphics::Backend>(backend) : spx3::graphics::Backend::Direct3D11;
}
void AddMenuItem(HMENU menu, UINT id, const wchar_t* label) {
    AppendMenuW(menu, MF_STRING, id, label);
}
HMENU MakeMenuBar() {
    HMENU bar = CreateMenu();
    HMENU file = CreatePopupMenu();
    AddMenuItem(file, CMD_BOOT_GAME, L"Iniciar jogo...");
    AddMenuItem(file, CMD_BOOT_ISO, L"Abrir imagem ISO...");
    AddMenuItem(file, CMD_ADD_GAME_FOLDER, L"Adicionar pasta de jogos...");
    AppendMenuW(file, MF_SEPARATOR, 0, nullptr);
    AddMenuItem(file, CMD_INSTALL_PKG, L"Instalar pacote PKG...");
    AddMenuItem(file, CMD_INSTALL_FIRMWARE, L"Instalar firmware PS3...");
    AppendMenuW(file, MF_SEPARATOR, 0, nullptr);
    AddMenuItem(file, CMD_EXIT, L"Sair");
    AppendMenuW(bar, MF_POPUP, reinterpret_cast<UINT_PTR>(file), L"Arquivo");

    HMENU emu = CreatePopupMenu();
    AddMenuItem(emu, CMD_START, L"Iniciar / Continuar");
    AddMenuItem(emu, CMD_PAUSE, L"Pause");
    AddMenuItem(emu, CMD_STOP, L"Parar");
    AddMenuItem(emu, CMD_RESTART, L"Reiniciar");
    AppendMenuW(bar, MF_POPUP, reinterpret_cast<UINT_PTR>(emu), L"Emulação");

    HMENU config = CreatePopupMenu();
    AddMenuItem(config, CMD_CPU_SETTINGS, L"CPU / PPU / SPU...");
    AddMenuItem(config, CMD_GPU_SETTINGS, L"GPU / RSX...");
    HMENU graphics = CreatePopupMenu();
    AddMenuItem(graphics, CMD_RENDER_D3D11, L"Direct3D 11");
    AddMenuItem(graphics, CMD_RENDER_D3D12, L"Direct3D 12");
    AddMenuItem(graphics, CMD_RENDER_VULKAN12, L"Vulkan 1.2");
    AddMenuItem(graphics, CMD_RENDER_OPENGL46, L"OpenGL 4.6");
    AppendMenuW(config, MF_POPUP, reinterpret_cast<UINT_PTR>(graphics), L"Renderizador gráfico (preferência)");
    AddMenuItem(config, CMD_AUDIO_SETTINGS, L"Áudio...");
    AddMenuItem(config, CMD_IO_SETTINGS, L"I/O e armazenamento...");
    AddMenuItem(config, CMD_SYSTEM_SETTINGS, L"Sistema...");
    AddMenuItem(config, CMD_SELECT_MODULE_DIR, L"Pasta de modulos do firmware...");
    AddMenuItem(config, CMD_INPUT_SETTINGS, L"Controles...");
    AddMenuItem(config, CMD_GUI_SETTINGS, L"Interface...");
    AddMenuItem(config, CMD_SHORTCUTS, L"Atalhos...");
    HMENU memory = CreatePopupMenu();
    AddMenuItem(memory, CMD_MEMORY_ECONOMY, L"Econômico (4 GB)");
    AddMenuItem(memory, CMD_MEMORY_BALANCED, L"Equilibrado");
    AddMenuItem(memory, CMD_MEMORY_PERFORMANCE, L"Desempenho");
    AppendMenuW(config, MF_POPUP, reinterpret_cast<UINT_PTR>(memory), L"Perfil de memória");

    HMENU performance = CreatePopupMenu();
    HMENU fps = CreatePopupMenu();
    AddMenuItem(fps, CMD_FPS_30, L"30 FPS");
    AddMenuItem(fps, CMD_FPS_60, L"60 FPS");
    AddMenuItem(fps, CMD_FPS_120, L"120 FPS");
    AddMenuItem(fps, CMD_FPS_UNLIMITED, L"Sem limite");
    AppendMenuW(performance, MF_POPUP, reinterpret_cast<UINT_PTR>(fps), L"Limite de FPS");
    HMENU overclock = CreatePopupMenu();
    AddMenuItem(overclock, CMD_OVERCLOCK_100, L"100% (padrão)");
    AddMenuItem(overclock, CMD_OVERCLOCK_110, L"110%");
    AddMenuItem(overclock, CMD_OVERCLOCK_125, L"125%");
    AddMenuItem(overclock, CMD_OVERCLOCK_150, L"150%");
    AppendMenuW(performance, MF_POPUP, reinterpret_cast<UINT_PTR>(overclock), L"Overclock da emulação");
    HMENU underclock = CreatePopupMenu();
    AddMenuItem(underclock, CMD_UNDERCLOCK_90, L"90%");
    AddMenuItem(underclock, CMD_UNDERCLOCK_75, L"75%");
    AppendMenuW(performance, MF_POPUP, reinterpret_cast<UINT_PTR>(underclock), L"Underclock da emulação");
    HMENU cycleSkip = CreatePopupMenu();
    AddMenuItem(cycleSkip, CMD_CYCLE_SKIP_0, L"Desativado");
    AddMenuItem(cycleSkip, CMD_CYCLE_SKIP_1, L"Nível 1");
    AddMenuItem(cycleSkip, CMD_CYCLE_SKIP_2, L"Nível 2");
    AddMenuItem(cycleSkip, CMD_CYCLE_SKIP_3, L"Nível 3");
    AppendMenuW(performance, MF_POPUP, reinterpret_cast<UINT_PTR>(cycleSkip), L"Cycle Skip");
    AppendMenuW(config, MF_POPUP, reinterpret_cast<UINT_PTR>(performance), L"Desempenho");
    AppendMenuW(bar, MF_POPUP, reinterpret_cast<UINT_PTR>(config), L"Configuração");

    HMENU manage = CreatePopupMenu();
    AddMenuItem(manage, CMD_USERS, L"Usuários...");
    AddMenuItem(manage, CMD_SAVES, L"Dados salvos...");
    AddMenuItem(manage, CMD_TROPHIES, L"Troféus...");
    AddMenuItem(manage, CMD_SAVESTATES, L"Estados salvos...");
    AddMenuItem(manage, CMD_PATCHES, L"Gerenciador de patches...");
    AddMenuItem(manage, CMD_CHEATS, L"Gerenciador de cheats...");
    AppendMenuW(bar, MF_POPUP, reinterpret_cast<UINT_PTR>(manage), L"Gerenciar");

    HMENU tools = CreatePopupMenu();
    AddMenuItem(tools, CMD_LOG_VIEWER, L"Visualizador de logs...");
    AddMenuItem(tools, CMD_MEMORY_VIEWER, L"Visualizador de memória...");
    AppendMenuW(bar, MF_POPUP, reinterpret_cast<UINT_PTR>(tools), L"Utilitários");

    HMENU view = CreatePopupMenu();
    AddMenuItem(view, CMD_LIST_VIEW, L"Visualização em lista");
    AddMenuItem(view, CMD_GRID_VIEW, L"Visualização em grade");
    AddMenuItem(view, CMD_REFRESH, L"Atualizar biblioteca");
    AddMenuItem(view, CMD_GAME_PROPERTIES, L"Propriedades do jogo selecionado...");
    AddMenuItem(view, CMD_DOWNLOAD_COVER, L"Baixar capa do jogo selecionado...");
    AddMenuItem(view, CMD_TOGGLE_FAVORITE, L"Alternar favorito do item selecionado");
    AddMenuItem(view, CMD_FILTER_ALL, L"Mostrar todos os jogos");
    AddMenuItem(view, CMD_FILTER_FAVORITES, L"Mostrar somente favoritos");
    AppendMenuW(bar, MF_POPUP, reinterpret_cast<UINT_PTR>(view), L"Visualizar");

    HMENU help = CreatePopupMenu();
    AddMenuItem(help, CMD_ABOUT, L"Sobre o SPX3");
    AppendMenuW(bar, MF_POPUP, reinterpret_cast<UINT_PTR>(help), L"Ajuda");
    return bar;
}
void LoadConfiguredFirmwareModules() {
    if (!g_lv2_runtime) return;
    wchar_t directory[MAX_PATH]{};
    GetPrivateProfileStringW(L"Firmware", L"ModuleDirectory", L"", directory, MAX_PATH, kSettingsFile);
    if (!directory[0]) return;
    const auto summary = g_lv2_runtime->LoadModuleDirectory(std::filesystem::path(directory), true);
    wchar_t status[256]{};
    swprintf_s(status, L"Modulos: %llu encontrados, %llu carregados, %llu imports pendentes, %llu rejeitados.",
        static_cast<unsigned long long>(summary.discovered), static_cast<unsigned long long>(summary.loaded),
        static_cast<unsigned long long>(summary.unresolved), static_cast<unsigned long long>(summary.rejected));
    SetStatus(status);
}
void SelectFirmwareModuleDirectory() {
    BROWSEINFOW browse{}; browse.hwndOwner = g_main;
    browse.lpszTitle = L"Selecione a pasta de modulos PS3 extraidos (PRX, SPRX ou ELF)";
    browse.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
    PIDLIST_ABSOLUTE pidl = SHBrowseForFolderW(&browse); if (!pidl) return;
    wchar_t selected[MAX_PATH]{};
    const bool ok = SHGetPathFromIDListW(pidl, selected) != FALSE; CoTaskMemFree(pidl);
    if (!ok) return;
    WritePrivateProfileStringW(L"Firmware", L"ModuleDirectory", selected, kSettingsFile);
    if (g_lv2_runtime) LoadConfiguredFirmwareModules();
    else SetStatus(L"Pasta de modulos salva; sera carregada ao abrir o proximo executavel.");
}
void PrepareGameFolderForBoot() {
    BROWSEINFOW browse{};
    browse.hwndOwner = g_main;
    browse.lpszTitle = L"Selecione a pasta do jogo PS3 (contendo PS3_GAME)";
    browse.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
    PIDLIST_ABSOLUTE pidl = SHBrowseForFolderW(&browse);
    if (!pidl) return;
    wchar_t selected[MAX_PATH]{};
    const bool ok = SHGetPathFromIDListW(pidl, selected) != FALSE;
    CoTaskMemFree(pidl);
    if (!ok) return;
    spx3::ppu::State loadedState{};
    const auto result = spx3::loader::LoadPs3GameExecutable(
        std::filesystem::path(selected), g_guest_memory, loadedState);
    g_ppu_image_loaded = result.status == spx3::loader::GameLoadStatus::ReadyForPpu;
    if (g_ppu_image_loaded) {
        g_ppu.state() = loadedState;
        g_ppu_initial_state = loadedState;
        g_ppu_running = false;
        KillTimer(g_main, 2);
    }
    if (g_ppu_image_loaded) {
        g_syscalls.RegisterProcessServices(g_process_identity);
        g_syscalls.RegisterMemoryServices(g_memory_services);
        g_ppu.SetSyscallHandler(&DispatchPs3Syscall, &g_syscalls);
        g_lv2_runtime = std::make_unique<spx3::lv2::Runtime>(
            g_guest_memory, g_syscalls, g_process_identity);
        const std::uint64_t mainStackBase = loadedState.gpr[1] + 4160ULL;
        if (!g_lv2_runtime->StartProcess(loadedState, mainStackBase, 1024ULL * 1024ULL)) {
            g_lv2_runtime.reset();
            g_ppu_image_loaded = false;
        } else { LoadConfiguredFirmwareModules(); }
    }
    std::wstring message = L"Resultado: ";
    message += result.status == spx3::loader::GameLoadStatus::ReadyForPpu ? L"ELF carregado na memória" :
        (result.status == spx3::loader::GameLoadStatus::UnsupportedEncryptedSelf ? L"SELF criptografado não suportado" :
        (result.status == spx3::loader::GameLoadStatus::MissingExecutable ? L"EBOOT não encontrado" :
        (result.status == spx3::loader::GameLoadStatus::UnsupportedPackage ? L"PKG reconhecido, instalação ainda não disponível" : L"Falha ao preparar executável")));
    message += L"\n\n";
    message += Utf8ToWide(result.detail);
    if (!result.content_id.empty()) message += L"\nContent ID: " + Utf8ToWide(result.content_id);
    if (result.status == spx3::loader::GameLoadStatus::ReadyForPpu) {
        message += L"\nEntry point: 0x";
        wchar_t address[32]{};
        swprintf_s(address, L"%llX", static_cast<unsigned long long>(result.entry));
        message += address;
        message += L"\nBytes de segmentos: ";
        message += std::to_wstring(result.loadedBytes);
    }
    MessageBoxW(g_main, message.c_str(), L"SPX3 - carregamento integrado", MB_OK |
        (result.status == spx3::loader::GameLoadStatus::ReadyForPpu ? MB_ICONINFORMATION : MB_ICONWARNING));
    SetStatus(result.status == spx3::loader::GameLoadStatus::ReadyForPpu
        ? L"Executável ELF carregado. PPU pronta para iniciar pelo menu Executar."
        : L"Jogo não inicializado. Consulte o motivo do carregamento.");
}
void OpenGameFile() {
    wchar_t path[MAX_PATH] = {};
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = g_main;
    ofn.lpstrFile = path;
    ofn.nMaxFile = MAX_PATH;
    ofn.lpstrFilter = L"Executáveis PS3 ELF/SELF (*.elf;*.self;*.bin)\0*.elf;*.self;*.bin\0Imagens PS3 (*.iso)\0*.iso\0Pacotes PS3/PSN (*.pkg)\0*.pkg\0Todos os arquivos (*.*)\0*.*\0";
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;
    if (!GetOpenFileNameW(&ofn)) return;
    g_last_path = path;
    const std::filesystem::path selected(path);
    const auto extension = selected.extension().wstring();
    const bool isExecutable = _wcsicmp(extension.c_str(), L".elf") == 0 ||
        _wcsicmp(extension.c_str(), L".self") == 0 || _wcsicmp(extension.c_str(), L".bin") == 0;
    const bool isIso = _wcsicmp(extension.c_str(), L".iso") == 0;
    const bool isPkg = _wcsicmp(extension.c_str(), L".pkg") == 0;
    if (!isExecutable && !isIso && !isPkg) {
        SetStatus(L"Formato não suportado para carregamento direto.");
        return;
    }
    spx3::ppu::State loadedState{};
    const auto result = isIso
        ? spx3::loader::LoadPs3GameIso(selected, g_guest_memory, loadedState)
        : spx3::loader::LoadPs3GameExecutable(selected, g_guest_memory, loadedState);
    g_ppu_image_loaded = result.status == spx3::loader::GameLoadStatus::ReadyForPpu;
    KillTimer(g_main, 2);
    g_ppu_running = false;
    if (g_ppu_image_loaded) {
        g_ppu.state() = loadedState;
        g_ppu_initial_state = loadedState;
        g_syscalls.RegisterProcessServices(g_process_identity);
        g_syscalls.RegisterMemoryServices(g_memory_services);
        g_ppu.SetSyscallHandler(&DispatchPs3Syscall, &g_syscalls);
        g_lv2_runtime = std::make_unique<spx3::lv2::Runtime>(
            g_guest_memory, g_syscalls, g_process_identity);
        const std::uint64_t mainStackBase = loadedState.gpr[1] + 4160ULL;
        if (!g_lv2_runtime->StartProcess(loadedState, mainStackBase, 1024ULL * 1024ULL)) {
            g_lv2_runtime.reset();
            g_ppu_image_loaded = false;
        }
    }
    std::wstring message = L"Resultado: ";
    message += g_ppu_image_loaded ? L"executável carregado" :
        (result.status == spx3::loader::GameLoadStatus::UnsupportedEncryptedSelf
            ? L"SELF comercial criptografado não suportado"
            : L"falha ao carregar executável");
    message += L"\n\n";
    message += Utf8ToWide(result.detail);
    if (g_ppu_image_loaded) {
        wchar_t entry[32]{};
        swprintf_s(entry, L"%llX", static_cast<unsigned long long>(result.entry));
        message += L"\nEntry point: 0x";
        message += entry;
    }
    MessageBoxW(g_main, message.c_str(), L"SPX3 - carregamento de executável", MB_OK |
        (g_ppu_image_loaded ? MB_ICONINFORMATION : MB_ICONWARNING));
    SetStatus(g_ppu_image_loaded
        ? L"ELF carregado e PPU pronta para execução."
        : L"Executável não inicializado; consulte o motivo apresentado.");
}
void SetMemoryProfile(spx3::memory::MemoryProfile profile) {
    g_memory_profile = profile;
    const UINT value = profile == spx3::memory::MemoryProfile::Economy ? 0U :
        (profile == spx3::memory::MemoryProfile::Balanced ? 1U : 2U);
    WritePrivateProfileStringW(L"Memory", L"Profile", std::to_wstring(value).c_str(), kSettingsFile);
    HMENU bar = GetMenu(g_main);
    HMENU config = bar ? GetSubMenu(bar, 2) : nullptr;
    HMENU memory = config ? GetSubMenu(config, 9) : nullptr;
    if (memory) CheckMenuRadioItem(memory, CMD_MEMORY_ECONOMY, CMD_MEMORY_PERFORMANCE,
        CMD_MEMORY_ECONOMY + value, MF_BYCOMMAND);
    RefreshLibrary();
    SetStatus(profile == spx3::memory::MemoryProfile::Economy ?
        L"Perfil econômico ativo: leitura ISO 4 MiB e até 24 capas." :
        (profile == spx3::memory::MemoryProfile::Balanced ?
            L"Perfil equilibrado ativo: leitura ISO 8 MiB e até 64 capas." :
            L"Perfil desempenho ativo: leitura ISO 16 MiB e até 128 capas."));
}
void SetGraphicsBackend(spx3::graphics::Backend backend) {
    if (!spx3::graphics::IsValidBackend(static_cast<unsigned>(backend))) return;
    g_graphics_backend = backend;
    WritePrivateProfileStringW(L"Graphics", L"Backend", std::to_wstring(static_cast<unsigned>(backend)).c_str(), kSettingsFile);
    HMENU bar = GetMenu(g_main);
    HMENU config = bar ? GetSubMenu(bar, 2) : nullptr;
    HMENU graphics = config ? GetSubMenu(config, 2) : nullptr;
    UINT command = CMD_RENDER_D3D11 + static_cast<UINT>(backend);
    if (graphics) CheckMenuRadioItem(graphics, CMD_RENDER_D3D11, CMD_RENDER_OPENGL46, command, MF_BYCOMMAND);
    std::wstring status = L"Preferência salva: ";
    status += spx3::graphics::BackendName(backend);
    status += L". Backend ainda não implementado; a seleção não altera a renderização.";
    SetStatus(status.c_str());
}

void StartPpuExecution() {
    if (!g_ppu_image_loaded) {
        SetStatus(L"Nenhum executável ELF carregado. SELF comercial ainda não é suportado.");
        return;
    }
    if (g_ppu_running) return;
    if (g_ppu.state().halted) {
        SetStatus(L"PPU parada por instrução de halt; use Reiniciar para voltar ao entry point.");
        return;
    }
    g_ppu_running = true;
    SetStatus(L"PPU em execução contínua; cada fatia processa até 100 mil instruções.");
    SetTimer(g_main, 2, 1, nullptr);
}
void RunPpuSlice() {
    if (!g_ppu_image_loaded || !g_ppu_running) return;
    if (!g_lv2_runtime) {
        KillTimer(g_main, 2); g_ppu_running = false;
        SetStatus(L"Runtime LV2 não inicializado.");
        return;
    }
    const auto run = g_lv2_runtime->Run(20000, 100000);
    wchar_t status[256]{};
    swprintf_s(status, L"LV2: %llu instruções, %llu trocas, %llu threads ativas, %llu encerradas.",
        static_cast<unsigned long long>(run.instructions),
        static_cast<unsigned long long>(run.threadSwitches),
        static_cast<unsigned long long>(run.runnableThreads),
        static_cast<unsigned long long>(run.exitedThreads));
    SetStatus(status);
    if (run.processExited) {
        KillTimer(g_main, 2); g_ppu_running = false;
        SetStatus(L"Processo principal encerrou. Runtime LV2 interrompido.");
    }
}
void HandleCommand(UINT id) {
    switch (id) {
    case CMD_BOOT_GAME: PrepareGameFolderForBoot(); break;
    case CMD_BOOT_ISO: OpenGameFile(); break;
    case CMD_ADD_GAME_FOLDER: AddGameFolder(); break;
    case CMD_INSTALL_PKG: NotReady(L"Instalador PKG"); break;
    case CMD_INSTALL_FIRMWARE: NotReady(L"Instalador de firmware"); break;
    case CMD_SELECT_MODULE_DIR: SelectFirmwareModuleDirectory(); break;
    case CMD_EXIT: DestroyWindow(g_main); break;
    case CMD_START: StartPpuExecution(); break;
    case CMD_PAUSE:
        KillTimer(g_main, 2); g_ppu_running = false;
        SetStatus(L"PPU pausada; estado dos registradores e memória preservado.");
        break;
    case CMD_STOP:
        KillTimer(g_main, 2); g_ppu_running = false;
        if (g_lv2_runtime) g_lv2_runtime->StopProcess();
        if (g_ppu_image_loaded) g_ppu.state().halted = true;
        SetStatus(L"Processo LV2 interrompido. Use Reiniciar para retornar ao entry point.");
        break;
    case CMD_RESTART:
        KillTimer(g_main, 2); g_ppu_running = false;
        if (g_ppu_image_loaded) {
            g_ppu.state() = g_ppu_initial_state;
            g_lv2_runtime = std::make_unique<spx3::lv2::Runtime>(
                g_guest_memory, g_syscalls, g_process_identity);
            const std::uint64_t mainStackBase = g_ppu_initial_state.gpr[1] + 4160ULL;
            if (g_lv2_runtime->StartProcess(g_ppu_initial_state, mainStackBase, 1024ULL * 1024ULL)) LoadConfiguredFirmwareModules();
            SetStatus(L"Processo LV2 reiniciado no entry point carregado.");
        } else SetStatus(L"Nenhum executável carregado.");
        break;
    case CMD_CPU_SETTINGS: case CMD_GPU_SETTINGS: case CMD_AUDIO_SETTINGS:
    case CMD_IO_SETTINGS: case CMD_SYSTEM_SETTINGS: case CMD_GRAPHICS_SETTINGS:
    case CMD_INPUT_SETTINGS: case CMD_GUI_SETTINGS: case CMD_SHORTCUTS:
        NotReady(L"Painel de configurações"); break;
    case CMD_USERS: case CMD_SAVES: case CMD_TROPHIES: case CMD_SAVESTATES:
    case CMD_PATCHES: case CMD_CHEATS: NotReady(L"Gerenciador"); break;
    case CMD_LOG_VIEWER: case CMD_MEMORY_VIEWER: NotReady(L"Ferramenta de diagnóstico"); break;
    case CMD_MEMORY_ECONOMY: SetMemoryProfile(spx3::memory::MemoryProfile::Economy); break;
    case CMD_MEMORY_BALANCED: SetMemoryProfile(spx3::memory::MemoryProfile::Balanced); break;
    case CMD_MEMORY_PERFORMANCE: SetMemoryProfile(spx3::memory::MemoryProfile::Performance); break;
    case CMD_RENDER_D3D11: SetGraphicsBackend(spx3::graphics::Backend::Direct3D11); break;
    case CMD_RENDER_D3D12: SetGraphicsBackend(spx3::graphics::Backend::Direct3D12); break;
    case CMD_RENDER_VULKAN12: SetGraphicsBackend(spx3::graphics::Backend::Vulkan12); break;
    case CMD_RENDER_OPENGL46: SetGraphicsBackend(spx3::graphics::Backend::OpenGL46); break;
    case CMD_FPS_30: SavePerformanceSetting(L"FPSLimit", 30, L"Limite de 30 FPS"); break;
    case CMD_FPS_60: SavePerformanceSetting(L"FPSLimit", 60, L"Limite de 60 FPS"); break;
    case CMD_FPS_120: SavePerformanceSetting(L"FPSLimit", 120, L"Limite de 120 FPS"); break;
    case CMD_FPS_UNLIMITED: SavePerformanceSetting(L"FPSLimit", 0, L"FPS sem limite"); break;
    case CMD_OVERCLOCK_100: SavePerformanceSetting(L"ClockPercent", 100, L"Clock em 100%"); break;
    case CMD_OVERCLOCK_110: SavePerformanceSetting(L"ClockPercent", 110, L"Overclock em 110%"); break;
    case CMD_OVERCLOCK_125: SavePerformanceSetting(L"ClockPercent", 125, L"Overclock em 125%"); break;
    case CMD_OVERCLOCK_150: SavePerformanceSetting(L"ClockPercent", 150, L"Overclock em 150%"); break;
    case CMD_UNDERCLOCK_90: SavePerformanceSetting(L"ClockPercent", 90, L"Underclock em 90%"); break;
    case CMD_UNDERCLOCK_75: SavePerformanceSetting(L"ClockPercent", 75, L"Underclock em 75%"); break;
    case CMD_CYCLE_SKIP_0: SavePerformanceSetting(L"CycleSkip", 0, L"Cycle Skip desativado"); break;
    case CMD_CYCLE_SKIP_1: SavePerformanceSetting(L"CycleSkip", 1, L"Cycle Skip nível 1"); break;
    case CMD_CYCLE_SKIP_2: SavePerformanceSetting(L"CycleSkip", 2, L"Cycle Skip nível 2"); break;
    case CMD_CYCLE_SKIP_3: SavePerformanceSetting(L"CycleSkip", 3, L"Cycle Skip nível 3"); break;
    case CMD_REFRESH: RefreshLibrary(); break;
    case CMD_GAME_PROPERTIES: ShowSelectedGameProperties(); break;
    case CMD_DOWNLOAD_COVER: DownloadCoverForSelectedGame(); break;
    case CMD_LIST_VIEW: SetLibraryView(false); break;
    case CMD_GRID_VIEW: SetLibraryView(true); break;
    case CMD_FILTER_ALL:
        g_library_filter = 0;
        RefreshLibrary();
        SetStatus(L"Exibindo todos os itens detectados.");
        break;
    case CMD_FILTER_FAVORITES:
        g_library_filter = 1;
        RefreshLibrary();
        SetStatus(L"Exibindo somente favoritos.");
        break;
    case CMD_TOGGLE_FAVORITE: {
        const int selected = ListView_GetNextItem(g_list, -1, LVNI_SELECTED);
        if (selected < 0 || static_cast<size_t>(selected) >= g_game_paths.size()) {
            MessageBoxW(g_main, L"Selecione um jogo válido na biblioteca.", L"SPX3", MB_OK | MB_ICONINFORMATION);
            break;
        }
        const std::wstring path = g_game_paths[static_cast<size_t>(selected)];
        const std::wstring key = FavoriteKey(path);
        const bool favorite = IsFavorite(path);
        WritePrivateProfileStringW(L"Favorites", key.c_str(), favorite ? L"0" : L"1", kSettingsFile);
        RefreshLibrary();
        SetStatus(favorite ? L"Jogo removido dos favoritos." : L"Jogo adicionado aos favoritos.");
        break;
    }
    case CMD_ABOUT:
        MessageBoxW(g_main, L"SPX3\nEmulador experimental de PlayStation 3 para Windows.\n\nInterface inicial em desenvolvimento.", L"Sobre o SPX3", MB_OK | MB_ICONINFORMATION);
        break;
    default: break;
    }
}
LRESULT CALLBACK WindowProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
    case WM_CREATE: {
        g_main = hwnd;
        INITCOMMONCONTROLSEX icc{ sizeof(icc), ICC_LISTVIEW_CLASSES | ICC_BAR_CLASSES };
        InitCommonControlsEx(&icc);
        HWND toolbar = CreateWindowExW(0, TOOLBARCLASSNAMEW, nullptr,
            WS_CHILD | WS_VISIBLE | TBSTYLE_FLAT | CCS_TOP | TBSTYLE_LIST,
            0, 0, 0, 34, hwnd, nullptr, GetModuleHandleW(nullptr), nullptr);
        if (toolbar) {
            SendMessageW(toolbar, TB_BUTTONSTRUCTSIZE, sizeof(TBBUTTON), 0);
            TBBUTTON buttons[4]{};
            const wchar_t* labels[] = { L"Abrir jogo", L"Iniciar", L"Parar", L"Atualizar" };
            const UINT commands[] = { CMD_BOOT_GAME, CMD_START, CMD_STOP, CMD_REFRESH };
            for (int i = 0; i < 4; ++i) {
                buttons[i].iBitmap = I_IMAGENONE; buttons[i].idCommand = commands[i];
                buttons[i].fsState = TBSTATE_ENABLED; buttons[i].fsStyle = BTNS_BUTTON | BTNS_AUTOSIZE | BTNS_SHOWTEXT;
                buttons[i].iString = reinterpret_cast<INT_PTR>(labels[i]);
            }
            SendMessageW(toolbar, TB_ADDBUTTONS, 4, reinterpret_cast<LPARAM>(buttons));
            SendMessageW(toolbar, TB_AUTOSIZE, 0, 0);
        }
        g_search = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"",
            WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL,
            600, 6, 300, 24, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(ID_SEARCH)), GetModuleHandleW(nullptr), nullptr);
        SendMessageW(g_search, EM_SETCUEBANNER, TRUE, reinterpret_cast<LPARAM>(L"Pesquisar jogo ou serial..."));
        g_list = CreateWindowExW(WS_EX_CLIENTEDGE, WC_LISTVIEWW, L"",
            WS_CHILD | WS_VISIBLE | LVS_REPORT | LVS_SINGLESEL,
            8, 48, 800, 420, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(ID_GAME_LIST)), GetModuleHandleW(nullptr), nullptr);
        if (g_list) {
            ListView_SetExtendedListViewStyle(g_list, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
            LVCOLUMNW col{}; col.mask = LVCF_TEXT | LVCF_WIDTH;
            col.pszText = const_cast<LPWSTR>(L"Jogo / Título"); col.cx = 300; ListView_InsertColumn(g_list, 0, &col);
            col.pszText = const_cast<LPWSTR>(L"Tipo"); col.cx = 110; ListView_InsertColumn(g_list, 1, &col);
            col.pszText = const_cast<LPWSTR>(L"Serial / Title ID"); col.cx = 140; ListView_InsertColumn(g_list, 2, &col);
            col.pszText = const_cast<LPWSTR>(L"Estado"); col.cx = 190; ListView_InsertColumn(g_list, 3, &col);
            col.pszText = const_cast<LPWSTR>(L"Favorito"); col.cx = 90; ListView_InsertColumn(g_list, 4, &col);
            col.pszText = const_cast<LPWSTR>(L"Categoria"); col.cx = 100; ListView_InsertColumn(g_list, 5, &col);
            col.pszText = const_cast<LPWSTR>(L"Versão do app"); col.cx = 110; ListView_InsertColumn(g_list, 6, &col);
        }
        LoadSettings();
        g_cover_images = ImageList_Create(kCoverWidth, kCoverHeight, ILC_COLOR32, 8, 8);
        if (g_cover_images) ListView_SetImageList(g_list, g_cover_images, LVSIL_NORMAL);
        const HRESULT comResult = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        g_com_initialized = SUCCEEDED(comResult);
        if (g_com_initialized) {
            CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                IID_PPV_ARGS(&g_wic_factory));
        }
        g_status = CreateWindowExW(0, STATUSCLASSNAMEW, L"SPX3 v0.1b | Emulador ainda não executa jogos",
            WS_CHILD | WS_VISIBLE | SBARS_SIZEGRIP, 0, 0, 0, 0, hwnd,
            reinterpret_cast<HMENU>(static_cast<INT_PTR>(ID_STATUS)), GetModuleHandleW(nullptr), nullptr);
        SetLibraryView(g_grid_view);
        RefreshLibrary();
        SetTimer(hwnd, 1, 2000, nullptr);
        UpdateMemoryStatus();
        return 0;
    }
    case WM_SIZE:
        if (g_status) SendMessageW(g_status, WM_SIZE, 0, 0);
        if (g_search) {
            RECT rc{}; GetClientRect(hwnd, &rc);
            MoveWindow(g_search, (rc.right > 430 ? rc.right - 330 : 100), 5, 320, 25, TRUE);
        }
        if (g_list) {
            RECT rc{}; GetClientRect(hwnd, &rc);
            RECT sr{}; if (g_status) GetWindowRect(g_status, &sr);
            const int statusHeight = g_status ? sr.bottom - sr.top : 22;
            MoveWindow(g_list, 8, 48, rc.right - 16, rc.bottom - statusHeight - 56, TRUE);
        }
        return 0;
    case WM_TIMER:
        if (wParam == 1) UpdateMemoryStatus();
        else if (wParam == 2) RunPpuSlice();
        return 0;
    case WM_COMMAND:
        if (LOWORD(wParam) == ID_SEARCH && HIWORD(wParam) == EN_CHANGE) {
            wchar_t query[256]{};
            GetWindowTextW(g_search, query, 256);
            g_search_text = query;
            RefreshLibrary();
            return 0;
        }
        HandleCommand(LOWORD(wParam)); return 0;
    case WM_COVER_DOWNLOAD_DONE: {
        if (g_cover_download_thread.joinable()) g_cover_download_thread.join();
        g_cover_download_busy.store(false);
        bool ok = wParam != 0;
        if (ok) {
            HBITMAP check = LoadCoverBitmap(g_cover_download_temp);
            ok = check != nullptr;
            if (check) DeleteObject(check);
        }
        if (ok) ok = MoveFileExW(g_cover_download_temp.c_str(), g_cover_download_final.c_str(), MOVEFILE_REPLACE_EXISTING) != FALSE;
        if (!ok) DeleteFileW(g_cover_download_temp.c_str());
        if (ok) { PostMessageW(hwnd, WM_COMMAND, CMD_REFRESH, 0); SetStatus(L"Capa baixada e validada; armazenada no cache local."); }
        else SetStatus(L"Download indisponível, capa não encontrada ou imagem inválida.");
        return 0;
    }
    case WM_DESTROY:
        KillTimer(hwnd, 1);
        KillTimer(hwnd, 2);
        g_ppu_running = false;
        if (g_cover_download_thread.joinable()) g_cover_download_thread.join();
        g_cover_download_busy.store(false);
        if (g_cover_images) { ImageList_Destroy(g_cover_images); g_cover_images = nullptr; }
        if (g_wic_factory) { g_wic_factory->Release(); g_wic_factory = nullptr; }
        if (g_com_initialized) { CoUninitialize(); g_com_initialized = false; }
        PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}
}

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int show) {
    WNDCLASSEXW wc{ sizeof(wc) };
    wc.lpfnWndProc = WindowProc; wc.hInstance = instance;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
    wc.lpszClassName = kClassName;
    if (!RegisterClassExW(&wc)) return 1;
    HWND hwnd = CreateWindowExW(0, kClassName, L"SPX3 - Emulador de PlayStation 3",
        WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT, 1050, 680,
        nullptr, MakeMenuBar(), instance, nullptr);
    if (!hwnd) return 1;
    ShowWindow(hwnd, show); UpdateWindow(hwnd);
    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg); DispatchMessageW(&msg);
    }
    return static_cast<int>(msg.wParam);
}
#else
#include <iostream>
int main() {
    std::cout << "SPX3 - interface grafica disponivel no Windows.\n";
    std::cout << "Emulacao de PS3 ainda nao implementada.\n";
    return 0;
}
#endif
